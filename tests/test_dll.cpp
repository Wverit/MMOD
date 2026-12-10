// Inject a DLL: what check_dll() finds out about a file, and inject_dll() loading MMOD-TestDll.dll
// (a DLL that does nothing) into the practice program, never anything else.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/dll.hpp>
#include <mmod/core/helper.hpp>

#include <windows.h>

#include <filesystem>
#include <fstream>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {

bool loadedIn(const mmod::Process& process, const std::filesystem::path& dll) {
    for (const auto& m : process.modules()) {
        std::error_code ec;
        if (std::filesystem::equivalent(m.path, dll, ec)) return true;
    }
    return false;
}

std::filesystem::path scratch(const char* name) {
    const auto folder = std::filesystem::temp_directory_path() / ("mmod-dll-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(folder);
    return folder / name;
}

}  // namespace

TEST_CASE("check_dll describes a DLL file without loading it") {
    const std::filesystem::path dll = MMOD_TEST_DLL_PATH_W;
    const auto check = mmod::check_dll(dll);
    INFO(check.problem);
    REQUIRE(check.problem.empty());
    CHECK(check.is_dll);
    CHECK(check.is_64bit);
    CHECK(check.size == std::filesystem::file_size(dll));
    CHECK(check.sha256.size() == 64);
    CHECK(check.sha256 == mmod::sha256_file(dll));
    CHECK(check.signature == mmod::DllSignature::Unsigned);
    CHECK_FALSE(check.downloaded);

    // Known answer: SHA-256 of "abc".
    const auto abc = scratch("abc.txt");
    std::ofstream(abc, std::ios::binary) << "abc";
    CHECK(mmod::sha256_file(abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // Windows' "downloaded from the internet" mark, as a browser leaves it. On a text file: a real
    // DLL marked as downloaded from a made-up address gets judged by antivirus cloud lookups.
    const auto downloaded = scratch("Downloaded.txt");
    std::ofstream(downloaded, std::ios::binary) << "not a program";
    {
        std::filesystem::path stream = downloaded;
        stream += L":Zone.Identifier";
        std::ofstream(stream) << "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=https://example.com/mods\r\n"
                                 "HostUrl=https://example.com/mods/Downloaded.dll\r\n";
    }
    mmod::DllCheck marked;
    mmod::read_download_mark(downloaded, marked);
    CHECK(marked.downloaded);
    CHECK(marked.downloaded_from == "https://example.com/mods");
    mmod::DllCheck plain;
    mmod::read_download_mark(abc, plain);
    CHECK_FALSE(plain.downloaded);
    CHECK_FALSE(check.downloaded);  // MMOD's own test DLL, built here

    // Not DLLs.
    CHECK_THAT(mmod::check_dll(MMOD_TEST_TARGET_PATH_W).problem, ContainsSubstring("not a DLL"));
    CHECK_FALSE(mmod::check_dll(abc).problem.empty());
    CHECK_FALSE(mmod::check_dll(scratch("missing.dll")).problem.empty());

    // A signed DLL: Qt's, when it's next to the tests (it is in MMOD's build).
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const auto qt = std::filesystem::path(self).parent_path() / L"Qt6Core.dll";
    if (std::filesystem::exists(qt)) {
        const auto signedCheck = mmod::check_dll(qt);
        INFO(signedCheck.signer);
        CHECK(signedCheck.signature == mmod::DllSignature::Signed);
        CHECK_FALSE(signedCheck.signer.empty());

        // The same file with one byte of its code changed: the signature no longer matches.
        const auto tampered = scratch("Tampered.dll");
        std::filesystem::copy_file(qt, tampered, std::filesystem::copy_options::overwrite_existing);
        {
            std::fstream file(tampered, std::ios::binary | std::ios::in | std::ios::out);
            file.seekg(static_cast<std::streamoff>(std::filesystem::file_size(tampered) / 2));
            const char byte = static_cast<char>(file.get());
            file.seekp(static_cast<std::streamoff>(std::filesystem::file_size(tampered) / 2));
            file.put(static_cast<char>(byte ^ 0x01));
        }
        const auto tamperedCheck = mmod::check_dll(tampered);
        INFO(tamperedCheck.signer);
        CHECK(tamperedCheck.signature == mmod::DllSignature::Bad);
        CHECK_THAT(tamperedCheck.signer, ContainsSubstring("changed"));
    }
    std::filesystem::remove_all(abc.parent_path());
}

TEST_CASE("inject_dll loads a DLL into the game once, and only the file that was checked") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const std::filesystem::path dll = MMOD_TEST_DLL_PATH_W;
    const auto check = mmod::check_dll(dll);
    REQUIRE(check.problem.empty());
    REQUIRE_FALSE(loadedIn(process, dll));

    // The file changed after it was checked: refused.
    auto stale = mmod::inject_dll(process, mmod::ModuleMap(process.modules()), dll, std::string(64, '0'));
    CHECK_FALSE(stale.ok);
    CHECK_THAT(stale.message, ContainsSubstring("changed"));
    CHECK_FALSE(loadedIn(process, dll));

    // Anti-cheat in the game: refused.
    auto modules = process.modules();
    modules.push_back({L"EasyAntiCheat_x64.dll", L"C:\\Game\\EasyAntiCheat_x64.dll", 0x7FF000000000, 0x10000});
    auto guarded = mmod::inject_dll(process, mmod::ModuleMap(modules), dll, check.sha256);
    CHECK_FALSE(guarded.ok);
    CHECK_THAT(guarded.message, ContainsSubstring("Easy Anti-Cheat"));
    CHECK_FALSE(loadedIn(process, dll));

    auto loaded = mmod::inject_dll(process, mmod::ModuleMap(process.modules()), dll, check.sha256);
    INFO(loaded.message);
    CHECK(loaded.ok);
    CHECK(loadedIn(process, dll));
    CHECK(target.running());

    // Again: already there, and Windows wouldn't run it a second time.
    auto again = mmod::inject_dll(process, mmod::ModuleMap(process.modules()), dll, check.sha256);
    CHECK_FALSE(again.ok);
    CHECK_THAT(again.message, ContainsSubstring("already loaded"));
}

TEST_CASE("inject_dll refuses a 64-bit DLL for a 32-bit game") {
    const std::wstring exe32 = MMOD_TEST_TARGET32_PATH_W;
    if (!std::filesystem::exists(exe32)) SKIP("the 32-bit practice program isn't built");
    TestTarget target(L"", exe32);
    auto process = mmod::Process::open(target.pid());
    REQUIRE(process.pointer_size() == 4);
    const std::filesystem::path dll = MMOD_TEST_DLL_PATH_W;
    const auto result = mmod::inject_dll(process, mmod::ModuleMap(process.modules()), dll, mmod::check_dll(dll).sha256);
    CHECK_FALSE(result.ok);
    CHECK_THAT(result.message, ContainsSubstring("32-bit"));
    CHECK_FALSE(loadedIn(process, dll));
}
