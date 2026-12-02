// Debug symbols: names from the practice program's .pdb (built next to it), and nothing for a
// module without one.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/pe.hpp>
#include <mmod/core/symbols.hpp>

#include <filesystem>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;

TEST_CASE("names come from a game's .pdb") {
    const std::filesystem::path exe = MMOD_TEST_TARGET_PATH_W;
    if (!std::filesystem::exists(std::filesystem::path(exe).replace_extension(".pdb"))) {
        SKIP("the practice program was built without a .pdb");
    }
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const mmod::Address code = target.address("hunger", true);  // drain_hunger()
    const auto* module = modules.find(code);
    REQUIRE(module);
    CHECK(mmod::has_pdb(*module));

    const auto start = mmod::pdb_symbol(*module, code);
    REQUIRE(start);
    CHECK_THAT(start->name, ContainsSubstring("drain_hunger"));
    CHECK(start->displacement == 0);
    const auto inside = mmod::pdb_symbol(*module, code + 2);
    REQUIRE(inside);
    CHECK(inside->displacement == 2);

    // The disassembler's and decompiler's names use it.
    CHECK_THAT(mmod::module_symbol(process, modules, code), ContainsSubstring("MMOD-TestTarget.exe!"));
    CHECK_THAT(mmod::module_symbol(process, modules, code), ContainsSubstring("drain_hunger"));

    // And back from a name.
    const auto found = mmod::pdb_address(*module, start->name);
    REQUIRE(found);
    CHECK(*found == code);

    // A Windows DLL: no .pdb next to it (and none is downloaded).
    for (const auto& m : modules.modules()) {
        std::wstring name = m.name;
        for (auto& c : name) c = static_cast<wchar_t>(towlower(c));
        if (name == L"kernel32.dll") {
            CHECK_FALSE(mmod::has_pdb(m));
            CHECK_FALSE(mmod::pdb_symbol(m, m.base + 0x1000));
        }
    }
}
