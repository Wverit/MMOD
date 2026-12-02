#include "mmod/core/pe.hpp"
#include "mmod/core/symbols.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>

namespace mmod {
namespace {

template <class T>
bool readAt(const std::function<std::size_t(std::uint32_t, void*, std::size_t)>& read, std::uint32_t rva, T* out) {
    return read(rva, out, sizeof(T)) == sizeof(T);
}

std::string readString(const std::function<std::size_t(std::uint32_t, void*, std::size_t)>& read, std::uint32_t rva,
                       std::size_t max = 512) {
    std::string out;
    char chunk[64];
    while (out.size() < max) {
        const std::size_t got = read(rva + static_cast<std::uint32_t>(out.size()), chunk, sizeof(chunk));
        if (got == 0) break;
        for (std::size_t i = 0; i < got; ++i) {
            if (chunk[i] == '\0') return out;
            out += chunk[i];
        }
    }
    return out;
}

}  // namespace

std::optional<PeImage> PeImage::from_process(const Process& process, Address base, std::string* error) {
    PeImage image;
    image.image_base_ = base;
    image.reader_ = [&process, base](std::uint32_t rva, void* out, std::size_t size) {
        return process.read(base + rva, out, size);
    };
    if (!image.parse(error)) return std::nullopt;
    // The reader refers to `process`; keep only what was parsed plus a reader that copies it.
    return image;
}

std::optional<PeImage> PeImage::from_file(const std::filesystem::path& file, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "Can't open " + file.string() + ".";
        return std::nullopt;
    }
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto rawRead = [&raw](std::uint32_t offset, void* out, std::size_t size) -> std::size_t {
        if (offset >= raw.size()) return 0;
        const std::size_t n = std::min(size, raw.size() - offset);
        std::memcpy(out, raw.data() + offset, n);
        return n;
    };
    // Headers first (they're at the same offsets in the file and in memory).
    PeImage headers;
    headers.reader_ = rawRead;
    if (!headers.parse(error)) return std::nullopt;
    if (headers.image_size_ > 0x40000000) {
        if (error) *error = "The file says it's bigger than 1 GB in memory; it doesn't look like a program.";
        return std::nullopt;
    }
    // Lay the sections out as Windows would load them.
    auto laid = std::make_shared<std::vector<std::uint8_t>>(headers.image_size_, std::uint8_t{0});
    const std::size_t headerBytes = std::min<std::size_t>(raw.size(), headers.sections_.empty() ? raw.size() : headers.sections_.front().rva);
    std::memcpy(laid->data(), raw.data(), std::min(headerBytes, laid->size()));
    for (const auto& s : headers.sections_) {
        if (s.file_offset >= raw.size() || s.rva >= laid->size()) continue;
        const std::size_t n = std::min<std::size_t>({s.file_size, s.size ? s.size : s.file_size, raw.size() - s.file_offset,
                                                     laid->size() - s.rva});
        std::memcpy(laid->data() + s.rva, raw.data() + s.file_offset, n);
    }
    PeImage image;
    image.file_ = laid;
    image.reader_ = [laid](std::uint32_t rva, void* out, std::size_t size) -> std::size_t {
        if (rva >= laid->size()) return 0;
        const std::size_t n = std::min(size, laid->size() - rva);
        std::memcpy(out, laid->data() + rva, n);
        return n;
    };
    if (!image.parse(error)) return std::nullopt;
    return image;
}

