// Whole-program analysis of the practice program: every function, who calls what, which
// functions use a string and call Sleep. 64-bit and 32-bit files from disk, and the running
// program's EXE.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/pe.hpp>
#include <mmod/core/program.hpp>
#include <mmod/core/xref.hpp>

#include <algorithm>
#include <filesystem>

#include "test_target_process.hpp"

using mmod::Address;

namespace {

// What every analysis of the practice program should find.
void checkPracticeProgram(const mmod::PeImage& image, Address base, const mmod::ByteReader& read, const mmod::ProgramMap& map) {
    REQUIRE(map.functions().size() > 20);
    // The entry point.
    const auto* entry = map.at(base + image.entry_rva());
    REQUIRE(entry);
    CHECK(entry->found == mmod::FoundBy::Entry);
    CHECK(entry->instructions > 0);
    CHECK(entry->end > entry->start);
    // Every main function in the function table.
    for (const auto& f : image.functions()) {
        const auto main = image.function_at(f.start);
        if (main && main->start == f.start) CHECK(map.at(base + f.start));
    }
    // Calls are both ways round: each callee lists its callers.
    std::size_t calls = 0;
    for (const auto& f : map.functions()) {
        for (const Address c : f.calls) {
            const auto callers = map.callers(c);
            CHECK(std::find(callers.begin(), callers.end(), f.start) != callers.end());
            ++calls;
        }
    }
    CHECK(calls > 20);

    // The window title (UTF-16) and the function that uses it.
    const auto strings = mmod::find_strings(read, mmod::data_ranges(image, base), 5, "MMOD test target");
    const auto title = std::find_if(strings.begin(), strings.end(), [](const mmod::FoundString& s) { return s.wide; });
    REQUIRE(title != strings.end());
    const auto users = map.users(title->address);
    REQUIRE_FALSE(users.empty());
    const auto* user = map.at(users[0]);
    REQUIRE(user);
    CHECK(std::binary_search(user->data.begin(), user->data.end(), title->address));
    const auto text = mmod::string_at(read, title->address);
    REQUIRE(text);
    CHECK(text->text == "MMOD test target");
    CHECK(text->wide);
    CHECK_FALSE(mmod::string_at(read, base));  // the "MZ" header isn't text

    // Sleep, called through its import slot.
    const auto sleep = std::find_if(image.imports().begin(), image.imports().end(),
                                    [](const mmod::PeImport& i) { return i.name == "Sleep"; });
    REQUIRE(sleep != image.imports().end());
    CHECK_FALSE(map.callers(base + sleep->slot_rva).empty());

    // containing(): an address inside a function finds it.
    CHECK(map.containing(entry->start + 1) == entry);
    CHECK_FALSE(map.containing(base));
}

}  // namespace

TEST_CASE("whole-program analysis of a 64-bit file on disk") {
    const auto image = mmod::PeImage::from_file(MMOD_TEST_TARGET_PATH_W);
    REQUIRE(image);
    const auto read = mmod::image_reader(*image);
    std::size_t progressCalls = 0;
    const auto map = mmod::analyse_image(*image, image->image_base(), read, nullptr,
                                         [&](std::size_t, std::size_t) { ++progressCalls; });
    checkPracticeProgram(*image, image->image_base(), read, map);
    CHECK(progressCalls > 0);
    // Small functions without a function-table entry are found through the calls to them.
    CHECK(map.functions().size() > image->functions().size() / 2);
    CHECK(std::any_of(map.functions().begin(), map.functions().end(),
                      [](const mmod::ProgramFunction& f) { return f.found == mmod::FoundBy::Call; }));

    // Cancelled before it starts: nothing (or very little) is gone through.
    std::atomic<bool> cancel{true};
    const auto none = mmod::analyse_image(*image, image->image_base(), read, &cancel);
    CHECK(none.functions().size() < map.functions().size());
}

TEST_CASE("whole-program analysis of a 32-bit file, which has no function table") {
    const std::filesystem::path path = MMOD_TEST_TARGET32_PATH_W;
    if (!std::filesystem::exists(path)) SKIP("the 32-bit practice program isn't built");
    const auto image = mmod::PeImage::from_file(path);
    REQUIRE(image);
    REQUIRE_FALSE(image->is_64bit());
    CHECK(image->functions().empty());
    const auto read = mmod::image_reader(*image);
    const auto map = mmod::analyse_image(*image, image->image_base(), read);
    checkPracticeProgram(*image, image->image_base(), read, map);
}

TEST_CASE("whole-program analysis of a running program's EXE") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const Address hunger = target.address("hunger", true);
    const auto* exe = modules.find(hunger);
    REQUIRE(exe);
    const auto image = mmod::PeImage::from_process(process, exe->base);
    REQUIRE(image);
    const auto read = mmod::process_reader(process);
    const auto map = mmod::analyse_image(*image, exe->base, read);
    checkPracticeProgram(*image, exe->base, read, map);
    // The code that drains hunger is in a function that something calls (the hunger thread).
    const auto* f = map.containing(hunger);
    REQUIRE(f);
    CHECK_FALSE(map.callers(f->start).empty());
}


