#include "mmod/core/unreal.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cwctype>
#include <set>
#include <sstream>
#include <unordered_map>

#include "mmod/core/scanner.hpp"
#include "mmod/core/value.hpp"

namespace mmod::unreal {
namespace {

constexpr std::size_t kChunkElements = 64 * 1024;  // FChunkedFixedUObjectArray chunk size

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string hex(std::uint64_t v) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << v;
    return out.str();
}

// Writable memory regions inside a module.
std::vector<MemoryRegion> module_data(const Process& process, const ModuleInfo& module) {
    std::vector<MemoryRegion> out;
    for (const auto& r : process.regions()) {
        if (r.base >= module.base && r.base < module.base + module.size && r.writable()) out.push_back(r);
    }
    return out;
}

}  // namespace

bool named_like_unreal(const Process& process) {
    const std::string name = lower(std::string(process.name().begin(), process.name().end()));
    for (const char* suffix : {"-win64-shipping.exe", "-win64-test.exe", "-win64-development.exe"}) {
        if (name.ends_with(suffix)) return true;
    }
    return false;
}

bool Property::is_object() const {
    return type == "ObjectProperty" || type == "ClassProperty" || type == "WeakObjectProperty" ||
           type == "SoftObjectProperty" || type == "LazyObjectProperty" || type == "InterfaceProperty";
}

// ---- Attaching ----------------------------------------------------------------------------

std::unique_ptr<Reader> Reader::attach(const Process& process, const ModuleMap& modules, std::string* error) {
    std::string scratch;
    if (!error) error = &scratch;
    // The main module is the game's EXE: the one whose name matches the process.
    const ModuleInfo* main = nullptr;
    for (const auto& m : modules.modules()) {
        if (_wcsicmp(m.name.c_str(), process.name().c_str()) == 0) main = &m;
    }
    if (!main) {
        *error = "The game's main module isn't loaded.";
        return nullptr;
    }
    std::unique_ptr<Reader> reader(new Reader(process, *main));
    if (!reader->find_names(error) || !reader->find_objects_array(error) ||
        !reader->find_property_extra(error)) {
        return nullptr;
    }
    reader->find_gworld();
    reader->find_version(process.path());
    return reader;
}

void Reader::find_version(const std::wstring& exe) {
    // The engine's build string, "++UE4+Release-4.27" (in ASCII or UTF-16), somewhere in the EXE.
    std::ifstream in(std::filesystem::path(exe), std::ios::binary);
    if (!in) return;
    std::string carry;
    std::vector<char> chunk(1 << 22);
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got == 0) break;
        std::string data = carry + std::string(chunk.data(), got);
        // UTF-16: drop the zero bytes of ASCII characters, so both read the same.
        std::string narrow;
        for (std::size_t i = 0; i + 1 < data.size(); i += 2) {
            if (data[i + 1] == 0 && data[i] != 0) narrow += data[i];
            else narrow += '\x01';
        }
        for (const std::string* text : {&data, &narrow}) {
            for (const char* marker : {"++UE4+Release-", "++UE5+Release-"}) {
                const auto at = text->find(marker);
                if (at == std::string::npos) continue;
                std::string version;
                for (std::size_t i = at + std::strlen(marker); i < text->size() && version.size() < 8; ++i) {
                    const char c = (*text)[i];
                    if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') break;
                    version += c;
                }
                if (!version.empty()) {
                    version_ = version;
                    return;
                }
            }
        }
        carry = data.substr(data.size() > 64 ? data.size() - 64 : 0);
        if (carry.size() % 2) carry.erase(0, 1);  // keep UTF-16 aligned
    }
}

std::string Reader::engine_name() const {
    if (!version_.empty()) return "Unreal Engine " + version_;
    return unreal4_ ? "Unreal Engine 4" : "Unreal Engine 5";
}

bool Reader::find_names(std::string* error) {
    // FNamePool's first block starts with the entries "None" and "ByteProperty".
    Scanner scanner(*process_);
    ScanOptions options;
    options.aligned = false;
    scanner.first_scan(ValueType::Bytes,
                       {ScanType::Exact, "4E 6F 6E 65 ?? ?? 42 79 74 65 50 72 6F 70 65 72 74 79"}, options);
    const auto data = module_data(*process_, main_);
    for (const auto& hit : scanner.results(100)) {
        const Address block = hit.address - 2;  // the 2-byte entry header comes first
        const auto header = read<std::uint16_t>(block);
        if ((header >> 6) != 4 || (header & 1) != 0) continue;  // Len 4, not wide
        // FNamePool: { FRWLock Lock; uint32 CurrentBlock; uint32 CurrentByteCursor; uint8* Blocks[8192]; }
        // so the module holds a pointer to this block 16 bytes into the pool.
        for (const auto& region : data) {
            std::vector<Address> words(region.size / sizeof(Address));
            const std::size_t got = process_->read(region.base, words.data(), words.size() * sizeof(Address));
            for (std::size_t k = 0; k < got / sizeof(Address); ++k) {
                if (words[k] != block) continue;
                const Address pool = region.base + k * sizeof(Address) - 0x10;
                if (read<std::uint32_t>(pool + 0x8) >= 8192) continue;  // CurrentBlock
                names_ = pool;
                if (name(0) == "None") return true;
                names_ = 0;
            }
        }
    }
    if (find_legacy_names()) return true;
    *error = "Couldn't find Unreal's name table. This may not be an Unreal Engine game.";
    return false;
}