bool PeImage::parse(std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    IMAGE_DOS_HEADER dos{};
    if (!readAt(reader_, 0, &dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) return fail("This isn't a Windows program (no MZ header).");
    DWORD signature = 0;
    IMAGE_FILE_HEADER fh{};
    const auto nt = static_cast<std::uint32_t>(dos.e_lfanew);
    if (!readAt(reader_, nt, &signature) || signature != IMAGE_NT_SIGNATURE || !readAt(reader_, nt + 4, &fh)) {
        return fail("This isn't a Windows program (no PE header).");
    }
    dll_ = (fh.Characteristics & IMAGE_FILE_DLL) != 0;
    const std::uint32_t optional = nt + 4 + sizeof(IMAGE_FILE_HEADER);
    WORD magic = 0;
    readAt(reader_, optional, &magic);
    IMAGE_DATA_DIRECTORY dirs[IMAGE_NUMBEROF_DIRECTORY_ENTRIES]{};
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        IMAGE_OPTIONAL_HEADER64 oh{};
        if (!readAt(reader_, optional, &oh)) return fail("The program's headers are cut short.");
        is64_ = true;
        if (!image_base_) image_base_ = oh.ImageBase;
        image_size_ = oh.SizeOfImage;
        entry_ = oh.AddressOfEntryPoint;
        std::memcpy(dirs, oh.DataDirectory, sizeof(dirs));
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        IMAGE_OPTIONAL_HEADER32 oh{};
        if (!readAt(reader_, optional, &oh)) return fail("The program's headers are cut short.");
        if (!image_base_) image_base_ = oh.ImageBase;
        image_size_ = oh.SizeOfImage;
        entry_ = oh.AddressOfEntryPoint;
        std::memcpy(dirs, oh.DataDirectory, sizeof(dirs));
    } else {
        return fail("Unknown kind of PE optional header.");
    }
    const std::uint32_t sectionTable = optional + fh.SizeOfOptionalHeader;
    sections_.clear();
    for (WORD i = 0; i < fh.NumberOfSections && i < 96; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!readAt(reader_, sectionTable + i * sizeof(sh), &sh)) break;
        PeSection s;
        s.name.assign(reinterpret_cast<const char*>(sh.Name), strnlen(reinterpret_cast<const char*>(sh.Name), 8));
        s.rva = sh.VirtualAddress;
        s.size = sh.Misc.VirtualSize;
        s.file_offset = sh.PointerToRawData;
        s.file_size = sh.SizeOfRawData;
        s.characteristics = sh.Characteristics;
        sections_.push_back(s);
    }

    // Imports: per DLL, the names (or ordinals) and the IAT slot each is written to.
    imports_.clear();
    if (const auto& d = dirs[IMAGE_DIRECTORY_ENTRY_IMPORT]; d.VirtualAddress && d.Size) {
        for (std::uint32_t at = d.VirtualAddress; imports_.size() < 100000; at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
            IMAGE_IMPORT_DESCRIPTOR desc{};
            if (!readAt(reader_, at, &desc) || (!desc.Name && !desc.FirstThunk)) break;
            const std::string dll = readString(reader_, desc.Name, 256);
            const std::uint32_t names = desc.OriginalFirstThunk ? desc.OriginalFirstThunk : desc.FirstThunk;
            const std::uint32_t entry = is64_ ? 8 : 4;
            for (std::uint32_t i = 0; i < 65536; ++i) {
                std::uint64_t thunk = 0;
                if (reader_(names + i * entry, &thunk, entry) != entry || thunk == 0) break;
                PeImport imp;
                imp.dll = dll;
                imp.slot_rva = desc.FirstThunk + i * entry;
                const std::uint64_t ordinalFlag = is64_ ? IMAGE_ORDINAL_FLAG64 : IMAGE_ORDINAL_FLAG32;
                if (thunk & ordinalFlag) {
                    imp.name = "#" + std::to_string(thunk & 0xFFFF);
                } else {
                    imp.name = readString(reader_, static_cast<std::uint32_t>(thunk) + 2, 256);
                }
                imports_.push_back(std::move(imp));
            }
        }
    }

    // Exports.
    exports_.clear();
    if (const auto& d = dirs[IMAGE_DIRECTORY_ENTRY_EXPORT]; d.VirtualAddress && d.Size) {
        IMAGE_EXPORT_DIRECTORY ed{};
        if (readAt(reader_, d.VirtualAddress, &ed) && ed.NumberOfFunctions < 1'000'000) {
            std::vector<std::uint32_t> functions(ed.NumberOfFunctions);
            std::vector<std::uint32_t> names(ed.NumberOfNames);
            std::vector<std::uint16_t> ordinals(ed.NumberOfNames);
            reader_(ed.AddressOfFunctions, functions.data(), functions.size() * 4);
            reader_(ed.AddressOfNames, names.data(), names.size() * 4);
            reader_(ed.AddressOfNameOrdinals, ordinals.data(), ordinals.size() * 2);
            std::vector<std::string> nameOf(functions.size());
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (ordinals[i] < nameOf.size()) nameOf[ordinals[i]] = readString(reader_, names[i], 512);
            }
            for (std::size_t i = 0; i < functions.size(); ++i) {
                if (!functions[i]) continue;
                PeExport e;
                e.name = nameOf[i];
                e.ordinal = ed.Base + static_cast<std::uint32_t>(i);
                e.rva = functions[i];
                if (e.rva >= d.VirtualAddress && e.rva < d.VirtualAddress + d.Size) e.forward = readString(reader_, e.rva, 256);
                exports_.push_back(std::move(e));
            }
        }
    }

    // The function table (x64): RUNTIME_FUNCTION entries, plus split pieces pointing back to the
    // main part (UNW_FLAG_CHAININFO).
    functions_.clear();
    chained_.clear();
    if (const auto& d = dirs[IMAGE_DIRECTORY_ENTRY_EXCEPTION]; is64_ && d.VirtualAddress && d.Size) {
        std::vector<RUNTIME_FUNCTION> table(d.Size / sizeof(RUNTIME_FUNCTION));
        const std::size_t got = reader_(d.VirtualAddress, table.data(), table.size() * sizeof(RUNTIME_FUNCTION));
        table.resize(got / sizeof(RUNTIME_FUNCTION));
        functions_.reserve(table.size());
        for (const auto& f : table) {
            if (!f.BeginAddress || f.EndAddress <= f.BeginAddress) continue;
            functions_.push_back({f.BeginAddress, f.EndAddress});
            std::uint8_t info[4] = {};
            if (reader_(f.UnwindData, info, 4) == 4 && ((info[0] >> 3) & UNW_FLAG_CHAININFO)) {
                RUNTIME_FUNCTION parent{};
                const std::uint32_t at = f.UnwindData + 4 + ((info[2] + 1u) & ~1u) * 2;
                if (readAt(reader_, at, &parent)) chained_.emplace_back(f.BeginAddress, parent.BeginAddress);
            }
        }
        std::sort(functions_.begin(), functions_.end(), [](const PeFunction& a, const PeFunction& b) { return a.start < b.start; });
        std::sort(chained_.begin(), chained_.end());
    }
    return true;
}

