// Development probe for MMOD's Unreal reader (read-only).
// Usage: MMOD-UEProbe <process name or PID> [object name to search for]

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>

#include <mmod/core/pointer.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/unreal.hpp>

using mmod::Address;

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::printf("usage: MMOD-UEProbe <process name or PID> [search]\n");
        return 2;
    }
    std::uint32_t pid = 0;
    for (const auto& p : mmod::list_processes()) {
        if (_wcsicmp(p.name.c_str(), argv[1]) == 0 || std::to_wstring(p.pid) == argv[1]) pid = p.pid;
    }
    if (!pid) {
        std::printf("process not found\n");
        return 1;
    }
    mmod::Process process;
    try {
        process = mmod::Process::open(pid);
    } catch (const std::exception& e) {
        std::printf("can't open: %s\n", e.what());
        return 1;
    }
    const mmod::ModuleMap modules(process.modules());

    const auto start = std::chrono::steady_clock::now();
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!reader) {
        std::printf("attach failed: %s\n", error.c_str());
        return 1;
    }
    const Address base = reader->main_module().base;
    std::printf("attached in %.2f s: names +0x%llX, objects +0x%llX (%d), GWorld +0x%llX, property extra 0x%zX\n",
                secs, static_cast<unsigned long long>(reader->name_pool() - base),
                static_cast<unsigned long long>(reader->object_array() - base), reader->object_count(),
                static_cast<unsigned long long>(reader->gworld() ? reader->gworld() - base : 0),
                reader->layout().property_extra);
    for (const Address slot : reader->gworld_candidates()) {
        const Address w = process.read<mmod::Address>(slot).value_or(0);
        std::printf("  GWorld candidate +0x%llX -> %s (%s)\n", static_cast<unsigned long long>(slot - base),
                    reader->object_name(w).c_str(), reader->class_name(w).c_str());
    }
    const Address world = reader->world();
    std::printf("world: %s (%s)\n", reader->object_name(world).c_str(), reader->class_name(world).c_str());

    std::vector<std::int64_t> offsets;
    const Address pawn = reader->player_pawn(&offsets);
    if (!pawn) {
        std::printf("no player pawn found\n");
    } else {
        std::printf("player pawn: %s (class %s)\n", reader->object_name(pawn).c_str(), reader->class_name(pawn).c_str());
        std::printf("  path: %ls+0x%llX", reader->main_module().name.c_str(),
                    static_cast<unsigned long long>(reader->gworld() - base));
        for (auto o : offsets) std::printf(" -> 0x%llX", static_cast<unsigned long long>(o));
        mmod::PointerPath path{reader->main_module().name, reader->gworld() - base, offsets};
        const auto resolved = mmod::resolve(process, modules, path);
        std::printf("\n  path resolves to the pawn: %s\n", resolved == pawn ? "yes" : "NO");

        std::printf("  class chain:");
        for (Address c = reader->class_of(pawn); c; c = reader->super_of(c)) std::printf(" %s", reader->object_name(c).c_str());
        std::printf("\n");
        int shown = 0;
        for (const auto& p : reader->properties(reader->class_of(pawn))) {
            if (p.offset < 0x670) continue;  // skip what ACharacter already has
            std::printf("    0x%04X %-36s %-22s %s\n", p.offset, p.name.c_str(), p.type.c_str(),
                        reader->format_value(pawn, p).substr(0, 60).c_str());
            if (++shown >= 80) break;
        }
    }
    if (argc >= 3 && pawn && std::wstring(argv[2]).rfind(L"map:", 0) == 0) {
        // Raw dump of a map field on a pawn component, e.g. map:PlayerInventory.MovementSpeeds
        std::string spec;
        for (wchar_t* c = argv[2] + 4; *c; ++c) spec += static_cast<char>(*c);
        const auto dot = spec.find('.');
        const auto component = reader->find_property(reader->class_of(pawn), spec.substr(0, dot));
        if (!component) return 1;
        const Address obj = process.read<Address>(pawn + component->offset).value_or(0);
        const auto p = reader->find_property(reader->class_of(obj), spec.substr(dot + 1));
        if (!p) return 1;
        auto dump = [&](const char* label, Address at, int bytes) {
            std::printf("%s at %llX:\n", label, static_cast<unsigned long long>(at));
            for (int row = 0; row < bytes; row += 16) {
                std::printf("  +%03X ", row);
                for (int i = 0; i < 16; ++i) std::printf(" %02X", process.read<std::uint8_t>(at + row + i).value_or(0));
                std::printf("\n");
            }
        };
        std::printf("%s: %s, offset 0x%X, size %d\n", p->name.c_str(), p->type.c_str(), p->offset, p->element_size);
        dump("FProperty", p->field, 0xB0);
        const Address key = process.read<Address>(p->field + reader->layout().property_extra).value_or(0);
        const Address value = process.read<Address>(p->field + reader->layout().property_extra + 8).value_or(0);
        if (key) std::printf("key prop: %s %s size %d\n", reader->read_property(key).name.c_str(), reader->read_property(key).type.c_str(), reader->read_property(key).element_size);
        if (value) std::printf("value prop: %s %s size %d\n", reader->read_property(value).name.c_str(), reader->read_property(value).type.c_str(), reader->read_property(value).element_size);
        dump("TMap", obj + p->offset, 0x50);
        const Address data = process.read<Address>(obj + p->offset).value_or(0);
        dump("elements", data, 0x100);
        return 0;
    }
    if (argc >= 3 && pawn && std::wstring(argv[2]).rfind(L"field:", 0) == 0) {
        // Dump the object a pawn field points to, e.g. field:BP_CharacterComponent
        std::string field;
        for (wchar_t* c = argv[2] + 6; *c; ++c) field += static_cast<char>(*c);
        const auto p = reader->find_property(reader->class_of(pawn), field);
        if (!p) return 1;
        const Address obj = process.read<Address>(pawn + p->offset).value_or(0);
        std::printf("%s -> %s (%s) at pawn+0x%X\n", field.c_str(), reader->object_name(obj).c_str(),
                    reader->class_name(obj).c_str(), p->offset);
        for (const auto& q : reader->properties(reader->class_of(obj))) {
            if (q.offset < 0xA0) continue;  // skip ActorComponent basics
            std::printf("    0x%04X %-40s %-20s %s\n", q.offset, q.name.c_str(), q.type.c_str(),
                        reader->format_value(obj, q).substr(0, 50).c_str());
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"name:", 0) == 0) {
        // The FName with this index, e.g. name:0xDDD
        const auto index = static_cast<std::uint32_t>(std::wcstoul(argv[2] + 5, nullptr, 0));
        std::printf("name 0x%X = %s\n", index, reader->name(index).c_str());
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"obj:", 0) == 0) {
        // Every field of one object (Default__ objects too), e.g. obj:Default__InputSettings
        // [filter]: obj:Default__InputSettings/Console
        std::string spec;
        for (wchar_t* c = argv[2] + 4; *c; ++c) spec += static_cast<char>(*c);
        const auto slash = spec.find('/');
        const std::string name = spec.substr(0, slash);
        const std::string filter = slash == std::string::npos ? std::string() : spec.substr(slash + 1);
        for (const auto& o : reader->find_objects(name, 5, true)) {
            if (o.name != name) continue;
            std::printf("%s (%s) at %llX\n", reader->path_name(o.address).c_str(), o.class_name.c_str(),
                        static_cast<unsigned long long>(o.address));
            for (const auto& q : reader->properties(reader->class_of(o.address))) {
                if (!filter.empty() && q.name.find(filter) == std::string::npos) continue;
                std::printf("    0x%04X %-40s %-20s %s\n", q.offset, q.name.c_str(), q.type.c_str(),
                            reader->format_value(o.address, q).substr(0, 80).c_str());
            }
        }
        return 0;
    }
    if (argc >= 3) {
        std::string wanted;
        for (wchar_t* c = argv[2]; *c; ++c) wanted += static_cast<char>(*c);
        // "class:Name" lists instances of a class; anything else searches object names.
        if (wanted.rfind("class:", 0) == 0) {
            const std::string cls = wanted.substr(6);
            for (std::int32_t i = 0; i < reader->object_count(); ++i) {
                const Address obj = reader->object_at(i);
                if (obj && reader->class_name(obj) == cls) {
                    std::printf("  [%d] %s\n", i, reader->path_name(obj).c_str());
                }
            }
        } else {
            for (const auto& o : reader->find_objects(wanted, 30)) {
                std::printf("  [%d] %s (%s)\n", o.index, reader->path_name(o.address).c_str(), o.class_name.c_str());
            }
        }
    }
    return 0;
}
