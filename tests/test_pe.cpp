// Windows programs (PE): sections, imports, exports and the function table, from files on disk
// and from modules loaded in a running program.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/pe.hpp>

#include <algorithm>
#include <filesystem>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;

TEST_CASE("a program on disk: sections, imports and its function table") {
    std::string error;
    const auto image = mmod::PeImage::from_file(MMOD_TEST_TARGET_PATH_W, &error);
    INFO(error);
    REQUIRE(image);
    CHECK(image->is_64bit());
    CHECK_FALSE(image->is_dll());
    CHECK(image->image_base() != 0);
    CHECK(image->entry_rva() != 0);
    const auto* text = image->section_at(image->entry_rva());
    REQUIRE(text);
    CHECK(text->name == ".text");
    CHECK(text->executable());
    const auto& imports = image->imports();
    CHECK(std::any_of(imports.begin(), imports.end(), [](const mmod::PeImport& i) {
        return i.name == "Sleep" && i.dll.find("KERNEL32") != std::string::npos;
    }));
    const auto sleep = std::find_if(imports.begin(), imports.end(), [](const mmod::PeImport& i) { return i.name == "Sleep"; });
    REQUIRE(sleep != imports.end());
    CHECK(image->name_at(sleep->slot_rva).ends_with("!Sleep"));
    // The function table: any address inside a function leads to it.
    REQUIRE(image->functions().size() > 10);
    // (Not a piece the compiler split off a function: those lead to the function's main part.)
    auto some = image->functions()[image->functions().size() / 2];
    for (const auto& f : image->functions()) {
        const auto whole = image->function_at(f.start);
        if (f.start >= some.start && whole->start == f.start && whole->end == f.end) {
            some = f;
            break;
        }
    }
    const auto inside = image->function_at(some.start + (some.end - some.start) / 2);
    REQUIRE(inside);
    CHECK(inside->start == some.start);
    CHECK(inside->end == some.end);
    // Every piece of the table lies inside the function it belongs to (a function the compiler
    // split into a prologue and a body is one function, ending where its body does).
    for (const auto& f : image->functions()) {
        const auto whole = image->function_at(f.start);
        REQUIRE(whole);
        CHECK(whole->start <= f.start);
        CHECK(whole->end >= f.end);
    }
    std::uint8_t mz[2] = {};
    CHECK(image->read(0, mz, 2) == 2);
    CHECK((mz[0] == 'M' && mz[1] == 'Z'));
    CHECK_FALSE(image->function_at(0));

    // A DLL's exports.
    const auto dll = mmod::PeImage::from_file(std::filesystem::path(MMOD_TEST_TARGET_PATH_W).parent_path() / "fake_il2cpp" / "GameAssembly.dll", &error);
    REQUIRE(dll);
    CHECK(dll->is_dll());
    const auto& exports = dll->exports();
    const auto found = std::find_if(exports.begin(), exports.end(), [](const mmod::PeExport& e) { return e.name == "il2cpp_domain_get"; });
    REQUIRE(found != exports.end());
    CHECK(dll->name_at(found->rva) == "il2cpp_domain_get");

    CHECK_FALSE(mmod::PeImage::from_file(L"C:/nowhere/x.exe", &error));
    CHECK_THAT(error, ContainsSubstring("Can't open"));
    CHECK_FALSE(mmod::PeImage::from_file(std::filesystem::path(MMOD_TEST_TARGET_PATH_W).parent_path() / "ghidra" / "x86" / "x86.ldefs", &error));
    CHECK_THAT(error, ContainsSubstring("isn't a Windows program"));
}

TEST_CASE("functions in a running game: where the code around an instruction starts and ends") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const mmod::Address code = target.address("hunger", true);  // the instruction that drains hunger
    REQUIRE(code != 0);
    const auto* exe = modules.find(code);
    REQUIRE(exe);
    std::string error;
    const auto loaded = mmod::PeImage::from_process(process, exe->base, &error);
    REQUIRE(loaded);
    // A function from the table, found from inside it.
    auto some = loaded->functions()[loaded->functions().size() / 2];
    for (const auto& f : loaded->functions()) {
        if (f.start >= some.start && loaded->function_at(f.start)->start == f.start) {
            some = f;
            break;
        }
    }
    const auto bounds = mmod::function_bounds(process, modules, exe->base + some.start + 1);
    REQUIRE(bounds);
    CHECK(bounds->first == exe->base + some.start);
    CHECK(bounds->second == exe->base + some.end);
    CHECK(mmod::function_start(process, modules, exe->base + some.start + 1) == exe->base + some.start);
    // drain_hunger is a small leaf function (no table entry): its start is found by the padding
    // before it, a few bytes back from the instruction.
    const auto start = mmod::function_start(process, modules, code);
    REQUIRE(start);
    CHECK(*start <= code);
    CHECK(code - *start < 0x40);
    CHECK(*start % 16 == 0);
    const auto file = mmod::PeImage::from_file(MMOD_TEST_TARGET_PATH_W, &error);
    REQUIRE(file);
    CHECK(loaded->functions().size() == file->functions().size());
    CHECK(loaded->imports().size() == file->imports().size());
    CHECK_FALSE(mmod::function_bounds(process, modules, 0x1000));
}