bool Reader::find_legacy_names() {
    // Unreal 4 before 4.23: TNameEntryArray, a table of chunk pointers (16384 entries each) to
    // FNameEntry {FNameEntry* HashNext; int32 Index; ...; char Name[] at +0x10}. The module holds a
    // pointer to the table.
    auto text = [&](Address entry) {
        char buffer[16] = {};
        process_->read(entry + 0x10, buffer, sizeof(buffer) - 1);
        return std::string(buffer);
    };
    for (const auto& region : module_data(*process_, main_)) {
        std::vector<Address> words(region.size / sizeof(Address));
        const std::size_t got = process_->read(region.base, words.data(), words.size() * sizeof(Address)) / sizeof(Address);
        for (std::size_t k = 0; k < got; ++k) {
            const Address table = words[k];
            if (table < 0x10000 || (table >= main_.base && table < main_.base + main_.size)) continue;
            const Address chunk = read<Address>(table);
            if (!chunk) continue;
            const Address first = read<Address>(chunk);
            if (!first || text(first) != "None") continue;
            const Address second = read<Address>(chunk + 8);
            if (!second || text(second) != "ByteProperty") continue;
            names_ = table;
            legacy_ = true;
            return true;
        }
    }
    return false;
}

bool Reader::find_legacy_chunk_table() {
    // TStaticIndirectArray<UObjectBase*, ..., 16384>: in the module, a table of chunk pointers
    // (16384 UObject* each), then the element count and chunk count. Object i says it's i.
    for (const auto& region : module_data(*process_, main_)) {
        std::vector<Address> words(region.size / sizeof(Address));
        const std::size_t got = process_->read(region.base, words.data(), words.size() * sizeof(Address)) / sizeof(Address);
        for (std::size_t k = 0; k + 1 < got; ++k) {
            const Address chunk0 = words[k];
            if (chunk0 < 0x10000 || (chunk0 >= main_.base && chunk0 < main_.base + main_.size)) continue;
            int good = 0;
            std::vector<Address> items(64);
            if (process_->read(chunk0, items.data(), items.size() * 8) != items.size() * 8) continue;
            for (std::int32_t i = 0; i < 64; ++i) {
                if (items[static_cast<std::size_t>(i)] && read<std::int32_t>(items[static_cast<std::size_t>(i)] + layout_.object_index) == i) ++good;
            }
            if (good < 48) continue;
            // The counts after the table: {int32 NumElements, int32 NumChunks}, the chunks used
            // before them and nulls in between.
            for (std::size_t c = 1; c < 1100 && k + c < got; ++c) {
                const Address w = words[k + c];
                const auto num = static_cast<std::int32_t>(w & 0xFFFFFFFF);
                const auto chunks = static_cast<std::int32_t>(w >> 32);
                if (chunks >= 1 && chunks <= static_cast<std::int32_t>(c) && num > 0 && (num + 16383) / 16384 == chunks) {
                    bool used = true;
                    for (std::int32_t j = 0; j < chunks; ++j) used = used && words[k + static_cast<std::size_t>(j)] != 0;
                    bool empty = true;
                    for (std::size_t j = static_cast<std::size_t>(chunks); j < c; ++j) empty = empty && words[k + j] == 0;
                    if (used && empty && c >= 64) {
                        objects_ = region.base + k * 8;
                        legacy_count_offset_ = c * 8;
                        layout_.item_size = 8;
                        return true;
                    }
                }
                if (w && (w < 0x10000 || c > 512)) break;
            }
        }
    }
    return false;
}

bool Reader::find_legacy_objects(std::string* error) {
    if (find_legacy_chunk_table()) return true;
    // Unreal 4 before 4.20 or so keeps every object in one array of UObject* that no static
    // pointer leads to (in the versions seen), so it's found from an object that is surely in it:
    // the class "Class", whose class is itself.
    std::uint32_t class_name_index = 0;
    for (std::uint32_t i = 0; i < 4096 && !class_name_index; ++i) {
        if (read_name_entry(i) == "Class") class_name_index = i;
    }
    if (!class_name_index) {
        *error = "Found Unreal's names but not the name \"Class\".";
        return false;
    }
    Address class_class = 0;
    const auto regions = process_->regions();
    for (const auto& r : regions) {
        if (class_class || !r.readable() || !r.writable() || r.executable() || r.type != 0x20000 || r.size > (512u << 20)) continue;
        std::vector<std::uint8_t> data(r.size);
        const std::size_t got = process_->read(r.base, data.data(), data.size());
        for (std::size_t o = 0; o + layout_.object_name + 4 <= got; o += 8) {
            std::uint32_t n = 0;
            Address cls = 0;
            std::memcpy(&n, &data[o + layout_.object_name], 4);
            if (n != class_name_index) continue;
            std::memcpy(&cls, &data[o + layout_.object_class], 8);
            if (cls == r.base + o) {
                class_class = cls;
                break;
            }
        }
    }
    if (!class_class) {
        *error = "Found Unreal's names but not its objects (an Unreal 4 version MMOD doesn't know?).";
        return false;
    }
    const auto index = read<std::int32_t>(class_class + layout_.object_index);
    for (const auto& r : regions) {
        if (!r.readable() || r.executable() || r.size > (512u << 20)) continue;
        std::vector<Address> words(r.size / 8);
        const std::size_t got = process_->read(r.base, words.data(), words.size() * 8) / 8;
        for (std::size_t k = 0; k < got; ++k) {
            if (words[k] != class_class) continue;
            const Address base = r.base + k * 8 - static_cast<Address>(index) * 8;
            int good = 0;
            for (std::int32_t i = 0; i < 64; ++i) {
                const Address o = read<Address>(base + static_cast<Address>(i) * 8);
                if (o && read<std::int32_t>(o + layout_.object_index) == i) ++good;
            }
            if (good < 48) continue;
            // How many: up to the last object that says its own index (gaps are freed objects).
            // The array grows by moving, and an old copy can still be lying around: the live one
            // is the longest.
            std::int32_t last = 0, misses = 0;
            for (std::int32_t i = 0; misses < 4096 && i < (1 << 24); ++i) {
                const Address o = read<Address>(base + static_cast<Address>(i) * 8);
                if (o && read<std::int32_t>(o + layout_.object_index) == i) {
                    last = i;
                    misses = 0;
                } else {
                    ++misses;
                }
            }
            if (last + 1 > legacy_count_) {
                legacy_count_ = last + 1;
                objects_ = base;
                layout_.item_size = 8;
            }
        }
    }
    if (objects_) return true;
    *error = "Found Unreal's names but not the list of its objects.";
    return false;
}

