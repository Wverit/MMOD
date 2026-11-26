// Cross-references and strings in the practice program: who calls the hunger code, which code
// uses its window title, and calls to Sleep through the import table. Both in the running
// program and in its file on disk.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/pe.hpp>
#include <mmod/core/xref.hpp>

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <chrono>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;
using mmod::Address;

TEST_CASE("references and strings in a running program") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const Address code = target.address("hunger", true);
    const auto* exe = modules.find(code);
    REQUIRE(exe);
    const auto image = mmod::PeImage::from_process(process, exe->base);
    REQUIRE(image);
    const auto read = mmod::process_reader(process);
    const auto code_ranges = mmod::code_ranges(*image, exe->base);

    // Who calls the function that drains hunger: the hunger thread.
    const auto start = mmod::function_start(process, modules, code);
    REQUIRE(start);
    const auto callers = mmod::find_references(read, code_ranges, *start);
    REQUIRE_FALSE(callers.empty());
    CHECK(std::any_of(callers.begin(), callers.end(), [](const mmod::CodeReference& r) { return r.kind == mmod::ReferenceKind::Call; }));
    CHECK_THAT(callers[0].text, ContainsSubstring("call"));

    // The window title (UTF-16) and the code that uses it.
    const auto strings = mmod::find_strings(read, mmod::data_ranges(*image, exe->base), 5, "mmod test target");
    const auto title = std::find_if(strings.begin(), strings.end(), [](const mmod::FoundString& s) { return s.wide; });
    REQUIRE(title != strings.end());
    CHECK(title->text == "MMOD test target");
    const auto users = mmod::find_references(read, code_ranges, title->address);
    REQUIRE_FALSE(users.empty());
    CHECK(users[0].kind == mmod::ReferenceKind::Address);  // lea rcx, [the title]

    // Sleep, called through its import slot.
    const auto sleep = std::find_if(image->imports().begin(), image->imports().end(),
                                    [](const mmod::PeImport& i) { return i.name == "Sleep"; });
    REQUIRE(sleep != image->imports().end());
    const Address slot = exe->base + sleep->slot_rva;
    const auto sleepAddress = process.read<Address>(slot);
    REQUIRE(sleepAddress);
    const auto sleeps = mmod::find_references(read, code_ranges, *sleepAddress, 500, {slot});
    REQUIRE_FALSE(sleeps.empty());
    CHECK(std::all_of(sleeps.begin(), sleeps.end(), [](const mmod::CodeReference& r) {
        return r.kind == mmod::ReferenceKind::Call || r.kind == mmod::ReferenceKind::Jump;
    }));
    CHECK(mmod::to_string(mmod::ReferenceKind::Address) == "address");
}

TEST_CASE("references and strings in a file on disk") {
    const auto image = mmod::PeImage::from_file(MMOD_TEST_TARGET_PATH_W);
    REQUIRE(image);
    const auto read = mmod::image_reader(*image);
    const Address base = image->image_base();
    const auto strings = mmod::find_strings(read, mmod::data_ranges(*image, base), 5, "MMOD TEST TARGET");
    const auto title = std::find_if(strings.begin(), strings.end(), [](const mmod::FoundString& s) { return s.wide; });
    REQUIRE(title != strings.end());
    const auto users = mmod::find_references(read, mmod::code_ranges(*image, base), title->address);
    REQUIRE_FALSE(users.empty());
    CHECK(users[0].from >= base);
    CHECK(mmod::find_strings(read, mmod::data_ranges(*image, base), 5, "no such text anywhere 123").empty());
    // Nothing refers to an address no code uses.
    CHECK(mmod::find_references(read, mmod::code_ranges(*image, base), base + 3).empty());
}

TEST_CASE("strings with line breaks, across chunks, and in UTF-16") {
    // 3 MB of zeros with text placed in it, read through a ByteReader like a module.
    std::vector<std::uint8_t> memory(3 << 20, 0);
    const Address base = 0x10000000;
    auto put = [&](std::size_t at, const std::string& text) { std::memcpy(memory.data() + at, text.data(), text.size()); };
    put(0x100, "Game Over\nTry again");
    const std::string longText = "This message crosses the edge of the first megabyte, where MMOD reads the next chunk";
    put((1 << 20) - 20, longText);
    const std::wstring wide = L"Sauvegarde termin\u00e9e";
    std::memcpy(memory.data() + 0x200000, wide.data(), wide.size() * 2);
    const mmod::ByteReader read = [&](Address at, void* out, std::size_t size) -> std::size_t {
        if (at < base || at - base >= memory.size()) return 0;
        const std::size_t n = std::min<std::size_t>(size, memory.size() - (at - base));
        std::memcpy(out, memory.data() + (at - base), n);
        return n;
    };
    const mmod::Ranges ranges{{base, memory.size()}};
    const auto all = mmod::find_strings(read, ranges);
    REQUIRE(all.size() == 3);
    CHECK(all[0].address == base + 0x100);
    CHECK(all[0].text == "Game Over\nTry again");
    CHECK(all[1].address == base + (1 << 20) - 20);  // whole, once
    CHECK(all[1].text == longText);
    CHECK(all[2].wide);
    CHECK(all[2].text == "Sauvegarde termin\xC3\xA9" "e");  // UTF-8
    CHECK(mmod::find_strings(read, ranges, 5, "try again").size() == 1);
    CHECK(mmod::find_strings(read, ranges, 5, "edge of the first").size() == 1);
}

// How long searching a big program takes. Not run by default: set MMOD_BENCH_FILE to an EXE/DLL
// and run mmod_core_tests "[.benchmark]".
TEST_CASE("searching a big file is quick enough", "[.benchmark]") {
    char path[1024] = {};
    if (!GetEnvironmentVariableA("MMOD_BENCH_FILE", path, sizeof(path))) SKIP("MMOD_BENCH_FILE isn't set");
    const auto began = std::chrono::steady_clock::now();
    const auto image = mmod::PeImage::from_file(path);
    REQUIRE(image);
    const auto loaded = std::chrono::steady_clock::now();
    const auto read = mmod::image_reader(*image);
    const auto strings = mmod::find_strings(read, mmod::data_ranges(*image, image->image_base()), 5, "", 100000);
    const auto stringsDone = std::chrono::steady_clock::now();
    const auto refs = mmod::find_references(read, mmod::code_ranges(*image, image->image_base()),
                                            image->image_base() + image->entry_rva(), 1000);
    const auto refsDone = std::chrono::steady_clock::now();
    auto ms = [](auto a, auto b) { return std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
    WARN("load " << ms(began, loaded) << " ms, " << image->functions().size() << " functions; strings "
                 << ms(loaded, stringsDone) << " ms (" << strings.size() << "); references "
                 << ms(stringsDone, refsDone) << " ms (" << refs.size() << ")");
    CHECK(ms(stringsDone, refsDone) < 30000);
}
