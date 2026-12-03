#include "mmod/core/disasm.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstring>

namespace mmod {
namespace {

struct Zydis {
    ZydisDecoder decoder;
    ZydisDecoder decoder32;  // 32-bit games' code
    ZydisFormatter formatter;
    Zydis() {
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        ZydisDecoderInit(&decoder32, ZYDIS_MACHINE_MODE_LONG_COMPAT_32, ZYDIS_STACK_WIDTH_32);
        ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL);
        ZydisFormatterSetProperty(&formatter, ZYDIS_FORMATTER_PROP_FORCE_SIZE, ZYAN_TRUE);
        ZydisFormatterSetProperty(&formatter, ZYDIS_FORMATTER_PROP_HEX_UPPERCASE, ZYAN_TRUE);
        // "0x140001107", not "0x0000000140001107"
        ZydisFormatterSetProperty(&formatter, ZYDIS_FORMATTER_PROP_ADDR_PADDING_ABSOLUTE, ZYDIS_PADDING_DISABLED);
    }
};

const Zydis& zydis() {
    static const Zydis instance;  // decoder and formatter are read-only after init: thread-safe
    return instance;
}

}  // namespace

std::optional<Instruction> decode(std::span<const std::uint8_t> code, Address address, bool x86, bool with_text) {
    if (code.empty()) return std::nullopt;
    ZydisDecodedInstruction raw;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(x86 ? &zydis().decoder32 : &zydis().decoder, code.data(), code.size(), &raw, operands))) {
        return std::nullopt;
    }

    Instruction out;
    out.address = address;
    out.length = raw.length;
    std::memcpy(out.bytes.data(), code.data(), raw.length);

    char text[256];
    if (with_text && ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&zydis().formatter, &raw, operands, raw.operand_count_visible,
                                                     text, sizeof(text), address, nullptr))) {
        out.text = text;
    }

    out.is_branch = raw.meta.branch_type != ZYDIS_BRANCH_TYPE_NONE || raw.mnemonic == ZYDIS_MNEMONIC_RET;
    out.is_call = raw.mnemonic == ZYDIS_MNEMONIC_CALL;
    out.is_return = raw.mnemonic == ZYDIS_MNEMONIC_RET;
    out.is_conditional = raw.meta.category == ZYDIS_CATEGORY_COND_BR;
    out.stops = raw.mnemonic == ZYDIS_MNEMONIC_INT3 || raw.mnemonic == ZYDIS_MNEMONIC_UD2 || raw.mnemonic == ZYDIS_MNEMONIC_HLT;
    for (ZyanU8 i = 0; i < raw.operand_count_visible; ++i) {
        const ZydisDecodedOperand& op = operands[i];
        // 32-bit immediates in 32-bit code; 64-bit ones (mov rax, imm64) in 64-bit code.
        if (op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && !op.imm.is_relative && op.size == (x86 ? 32 : 64)) {
            const std::uint64_t v = x86 ? static_cast<std::uint32_t>(op.imm.value.u) : op.imm.value.u;
            if (v >= 0x10000) out.immediate = static_cast<Address>(v);
        }
        if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.type == ZYDIS_MEMOP_TYPE_MEM) {
            if (op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) out.writes_memory = true;
            if (op.actions & ZYDIS_OPERAND_ACTION_MASK_READ) out.reads_memory = true;
        }
        if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP &&
            (op.mem.type == ZYDIS_MEMOP_TYPE_MEM || op.mem.type == ZYDIS_MEMOP_TYPE_AGEN)) {
            ZyanU64 at = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&raw, &op, address, &at))) {
                out.memory_target = at;
                out.takes_address = op.mem.type == ZYDIS_MEMOP_TYPE_AGEN;
            }
        }
        // 32-bit code: [absolute address] (globals there are written into the instruction).
        if (x86 && op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_NONE &&
            op.mem.index == ZYDIS_REGISTER_NONE && op.mem.disp.has_displacement &&
            (op.mem.type == ZYDIS_MEMOP_TYPE_MEM || op.mem.type == ZYDIS_MEMOP_TYPE_AGEN)) {
            out.memory_target = static_cast<Address>(static_cast<std::uint32_t>(op.mem.disp.value));
            out.takes_address = op.mem.type == ZYDIS_MEMOP_TYPE_AGEN;
        }
        if (out.is_branch && !out.target && (op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative)) {
            ZyanU64 target = 0;
            if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&raw, &op, address, &target))) out.target = target;
        }
    }
    return out;
}