bool Reader::find_objects_array(std::string* error) {
    // FChunkedFixedUObjectArray: { FUObjectItem** Objects; FUObjectItem* PreAllocated;
    //   int32 MaxElements; int32 NumElements; int32 MaxChunks; int32 NumChunks; }
    // Several places can look like this; the real one is the biggest that checks out.
    std::int32_t best = 0;
    for (const auto& region : module_data(*process_, main_)) {
        std::vector<std::uint8_t> data(region.size);
        if (process_->read(region.base, data.data(), data.size()) != data.size()) continue;
        for (std::size_t o = 0; o + 32 <= data.size(); o += 8) {
            Address chunks = 0;
            std::int32_t v[4];
            std::memcpy(&chunks, &data[o], 8);
            std::memcpy(v, &data[o + 16], 16);
            const std::int32_t max = v[0], num = v[1], max_chunks = v[2], num_chunks = v[3];
            if (!chunks || num < 8 || num <= best || num > max || max > (1 << 25)) continue;
            if (max_chunks != (max + 65535) / 65536 || num_chunks != (num + 65535) / 65536) continue;

            // Check it: object i must say its own index is i.
            const Address chunk0 = read<Address>(chunks);
            // FUObjectItem: 24 bytes with the object first (Unreal 4.20 to 5.6), or with it 8
            // bytes in (Unreal 5.7); 16 bytes in older builds.
            bool matched = false;
            for (const auto& [item, at] : {std::pair<std::size_t, std::size_t>{24, 0}, {24, 8}, {16, 0}}) {
                int checked = 0;
                int good = 0;
                for (std::int32_t i = 0; i < std::min(num, 64); ++i) {
                    const Address obj = read<Address>(chunk0 + i * item + at);
                    if (!obj) continue;
                    ++checked;
                    if (read<std::int32_t>(obj + layout_.object_index) == i) ++good;
                }
                if (checked >= 8 && good * 10 >= checked * 9 && !matched) {
                    objects_ = region.base + o;
                    layout_.item_size = item;
                    layout_.item_object = at;
                    best = num;
                    matched = true;
                }
            }
        }
    }
    if (objects_) return true;
    if (legacy_) return find_legacy_objects(error);  // Unreal 4 before the chunked array
    *error = "Found Unreal's names but not its object list.";
    return false;
}

bool Reader::find_legacy_property_layout(Address actor) {
    // Before 4.25 a struct's fields are UProperty objects in its Children list (UField::Next
    // chains them), named by their own FName. Work the offsets out from things every game has:
    // Actor's parent is Object (UStruct::SuperStruct), Object is 0x28 bytes and Vector 12
    // (PropertiesSize), and Vector's X, Y, Z sit at 0, 4 and 8 (UProperty::Offset_Internal).
    const Address object = find_class("Object");
    Address vector = 0;
    for (std::int32_t i = 0, n = object_count(); i < n && !vector; ++i) {
        const Address o = object_at(i);
        if (o && object_name(o) == "Vector" && class_name(o) == "ScriptStruct") vector = o;
    }
    if (!object || !vector) return false;
    Layout trial = layout_;
    trial.field_next = 0x28;
    trial.field_name = layout_.object_name;
    trial.struct_super = 0;
    for (std::size_t off = 0x28; off <= 0x50 && !trial.struct_super; off += 8) {
        if (read<Address>(actor + off) == object) trial.struct_super = off;
    }
    if (!trial.struct_super) return false;
    trial.struct_properties = 0;
    for (std::size_t off = trial.struct_super + 8; off <= trial.struct_super + 0x30 && !trial.struct_properties; off += 8) {
        const Address first = read<Address>(vector + off);
        if (first && is_object(first) && object_name(first) == "X" && class_name(first) == "FloatProperty") trial.struct_properties = off;
    }
    if (!trial.struct_properties) return false;
    trial.struct_size = 0;
    for (std::size_t off = trial.struct_properties + 8; off <= trial.struct_properties + 0x20 && !trial.struct_size; off += 4) {
        if (read<std::int32_t>(object + off) == 0x28 && read<std::int32_t>(vector + off) == 12) trial.struct_size = off;
    }
    const Address x = read<Address>(vector + trial.struct_properties);
    const Address y = read<Address>(x + trial.field_next);
    const Address z = y ? read<Address>(y + trial.field_next) : 0;
    if (!z || !trial.struct_size) return false;
    trial.property_offset = 0;
    for (std::size_t off = 0x30; off <= 0x70 && !trial.property_offset; off += 4) {
        if (read<std::int32_t>(x + off) == 0 && read<std::int32_t>(y + off) == 4 && read<std::int32_t>(z + off) == 8) trial.property_offset = off;
    }
    trial.property_array_dim = 0x30;
    trial.property_element_size = 0x34;
    if (!trial.property_offset || read<std::int32_t>(x + 0x30) != 1 || read<std::int32_t>(x + 0x34) != 4) return false;
    // Type data (an ObjectProperty's class): Actor.RootComponent points to SceneComponent.
    Address field = read<Address>(actor + trial.struct_properties);
    for (int n = 0; field && n < 2000; ++n, field = read<Address>(field + trial.field_next)) {
        if (object_name(field) != "RootComponent") continue;
        for (std::size_t off = 0x50; off <= 0xA0; off += 8) {
            const Address p = read<Address>(field + off);
            if (p && is_object(p) && class_name(p) == "Class" && object_name(p) == "SceneComponent") {
                trial.property_extra = off;
                layout_ = trial;
                legacy_props_ = true;
                unreal4_ = true;
                return true;
            }
        }
        break;
    }
    return false;
}