std::optional<PeFunction> PeImage::function_at(std::uint32_t rva) const {
    auto it = std::upper_bound(functions_.begin(), functions_.end(), rva, [](std::uint32_t v, const PeFunction& f) { return v < f.start; });
    if (it == functions_.begin()) return std::nullopt;
    --it;
    if (rva >= it->end) return std::nullopt;
    auto find = [&](std::uint32_t start) -> const PeFunction* {
        auto at = std::lower_bound(functions_.begin(), functions_.end(), start,
                                   [](const PeFunction& a, std::uint32_t v) { return a.start < v; });
        return at != functions_.end() && at->start == start ? &*at : nullptr;
    };
    // A piece split off a function: the main part is where it starts.
    auto root = [&](PeFunction f) {
        for (int depth = 0; depth < 16; ++depth) {
            const auto c = std::lower_bound(chained_.begin(), chained_.end(), std::make_pair(f.start, std::uint32_t{0}));
            if (c == chained_.end() || c->first != f.start) break;
            const PeFunction* main = find(c->second);
            if (!main) break;
            f = *main;
        }
        return f;
    };
    PeFunction f = root(*it);
    // The pieces that follow it directly are the same function too (the compiler splits a function
    // into several table entries, e.g. its prologue and its body): it ends where the last one does.
    // Pieces elsewhere (moved-away cold code) don't make it longer.
    for (int pieces = 0; pieces < 256; ++pieces) {
        const PeFunction* next = find(f.end);
        if (!next || next->start == f.start || root(*next).start != f.start) break;
        f.end = next->end;
    }
    return f;
}