std::vector<Instruction> disassemble(const Process& process, Address address, std::size_t count) {
    std::vector<Instruction> out;
    std::vector<std::uint8_t> buffer(count * 15 + 16);
    std::size_t got = process.read(address, buffer.data(), buffer.size());
    if (got == 0) {
        // The end of the buffer may run into an unreadable page; read what we can, page by page.
        const Address page_end = (address | 0xFFF) + 1;
        got = process.read(address, buffer.data(), static_cast<std::size_t>(page_end - address));
    }
    std::size_t offset = 0;
    while (out.size() < count && offset < got) {
        auto instruction = decode({buffer.data() + offset, got - offset}, address + offset, process.pointer_size() == 4);
        if (!instruction) break;
        offset += instruction->length;
        out.push_back(std::move(*instruction));
    }
    return out;
}

std::optional<Instruction> instruction_before(const Process& process, Address address) {
    // Decode forward from a range of start points before `address`; the ones that land exactly
    // on it agree on the previous instruction most of the time. Prefer the most common answer.
    constexpr std::size_t kLookBack = 64;
    if (address < kLookBack) return std::nullopt;
    std::uint8_t buffer[kLookBack];
    if (process.read(address - kLookBack, buffer, kLookBack) != kLookBack) return std::nullopt;

    std::vector<std::pair<Instruction, int>> votes;
    for (std::size_t start = 0; start < kLookBack - 1; ++start) {
        std::size_t offset = start;
        std::optional<Instruction> last;
        while (offset < kLookBack) {
            auto instruction = decode({buffer + offset, kLookBack - offset}, address - kLookBack + offset, process.pointer_size() == 4);
            if (!instruction) break;
            offset += instruction->length;
            last = std::move(instruction);
        }
        if (offset != kLookBack || !last) continue;
        auto it = std::find_if(votes.begin(), votes.end(), [&](const auto& v) { return v.first.address == last->address; });
        if (it == votes.end()) {
            votes.emplace_back(std::move(*last), 1);
        } else {
            ++it->second;
        }
    }
    if (votes.empty()) return std::nullopt;
    return std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
}

namespace {

// Whether the instruction ending exactly at `address` is a call.
bool follows_call(const Process& process, Address address) {
    std::uint8_t buffer[8];
    if (address < sizeof(buffer) || process.read(address - sizeof(buffer), buffer, sizeof(buffer)) != sizeof(buffer)) {
        return false;
    }
    // call rel32 (5), call [rip+x] (6), call reg / [reg] / [reg+x] (2-7 with prefixes)
    for (const std::size_t length : {5, 6, 2, 3, 4, 7}) {
        const auto instruction = decode({buffer + sizeof(buffer) - length, length}, address - length, process.pointer_size() == 4);
        if (instruction && instruction->length == length && instruction->text.rfind("call", 0) == 0) return true;
    }
    return false;
}

}  // namespace

std::vector<Address> probable_callers(const Process& process, const ModuleMap& modules, Address stack_pointer,
                                      std::size_t max_callers, std::size_t stack_bytes) {
    std::vector<Address> out;
    // Stack slots are pointer-sized: 4 bytes in 32-bit games.
    const std::size_t slot = process.pointer_size();
    std::vector<std::uint8_t> stack(stack_bytes);
    const std::size_t got = process.read(stack_pointer, stack.data(), stack.size()) / slot;
    for (std::size_t i = 0; i < got && out.size() < max_callers; ++i) {
        Address value = 0;
        std::memcpy(&value, stack.data() + i * slot, slot);
        if (!modules.find(value)) continue;
        if (follows_call(process, value)) out.push_back(value);
    }
    return out;
}

}  // namespace mmod