bool Reader::find_property_extra(std::string* error) {
    // An ObjectProperty stores the class it points to right after the common FProperty data.
    // Actor.RootComponent exists in every UE game and points to SceneComponent.
    const Address actor = find_class("Actor");
    if (!actor) {
        *error = "Found Unreal's objects but not the Actor class.";
        return false;
    }
    if (legacy_ && find_legacy_property_layout(actor)) return true;
    // FField's owner is 8 bytes in Unreal 5 but 16 in Unreal 4.25-4.27 (FFieldVariant: a pointer
    // and a flag), which moves everything after it 8 bytes on: try both.
    for (const std::size_t shift : {std::size_t{0}, std::size_t{8}}) {
        Layout trial = layout_;
        trial.field_next = 0x18 + shift;
        trial.field_name = 0x20 + shift;
        trial.property_array_dim = 0x30 + shift;
        trial.property_element_size = 0x34 + shift;
        trial.property_offset = 0x44 + shift;
        Address field = read<Address>(actor + trial.struct_properties);
        for (int n = 0; field && n < 500; ++n) {
            if (name(read<std::uint32_t>(field + trial.field_name)) == "RootComponent") {
                for (std::size_t off = 0x60; off <= 0xA0; off += 8) {
                    const Address p = read<Address>(field + off);
                    if (p && is_object(p) && class_name(p) == "Class" && object_name(p) == "SceneComponent") {
                        trial.property_extra = off;
                        layout_ = trial;
                        unreal4_ = shift != 0;
                        return true;
                    }
                }
                break;
            }
            field = read<Address>(field + trial.field_next);
        }
    }
    *error = "Couldn't work out this engine version's property layout.";
    return false;
}

void Reader::find_gworld() {
    std::set<Address> worlds;
    const std::int32_t count = object_count();
    for (std::int32_t i = 0; i < count; ++i) {
        const Address obj = object_at(i);
        if (obj && class_name(obj) == "World" && object_name(obj).rfind("Default__", 0) != 0) worlds.insert(obj);
    }
    if (worlds.empty()) return;
    // Several static pointers can point at a World (GWorld, but also caches of preview or
    // transient worlds that may go away). Prefer the one whose world is being played: it has a
    // game instance. Ties go to the first one found.
    std::vector<Address> played, others;
    for (const auto& region : module_data(*process_, main_)) {
        std::vector<Address> words(region.size / sizeof(Address));
        const std::size_t got = process_->read(region.base, words.data(), words.size() * sizeof(Address));
        for (std::size_t k = 0; k < got / sizeof(Address); ++k) {
            if (!worlds.count(words[k])) continue;
            const Address slot = region.base + k * sizeof(Address);
            bool is_played = false;
            if (live_world(slot, &is_played)) (is_played ? played : others).push_back(slot);
        }
    }
    gworld_candidates_ = played;
    gworld_candidates_.insert(gworld_candidates_.end(), others.begin(), others.end());
    if (!gworld_candidates_.empty()) gworld_ = gworld_candidates_.front();
}

bool Reader::live_world(Address slot, bool* played) const {
    const Address w = read<Address>(slot);
    if (!w || !is_object(w) || class_name(w) != "World") return false;
    if (played) {
        *played = false;
        if (const auto p = find_property(class_of(w), "OwningGameInstance")) {
            *played = read<Address>(w + static_cast<Address>(p->offset)) != 0;
        }
    }
    return true;
}

Address Reader::gworld() const {
    const Address current = gworld_;
    if (!current || live_world(current)) return current;
    // The chosen pointer went stale: switch to a candidate that points at a world being played,
    // or failing that any live world.
    for (const bool need_played : {true, false}) {
        for (const Address slot : gworld_candidates_) {
            bool is_played = false;
            if (slot != current && live_world(slot, &is_played) && (is_played || !need_played)) {
                gworld_ = slot;
                return slot;
            }
        }
    }
    return current;
}

Address Reader::world() const {
    const Address slot = gworld();
    return slot ? read<Address>(slot) : 0;
}

// ---- Names --------------------------------------------------------------------------------

