#pragma once

// Starts MMOD-TestTarget.exe (no window) for the duration of a test, and reads the addresses it
// prints. Shared by the core tests.

#include <windows.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <regex>
#include <string>
#include <thread>

class TestTarget {
public:
    // `arguments`: e.g. L"--mono" for the fake Unity game. `exe`: another build of it (the 32-bit one).
    explicit TestTarget(const std::wstring& arguments = L"", const std::wstring& exe = MMOD_TEST_TARGET_PATH_W) {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        HANDLE read = nullptr;
        HANDLE write = nullptr;
        CreatePipe(&read, &write, &inherit, 0);
        SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = write;
        startup.hStdError = write;
        std::wstring command = L"\"" + exe + L"\"";
        if (!arguments.empty()) command += L" " + arguments;
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                            &startup, &info_)) {
            FAIL("could not start MMOD-TestTarget.exe");
        }
        CloseHandle(write);
        // Read its first screen of output (it ends with the [q] quit line).
        char buffer[4096];
        DWORD got = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (output_.find("[q] quit") == std::string::npos && std::chrono::steady_clock::now() < deadline &&
               ReadFile(read, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
            output_.append(buffer, got);
        }
        CloseHandle(read);
    }
    ~TestTarget() {
        TerminateProcess(info_.hProcess, 0);
        WaitForSingleObject(info_.hProcess, 5000);
        CloseHandle(info_.hThread);
        CloseHandle(info_.hProcess);
    }
    std::uint32_t pid() const { return info_.dwProcessId; }
    bool running() const { return WaitForSingleObject(info_.hProcess, 0) == WAIT_TIMEOUT; }
    const std::string& output() const { return output_; }

    // The address printed on `label`'s line: the value's ("... at 0x...") or, with code = true,
    // the code that changes it ("... code at 0x...").
    std::uintptr_t address(const std::string& label, bool code = false) const {
        const std::regex line(label + (code ? R"([^\n]*code at 0x([0-9A-Fa-f]+))" : R"([^\n]*? at 0x([0-9A-Fa-f]+))"));
        std::smatch m;
        if (!std::regex_search(output_, m, line)) return 0;
        return std::stoull(m[1].str(), nullptr, 16);
    }

private:
    PROCESS_INFORMATION info_{};
    std::string output_;
};