const PeSection* PeImage::section_at(std::uint32_t rva) const {
    for (const auto& s : sections_) {
        if (rva >= s.rva && rva < s.rva + std::max(s.size, s.file_size)) return &s;
    }
    return nullptr;
}

std::size_t PeImage::read(std::uint32_t rva, void* out, std::size_t size) const {
    return reader_ ? reader_(rva, out, size) : 0;
}

std::string PeImage::name_at(std::uint32_t rva) const {
    for (const auto& e : exports_) {
        if (e.rva == rva && !e.name.empty()) return e.name;
    }
    for (const auto& i : imports_) {
        if (i.slot_rva == rva) return i.dll + "!" + i.name;
    }
    return {};
}

namespace {

// A module's tables, read once per module (a big game's function table is several MB). Only the
// parsed tables are used from the cache, never its reader (the Process may be gone).
std::shared_ptr<PeImage> cachedImage(const Process& process, const ModuleInfo& module) {
    static std::mutex lock;
    static std::map<std::pair<std::uint32_t, Address>, std::shared_ptr<PeImage>> cache;
    std::lock_guard guard(lock);
    auto& entry = cache[{process.pid(), module.base}];
    if (!entry) {
        auto parsed = PeImage::from_process(process, module.base);
        if (!parsed) return nullptr;
        entry = std::make_shared<PeImage>(std::move(*parsed));
    }
    return entry;
}

}  // namespace

std::string module_symbol(const Process& process, const ModuleMap& modules, Address address) {
    const auto* module = modules.find(address);
    if (!module) return {};
    const auto image = cachedImage(process, *module);
    if (!image) return {};
    std::string name = image->name_at(static_cast<std::uint32_t>(address - module->base));
    if (name.empty()) {
        // Debug symbols (.pdb next to the module), when the game ships them.
        if (const auto symbol = pdb_symbol(*module, address); symbol && symbol->displacement == 0) name = symbol->name;
    }
    if (name.empty() || name.find('!') != std::string::npos) return name;
    return std::string(module->name.begin(), module->name.end()) + "!" + name;
}

std::optional<std::pair<Address, Address>> function_bounds(const Process& process, const ModuleMap& modules, Address address) {
    const auto* module = modules.find(address);
    if (!module) return std::nullopt;
    const auto image = cachedImage(process, *module);
    if (!image) return std::nullopt;
    const auto f = image->function_at(static_cast<std::uint32_t>(address - module->base));
    if (!f) return std::nullopt;
    return std::pair{module->base + f->start, module->base + f->end};
}

std::optional<Address> function_start(const Process& process, const ModuleMap& modules, Address address,
                                      std::size_t max_back) {
    if (const auto bounds = function_bounds(process, modules, address)) return bounds->first;
    const Address from = address > max_back ? address - max_back : 0;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(address - from) + 1);
    if (process.read(from, bytes.data(), bytes.size()) != bytes.size()) return std::nullopt;
    // Walk back over the function's own bytes to the padding before it.
    for (std::size_t i = bytes.size() - 1; i > 0; --i) {
        const Address at = from + i;
        if (at % 16 != 0) continue;
        const std::uint8_t before = bytes[i - 1];
        if (before == 0xCC || before == 0xC3 || before == 0x90) {
            // A real boundary: the function doesn't start with padding itself.
            if (bytes[i] != 0xCC) return at;
        }
    }
    return std::nullopt;
}

}  // namespace mmod