std::string Reader::read_name_entry(std::uint32_t index) const {
    if (legacy_) {
        // TNameEntryArray: chunks of 16384 FNameEntry*; the text at +0x10 (wide if Index's bit 0 is set).
        const Address chunk = read<Address>(names_ + (index / 16384) * 8);
        const Address entry = chunk ? read<Address>(chunk + (index % 16384) * 8) : 0;
        if (!entry) return {};
        if (read<std::uint32_t>(entry + 8) & 1) {
            wchar_t wide[256] = {};
            process_->read(entry + 0x10, wide, sizeof(wide) - 2);
            std::string out;
            for (const wchar_t* c = wide; *c; ++c) out += *c < 128 ? static_cast<char>(*c) : '?';
            return out;
        }
        char text[512] = {};
        process_->read(entry + 0x10, text, sizeof(text) - 1);
        return text;
    }
    const std::uint32_t block = index >> 16;
    const std::uint32_t offset = (index & 0xFFFF) * 2;  // entries are 2-byte aligned
    if (block >= 8192) return {};
    const Address block_ptr = read<Address>(names_ + 0x10 + block * 8);
    if (!block_ptr) return {};
    const auto header = read<std::uint16_t>(block_ptr + offset);
    const int length = header >> 6;
    if (length <= 0 || length > 1024) return {};
    if (header & 1) {  // wide
        std::wstring wide(static_cast<std::size_t>(length), L'\0');
        process_->read(block_ptr + offset + 2, wide.data(), wide.size() * 2);
        std::string out;
        for (wchar_t c : wide) out += c < 128 ? static_cast<char>(c) : '?';
        return out;
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    process_->read(block_ptr + offset + 2, out.data(), out.size());
    return out;
}

std::string Reader::name(std::uint32_t index, std::uint32_t number) const {
    std::string base;
    {
        std::lock_guard lock(name_mutex_);
        if (auto it = name_cache_.find(index); it != name_cache_.end()) base = it->second;
    }
    if (base.empty()) {
        base = read_name_entry(index);
        if (base.empty()) return {};
        std::lock_guard lock(name_mutex_);
        name_cache_.emplace(index, base);
    }
    // FName's Number is the "_N" suffix plus one (0 = no suffix).
    return number ? base + "_" + std::to_string(number - 1) : base;
}

// ---- Objects ------------------------------------------------------------------------------

std::int32_t Reader::object_count() const {
    if (legacy_count_offset_) return read<std::int32_t>(objects_ + legacy_count_offset_);
    if (legacy_count_) return legacy_count_;
    return read<std::int32_t>(objects_ + 0x14);
}

Address Reader::object_at(std::int32_t index) const {
    if (index < 0 || index >= object_count()) return 0;
    if (legacy_count_offset_) {
        // The old chunk table: 16384 UObject* per chunk.
        const Address chunk = read<Address>(objects_ + static_cast<Address>(index / 16384) * 8);
        return chunk ? read<Address>(chunk + static_cast<Address>(index % 16384) * 8) : 0;
    }
    if (legacy_count_) {
        // One flat array of UObject*; a slot whose object doesn't carry its index is stale.
        const Address o = read<Address>(objects_ + static_cast<Address>(index) * 8);
        return o && read<std::int32_t>(o + layout_.object_index) == index ? o : 0;
    }
    const Address chunk = read<Address>(read<Address>(objects_) + (index / kChunkElements) * 8);
    return chunk ? read<Address>(chunk + (index % kChunkElements) * layout_.item_size + layout_.item_object) : 0;
}

bool Reader::is_object(Address address) const {
    if (!address) return false;
    const auto index = process_->read<std::int32_t>(address + layout_.object_index);
    return index && object_at(*index) == address;
}

std::string Reader::object_name(Address object) const {
    if (!object) return {};
    return name(read<std::uint32_t>(object + layout_.object_name),
                read<std::uint32_t>(object + layout_.object_name + 4));
}

Address Reader::class_of(Address object) const {
    return object ? read<Address>(object + layout_.object_class) : 0;
}

Address Reader::outer_of(Address object) const {
    return object ? read<Address>(object + layout_.object_outer) : 0;
}

std::string Reader::class_name(Address object) const {
    return object_name(class_of(object));
}

std::string Reader::path_name(Address object) const {
    std::string path = object_name(object);
    Address outer = outer_of(object);
    for (int depth = 0; outer && depth < 32; ++depth) {
        path = object_name(outer) + "." + path;
        outer = outer_of(outer);
    }
    return path;
}

bool Reader::is_a(Address object, std::string_view wanted) const {
    for (Address cls = class_of(object); cls; cls = super_of(cls)) {
        if (object_name(cls) == wanted) return true;
    }
    return false;
}

std::vector<ObjectInfo> Reader::find_objects(std::string_view text, std::size_t max, bool include_defaults) const {
    std::vector<ObjectInfo> out;
    const std::string wanted = lower(text);
    const std::int32_t count = object_count();
    for (std::int32_t i = 0; i < count && out.size() < max; ++i) {
        const Address obj = object_at(i);
        if (!obj) continue;
        std::string n = object_name(obj);
        if (!include_defaults && n.rfind("Default__", 0) == 0) continue;
        if (!wanted.empty() && lower(n).find(wanted) == std::string::npos) continue;
        out.push_back({obj, i, std::move(n), class_name(obj)});
    }
    return out;
}

std::vector<ObjectInfo> Reader::instances_of(std::string_view wanted, std::size_t max) const {
    std::vector<ObjectInfo> out;
    std::unordered_map<Address, bool> classes;  // whether a class is (or comes from) `wanted`
    const std::int32_t count = object_count();
    for (std::int32_t i = 0; i < count && out.size() < max; ++i) {
        const Address obj = object_at(i);
        if (!obj) continue;
        const Address cls = class_of(obj);
        if (!cls) continue;
        auto it = classes.find(cls);
        if (it == classes.end()) {
            bool yes = false;
            int depth = 0;
            for (Address c = cls; c && depth < 64 && !yes; c = super_of(c), ++depth) yes = object_name(c) == wanted;
            it = classes.emplace(cls, yes).first;
        }
        if (!it->second) continue;
        std::string n = object_name(obj);
        if (n.rfind("Default__", 0) == 0) continue;
        out.push_back({obj, i, std::move(n), class_name(obj)});
    }
    return out;
}

Address Reader::find_class(std::string_view wanted) const {
    const std::int32_t count = object_count();
    for (std::int32_t i = 0; i < count; ++i) {
        const Address obj = object_at(i);
        if (!obj || object_name(obj) != wanted) continue;
        // Native classes are of class Class; Blueprint ones of BlueprintGeneratedClass (and the like).
        const std::string c = class_name(obj);
        if (c == "Class" || c.ends_with("GeneratedClass")) return obj;
    }
    return 0;
}

// ---- Classes and properties -----------------------------------------------------------------

Address Reader::super_of(Address strukt) const {
    return strukt ? read<Address>(strukt + layout_.struct_super) : 0;
}

std::int32_t Reader::struct_size(Address strukt) const {
    return strukt ? read<std::int32_t>(strukt + layout_.struct_size) : 0;
}

std::vector<Property> Reader::own_properties(Address strukt) const {
    std::vector<Property> out;
    Address field = strukt ? read<Address>(strukt + layout_.struct_properties) : 0;
    for (int n = 0; field && n < 4096; ++n) {
        // Before 4.25 the fields are UObjects mixed with the struct's functions (UField::Children).
        if (!legacy_props_ || class_name(field).ends_with("Property")) out.push_back(read_property(field));
        field = read<Address>(field + layout_.field_next);
    }
    return out;
}

bool Reader::looks_like_property(Address field) const {
    if (!field || field < 0x10000) return false;
    // Its class (FFieldClass, or for old engines the UProperty's UClass) is named "...Property".
    const std::string type = legacy_props_ ? class_name(field)
                                           : [&] {
                                                 const Address field_class = read<Address>(field + layout_.field_class);
                                                 return field_class ? name(read<std::uint32_t>(field_class)) : std::string();
                                             }();
    return type.size() > 8 && type.ends_with("Property");
}

Property Reader::read_property(Address field) const {
    Property p;
    {
        p.field = field;
        p.name = name(read<std::uint32_t>(field + layout_.field_name), read<std::uint32_t>(field + layout_.field_name + 4));
        if (legacy_props_) {
            p.type = class_name(field);  // a UProperty is an object: FloatProperty, ObjectProperty...
        } else {
            const Address field_class = read<Address>(field + layout_.field_class);
            p.type = field_class ? name(read<std::uint32_t>(field_class)) : std::string("?");
        }
        p.array_dim = read<std::int32_t>(field + layout_.property_array_dim);
        p.element_size = read<std::int32_t>(field + layout_.property_element_size);
        p.offset = read<std::int32_t>(field + layout_.property_offset);
        const Address extra = field + layout_.property_extra;
        if (p.is_object()) {
            p.object_class = read<Address>(extra);
        } else if (p.is_struct()) {
            p.struct_type = read<Address>(extra);
        } else if (p.type == "ArrayProperty") {
            // FArrayProperty: { FProperty* Inner } in older versions; Unreal 5 has
            // { EArrayPropertyFlags ArrayFlags; FProperty* Inner } (the flags first, padded to 8).
            p.inner = read<Address>(extra);
            if (!looks_like_property(p.inner)) {
                const Address after_flags = read<Address>(extra + 8);
                if (looks_like_property(after_flags)) p.inner = after_flags;
            }
        } else if (p.type == "SetProperty") {
            // FSetProperty: { FProperty* ElementProp; FScriptSetLayout { HashNextIdOffset; HashIndexOffset; Size } }
            p.inner = read<Address>(extra);
            p.map_stride = read<std::int32_t>(extra + 0x10);
        } else if (p.type == "MapProperty") {
            // FMapProperty: { FProperty* KeyProp; FProperty* ValueProp;
            //                 FScriptMapLayout { ValueOffset; FScriptSetLayout { HashNextIdOffset; HashIndexOffset; Size } } }
            // (verified on a UE 5.4 game: value offset 8, entry 0x18 for a byte -> double map)
            p.map_key = read<Address>(extra);
            p.map_value = read<Address>(extra + 8);
            p.map_value_offset = read<std::int32_t>(extra + 0x10);
            p.map_stride = read<std::int32_t>(extra + 0x1C);
        } else if (p.type == "ByteProperty") {
            p.enum_type = read<Address>(extra);  // FByteProperty::Enum (null for plain bytes)
        } else if (p.type == "EnumProperty") {
            p.enum_type = read<Address>(extra + 8);  // FEnumProperty: { FNumericProperty* Underlying; UEnum* Enum; }
            p.underlying = read<Address>(extra);
        } else if (p.type == "BoolProperty") {
            // FBoolProperty: { uint8 FieldSize; uint8 ByteOffset; uint8 ByteMask; uint8 FieldMask; }
            p.bool_byte_offset = read<std::uint8_t>(extra + 1);
            p.bool_mask = read<std::uint8_t>(extra + 2);
        }
    }
    return p;
}

std::vector<Property> Reader::properties(Address strukt) const {
    std::vector<Property> out;
    for (int depth = 0; strukt && depth < 64; ++depth, strukt = super_of(strukt)) {
        auto own = own_properties(strukt);
        out.insert(out.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }
    std::stable_sort(out.begin(), out.end(), [](const Property& a, const Property& b) {
        return a.offset != b.offset ? a.offset < b.offset : a.bool_mask < b.bool_mask;
    });
    return out;
}

std::optional<Property> Reader::find_property(Address strukt, std::string_view wanted) const {
    // Looking a field up walks every field of the struct and its parents (thousands of reads for a
    // big Blueprint class), so found fields are remembered.
    const std::string key = std::to_string(strukt) + ':' + std::string(wanted);
    {
        std::lock_guard lock(property_mutex_);
        if (const auto it = property_cache_.find(key); it != property_cache_.end()) {
            if (read<std::uint64_t>(it->second.property.field + layout_.field_name) == it->second.name_id) {
                return it->second.property;
            }
            property_cache_.erase(it);  // the struct is gone; look again
        }
    }
    for (int depth = 0; strukt && depth < 64; ++depth, strukt = super_of(strukt)) {
        for (auto& p : own_properties(strukt)) {
            if (p.name != wanted) continue;
            std::lock_guard lock(property_mutex_);
            if (property_cache_.size() > 50'000) property_cache_.clear();
            property_cache_[key] = {p, read<std::uint64_t>(p.field + layout_.field_name)};
            return p;
        }
    }
    return std::nullopt;
}

std::string Reader::format_value(Address container, const Property& p) const {
    const Address at = container + static_cast<Address>(p.offset);
    const std::string& t = p.type;
    if (t == "BoolProperty") {
        const auto byte = read<std::uint8_t>(at + p.bool_byte_offset);
        return (byte & (p.bool_mask ? p.bool_mask : 0xFF)) ? "true" : "false";
    }
    if (t == "Int8Property") return std::to_string(read<std::int8_t>(at));
    if (t == "ByteProperty") return std::to_string(read<std::uint8_t>(at));
    if (t == "Int16Property") return std::to_string(read<std::int16_t>(at));
    if (t == "UInt16Property") return std::to_string(read<std::uint16_t>(at));
    if (t == "IntProperty") return std::to_string(read<std::int32_t>(at));
    if (t == "UInt32Property") return std::to_string(read<std::uint32_t>(at));
    if (t == "Int64Property") return std::to_string(read<std::int64_t>(at));
    if (t == "UInt64Property") return std::to_string(read<std::uint64_t>(at));
    if (t == "FloatProperty") {
        const float v = read<float>(at);
        return mmod::format_value(ValueType::Float, {reinterpret_cast<const std::byte*>(&v), sizeof v});
    }
    if (t == "DoubleProperty") {
        const double v = read<double>(at);
        return mmod::format_value(ValueType::Double, {reinterpret_cast<const std::byte*>(&v), sizeof v});
    }
    if (t == "EnumProperty") return std::to_string(read<std::uint8_t>(at));
    if (t == "NameProperty") return name(read<std::uint32_t>(at), read<std::uint32_t>(at + 4));
    if (t == "StrProperty") return "\"" + string_value(at).value_or("") + "\"";
    if (t == "TextProperty") return "\"" + text_value(at).value_or("") + "\"";
    if (p.is_object()) {
        const Address obj = read<Address>(at);
        if (!obj) return "null";
        if (t != "ObjectProperty" && t != "ClassProperty") return hex(obj);
        return is_object(obj) ? object_name(obj) + " (" + class_name(obj) + ")" : hex(obj);
    }
    if (t == "ArrayProperty") return std::to_string(read<std::int32_t>(at + 8)) + " items";
    if (t == "SetProperty" || t == "MapProperty") return std::to_string(container_count(at)) + " items";
    if (p.is_struct()) return object_name(p.struct_type);
    return {};
}

Address Reader::player_pawn(std::vector<std::int64_t>* offsets) const {
    // GWorld -> OwningGameInstance -> LocalPlayers[0] -> PlayerController -> AcknowledgedPawn
    const Address world_ptr = world();
    if (!world_ptr) return 0;
    std::vector<std::int64_t> path;
    auto follow = [&](Address object, std::string_view field, Address* next) {
        const auto p = find_property(class_of(object), field);
        if (!p) return false;
        path.push_back(p->offset);
        *next = read<Address>(object + static_cast<Address>(p->offset));
        return *next != 0;
    };
    path.push_back(0);  // GWorld -> the world object itself
    Address game_instance = 0, players = 0, player = 0, controller = 0, pawn = 0;
    if (!follow(world_ptr, "OwningGameInstance", &game_instance)) return 0;
    if (!follow(game_instance, "LocalPlayers", &players)) return 0;  // TArray data pointer
    path.push_back(0);  // element 0
    player = read<Address>(players);
    if (!player || !follow(player, "PlayerController", &controller)) return 0;
    if (!follow(controller, "AcknowledgedPawn", &pawn)) return 0;
    path.push_back(0);  // the pawn object itself
    if (offsets) {
        // Turn "object, field" steps into the address = *address + offset form of PointerPath:
        // [0 (world), OwningGameInstance, LocalPlayers, 0, PlayerController, AcknowledgedPawn, 0]
        // minus the leading 0, because reading GWorld already gives the world.
        offsets->assign(path.begin() + 1, path.end());
    }
    return pawn;
}

// ---- Containers and text ------------------------------------------------------------------
// TSet / TMap: TSparseArray { TArray Data (ptr, Num, Max); TBitArray AllocationFlags
// (4 inline dwords at +0x10, heap pointer at +0x20, NumBits +0x28, MaxBits +0x2C);
// FirstFreeIndex +0x30; NumFreeIndices +0x34 }, then the hash.

std::int32_t Reader::container_count(Address at) const {
    const std::int32_t num = read<std::int32_t>(at + 8);
    const std::int32_t free = read<std::int32_t>(at + 0x34);
    return num >= free && num >= 0 ? num - free : 0;
}

std::vector<std::int32_t> Reader::used_slots(Address at, std::size_t max) const {
    std::vector<std::int32_t> out;
    const std::int32_t num = read<std::int32_t>(at + 8);
    if (num <= 0 || num > 1'000'000) return out;
    const std::int32_t max_bits = read<std::int32_t>(at + 0x2C);
    const Address bits = max_bits > 128 ? read<Address>(at + 0x20) : at + 0x10;
    std::vector<std::uint32_t> words(static_cast<std::size_t>((num + 31) / 32));
    if (process_->read(bits, words.data(), words.size() * 4) != words.size() * 4) return out;
    for (std::int32_t i = 0; i < num && out.size() < max; ++i) {
        if (words[static_cast<std::size_t>(i / 32)] & (1u << (i % 32))) out.push_back(i);
    }
    return out;
}

std::vector<MapEntry> Reader::map_entries(Address at, const Property& map, std::size_t max) const {
    std::vector<MapEntry> out;
    const bool is_map = map.is_map();
    if (map.map_stride <= 0 || (is_map ? !map.map_key : !map.inner)) return out;
    Property key = read_property(is_map ? map.map_key : map.inner);
    key.offset = 0;
    const Address data = read<Address>(at);
    for (const std::int32_t slot : used_slots(at, max)) {
        MapEntry e;
        e.slot = slot;
        const Address entry = data + static_cast<Address>(slot) * static_cast<Address>(map.map_stride);
        e.value = entry + static_cast<Address>(is_map ? map.map_value_offset : 0);
        if (key.enum_type) e.key = enum_name(key.enum_type, read<std::uint8_t>(entry));
        if (e.key.empty()) e.key = format_value(entry, key);
        if (e.key.size() >= 2 && e.key.front() == '"' && e.key.back() == '"') e.key = e.key.substr(1, e.key.size() - 2);
        out.push_back(std::move(e));
    }
    return out;
}

std::optional<std::string> Reader::string_value(Address at) const {
    // FString = TArray<TCHAR>: { TCHAR* Data; int32 Num; int32 Max; }, Num includes the null.
    const Address data = read<Address>(at);
    const std::int32_t num = read<std::int32_t>(at + 8);
    const std::int32_t max = read<std::int32_t>(at + 12);
    if (num == 0 && max == 0) return std::string();
    if (!data || num < 1 || num > 4096 || max < num) return std::nullopt;
    std::wstring wide(static_cast<std::size_t>(num), L'\0');
    if (process_->read(data, wide.data(), wide.size() * 2) != wide.size() * 2 || wide.back() != L'\0') return std::nullopt;
    wide.pop_back();
    if (wide.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::optional<std::string> Reader::text_value(Address at) const {
    // FText (UE 5.4): { TRefCountPtr<ITextData>; uint32 Flags }. The text data object's layout
    // depends on its history type; its display/source string is an FString in the first few
    // fields (e.g. +0x28 in a UE 5.4 game). Take the first thing there that is a valid FString.
    const Address data = read<Address>(at);
    if (!data) return std::nullopt;
    for (Address offset = 0x10; offset <= 0x48; offset += 8) {
        const Address p = read<Address>(data + offset);
        const std::int32_t num = read<std::int32_t>(data + offset + 8);
        if (!p || num < 2 || num > 4096) continue;
        if (auto s = string_value(data + offset); s && !s->empty()) return s;
    }
    return std::string();
}

std::vector<std::pair<std::string, std::int64_t>> Reader::enum_entries(Address uenum) const {
    std::vector<std::pair<std::string, std::int64_t>> out;
    if (!uenum || !is_object(uenum)) return out;
    const Address names = read<Address>(uenum + 0x40);  // TArray<TPair<FName, int64>> Names (see enum_name)
    const std::int32_t count = read<std::int32_t>(uenum + 0x48);
    if (!names || count <= 0 || count > 65535) return out;
    out.reserve(static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count; ++i) {
        const Address pair = names + static_cast<Address>(i) * 16;
        out.emplace_back(name(read<std::uint32_t>(pair), read<std::uint32_t>(pair + 4)), read<std::int64_t>(pair + 8));
    }
    return out;
}

std::string Reader::enum_name(Address uenum, std::int64_t value) const {
    // UEnum (UE 5.4): UField (0x30), FString CppType (0x30), TArray<TPair<FName, int64>> Names (0x40).
    if (!uenum || !is_object(uenum)) return {};
    const Address names = read<Address>(uenum + 0x40);
    const std::int32_t count = read<std::int32_t>(uenum + 0x48);
    if (!names || count <= 0 || count > 4096) return {};
    for (std::int32_t i = 0; i < count; ++i) {
        const Address pair = names + static_cast<Address>(i) * 16;
        if (read<std::int64_t>(pair + 8) != value) continue;
        std::string short_name = name(read<std::uint32_t>(pair), read<std::uint32_t>(pair + 4));
        if (const auto colons = short_name.rfind("::"); colons != std::string::npos) short_name = short_name.substr(colons + 2);
        // Blueprint enums keep the readable names in DisplayNameMap (TMap<FName, FText>), keyed by
        // the short name ("NewEnumerator3", while Names holds "E_State::NewEnumerator3").
        if (const auto display = find_property(class_of(uenum), "DisplayNameMap"); display && display->is_map()) {
            const Address map = uenum + static_cast<Address>(display->offset);
            const Address data = read<Address>(map);
            for (const std::int32_t slot : used_slots(map, 4096)) {
                const Address entry = data + static_cast<Address>(slot) * static_cast<Address>(display->map_stride);
                if (name(read<std::uint32_t>(entry), read<std::uint32_t>(entry + 4)) != short_name) continue;
                if (auto text = text_value(entry + static_cast<Address>(display->map_value_offset)); text && !text->empty()) {
                    return *text;
                }
            }
        }
        return short_name;
    }
    return {};
}

std::string Reader::script_frames_text(Address sp) const {
    std::string out;
    for (const auto& f : script_frames(sp, 2)) out += (out.empty() ? "" : " <- ") + f;
    return out;
}

std::vector<std::string> Reader::script_frames(Address sp, std::size_t max_frames, std::size_t stack_bytes) const {
    std::vector<std::string> out;
    // Read the stack page by page (it ends somewhere above sp).
    std::vector<Address> words(stack_bytes / 8);
    std::size_t offset = 0;
    while (offset < stack_bytes) {
        const Address at = sp + offset;
        const std::size_t chunk = std::min<std::size_t>(0x1000 - static_cast<std::size_t>(at & 0xFFF), stack_bytes - offset);
        if (process_->read(at, reinterpret_cast<std::uint8_t*>(words.data()) + offset, chunk) != chunk) break;
        offset += chunk;
    }
    const std::size_t got = offset / 8;
    auto plausible = [](Address p) { return p > 0x10000 && p < 0x7FFFFFFFFFFFull && p % 8 == 0; };
    std::unordered_map<Address, bool> isFunction, isObject;
    auto function = [&](Address p) {
        auto [it, added] = isFunction.try_emplace(p, false);
        if (added && is_object(p)) {
            const std::string c = class_name(p);
            it->second = c == "Function" || c == "DelegateFunction" || c == "SparseDelegateFunction";
        }
        return it->second;
    };
    auto object = [&](Address p) {
        auto [it, added] = isObject.try_emplace(p, false);
        if (added) it->second = is_object(p);
        return it->second;
    };
    std::vector<std::pair<Address, Address>> seen;
    for (std::size_t k = 0; k + 3 < got && out.size() < max_frames; ++k) {
        const Address node = words[k + 2];
        const Address obj = words[k + 3];
        if (!plausible(node) || !plausible(obj) || node == obj) continue;
        if (!function(node) || !object(obj)) continue;
        // The function must belong to the object's class (or a parent class).
        const Address owner = outer_of(node);
        bool belongs = false;
        for (Address c = class_of(obj); c && !belongs; c = super_of(c)) belongs = c == owner;
        if (!belongs) continue;
        if (std::find(seen.begin(), seen.end(), std::pair{node, obj}) != seen.end()) continue;
        seen.emplace_back(node, obj);
        out.push_back(object_name(owner) + "." + object_name(node));
    }
    return out;
}

}  // namespace mmod::unreal
