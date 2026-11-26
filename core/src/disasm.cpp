#include "mmod/core/disasm.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstring>

namespace mmod {
namespace {

struct Zydis {
    ZydisDecoder decoder;
    ZydisFormatter formatter;
    Zydis() {
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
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

std::optional<Instruction> decode(std::span<const std::uint8_t> code, Address address) {
    if (code.empty()) return std::nullopt;
    ZydisDecodedInstruction raw;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&zydis().decoder, code.data(), code.size(), &raw, operands))) {
        return std::nullopt;
    }

    Instruction out;
    out.address = address;
    out.length = raw.length;
    std::memcpy(out.bytes.data(), code.data(), raw.length);

    char text[256];
    if (ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&zydis().formatter, &raw, operands, raw.operand_count_visible,
                                                     text, sizeof(text), address, nullptr))) {
        out.text = text;
    }

    out.is_branch = raw.meta.branch_type != ZYDIS_BRANCH_TYPE_NONE || raw.mnemonic == ZYDIS_MNEMONIC_RET;
    for (ZyanU8 i = 0; i < raw.operand_count_visible; ++i) {
        const ZydisDecodedOperand& op = operands[i];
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
        auto instruction = decode({buffer.data() + offset, got - offset}, address + offset);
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
            auto instruction = decode({buffer + offset, kLookBack - offset}, address - kLookBack + offset);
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
        const auto instruction = decode({buffer + sizeof(buffer) - length, length}, address - length);
        if (instruction && instruction->length == length && instruction->text.rfind("call", 0) == 0) return true;
    }
    return false;
}

}  // namespace

std::vector<Address> probable_callers(const Process& process, const ModuleMap& modules, Address stack_pointer,
                                      std::size_t max_callers, std::size_t stack_bytes) {
    std::vector<Address> out;
    std::vector<std::uint64_t> stack(stack_bytes / 8);
    const std::size_t got = process.read(stack_pointer, stack.data(), stack.size() * 8) / 8;
    for (std::size_t i = 0; i < got && out.size() < max_callers; ++i) {
        const Address value = stack[i];
        if (!modules.find(value)) continue;
        if (follows_call(process, value)) out.push_back(value);
    }
    return out;
}

}  // namespace mmod
