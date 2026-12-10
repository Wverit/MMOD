#include "mmod/core/helper.hpp"

#include "mmod/core/pe.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <system_error>
#include <thread>

namespace mmod {
namespace {

std::wstring lower(std::wstring_view text) {
    std::wstring out(text);
    for (auto& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string windowsError(DWORD code) {
    return std::system_category().message(static_cast<int>(code));
}

struct Signature {
    const char* name;
    std::vector<const wchar_t*> modules;  // parts of module names (lower case)
    std::vector<const wchar_t*> files;    // files or folders a game ships it in
};

const std::vector<Signature>& signatures() {
    static const std::vector<Signature> list = {
        {"Easy Anti-Cheat", {L"easyanticheat"}, {L"EasyAntiCheat", L"EasyAntiCheat_EOS_Setup.exe", L"start_protected_game.exe"}},
        {"BattlEye", {L"beclient", L"battleye"}, {L"BattlEye"}},
        {"EA Anti-Cheat", {L"eaanticheat"}, {L"EAAntiCheat.Installer.exe", L"EAAntiCheat.GameServiceLauncher.exe"}},
        {"XIGNCODE3", {L"xigncode", L"x3.xem"}, {L"XIGNCODE"}},
        {"nProtect GameGuard", {L"npgg", L"gameguard"}, {L"GameGuard"}},
        {"Anti-Cheat Expert", {L"ace-base", L"acebase", L"ace-ats", L"anticheatexpert"}, {L"AntiCheatExpert"}},
        {"Denuvo Anti-Cheat", {L"denuvo-anti-cheat", L"denuvoanticheat"}, {}},
        {"PunkBuster", {L"pbcl.dll", L"pbsv.dll", L"pbag.dll"}, {L"PnkBstrA.exe", L"PnkBstrB.exe"}},
        {"Riot Vanguard", {L"vgk.sys", L"vanguard"}, {}},
    };
    return list;
}

std::wstring pipeName(std::uint32_t pid) {
    return L"\\\\.\\pipe\\mmod-helper-" + std::to_wstring(pid);
}

struct Handle {
    HANDLE h = nullptr;
    ~Handle() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

}  // namespace

// ---- Anti-cheat ------------------------------------------------------------------------------

std::vector<AntiCheatFinding> detect_anti_cheat_modules(const ModuleMap& modules) {
    std::vector<AntiCheatFinding> out;
    for (const auto& sig : signatures()) {
        for (const auto& m : modules.modules()) {
            const std::wstring name = lower(m.name);
            const bool match = std::any_of(sig.modules.begin(), sig.modules.end(),
                                           [&](const wchar_t* part) { return name.find(part) != std::wstring::npos; });
            if (match) {
                out.push_back({sig.name, narrow(m.name) + " is loaded in the game", true});
                break;
            }
        }
    }
    return out;
}

std::vector<AntiCheatFinding> detect_anti_cheat(const Process& process, const ModuleMap& modules) {
    auto out = detect_anti_cheat_modules(modules);
    for (auto& f : detect_anti_cheat_files(process.path())) {
        const bool known = std::any_of(out.begin(), out.end(), [&](const auto& k) { return k.name == f.name; });
        if (!known) out.push_back(std::move(f));
    }
    return out;
}

std::vector<AntiCheatFinding> detect_anti_cheat_files(const std::filesystem::path& exe, int levelsUp) {
    std::vector<AntiCheatFinding> out;
    // Files in the game's folder or up to three folders above it (Unreal games keep the EXE in
    // <game>\Binaries\Win64 and anti-cheat at the top).
    std::error_code ec;
    if (exe.empty()) return out;
    std::filesystem::path folder = exe.parent_path();
    for (int up = 0; up <= levelsUp && !folder.empty(); ++up, folder = folder.parent_path()) {
        for (const auto& sig : signatures()) {
            const bool known = std::any_of(out.begin(), out.end(), [&](const auto& f) { return f.name == sig.name; });
            if (known) continue;
            for (const wchar_t* file : sig.files) {
                if (std::filesystem::exists(folder / file, ec)) {
                    out.push_back({sig.name, narrow((folder / file).wstring()) + " is in the game's folder", false});
                    break;
                }
            }
        }
        if (folder == folder.root_path()) break;
    }
    return out;
}

bool anti_cheat_running(const std::vector<AntiCheatFinding>& findings) {
    return std::any_of(findings.begin(), findings.end(), [](const auto& f) { return f.running; });
}

std::string describe_anti_cheat(const std::vector<AntiCheatFinding>& findings) {
    if (findings.empty()) return "None found.";
    std::string running;
    std::string installed;
    for (const auto& f : findings) {
        std::string& list = f.running ? running : installed;
        list += (list.empty() ? "" : ", ") + f.name;
    }
    std::string text;
    if (!running.empty()) text = running + " is running in this game: MMOD won't load its in-game helper into it.";
    if (!installed.empty()) {
        text += (text.empty() ? "" : " ") + installed +
                " files are in the game's folder but it isn't running (fine offline; MMOD checks again before "
                "loading anything into the game).";
    }
    return text;
}

// ---- The helper ----------------------------------------------------------------------------

std::filesystem::path default_helper_path() {
    wchar_t buffer[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return std::filesystem::path(std::wstring(buffer, n)).parent_path() / kHelperDllName;
}

std::filesystem::path helper32_path(const std::filesystem::path& dll) {
    std::filesystem::path name = dll.stem();
    name += L"32";
    name += dll.extension();
    return dll.parent_path() / L"x86" / name;
}

namespace {

// Where LoadLibraryW is in a 32-bit game: its own 32-bit kernel32.dll (not MMOD's), found from
// the game's module list and the DLL's exports on disk. 0 if it can't be found.
Address loadLibrary32(const Process& process) {
    for (const wchar_t* dll : {L"kernel32.dll", L"kernelbase.dll"}) {
        for (const auto& m : process.modules()) {
            if (lower(m.name) != dll || m.base > 0xFFFFFFFFull) continue;  // (the 64-bit DLLs WOW64 has too)
            const auto image = PeImage::from_file(m.path);
            if (!image) continue;
            for (const auto& e : image->exports()) {
                if (e.name == "LoadLibraryW" && e.forward.empty() && e.rva) return m.base + e.rva;
            }
        }
    }
    return 0;
}

}  // namespace

bool helper_loaded(const Process& process) {
    // MMOD-Helper.dll, or a copy of it (see staged_helper_path).
    for (const auto& m : process.modules()) {
        const std::wstring name = lower(m.name);
        if (name.starts_with(L"mmod-helper") && name.ends_with(L".dll")) return true;
    }
    return false;
}

std::optional<RemoteLoad> load_library_in(const Process& process, const std::filesystem::path& dll,
                                          std::chrono::milliseconds timeout, std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    Handle game{OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                PROCESS_VM_READ | SYNCHRONIZE,
                            FALSE, process.pid())};
    if (!game.h) {
        problem = "Can't open the game to load a DLL into it (" + windowsError(GetLastError()) + ").";
        return std::nullopt;
    }
    // LoadLibraryW(path) on a new thread in the game. kernel32.dll is at the same address in
    // every 64-bit process of a Windows session, so our LoadLibraryW is the game's too; a 32-bit
    // game has its own.
    Address loadLibraryAt = reinterpret_cast<Address>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (process.pointer_size() == 4) {
        loadLibraryAt = loadLibrary32(process);
        if (!loadLibraryAt) {
            problem = "Can't find LoadLibraryW in the 32-bit game (is it still starting?).";
            return std::nullopt;
        }
    }
    const std::wstring path = dll.wstring();
    const std::size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(game.h, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        problem = "Can't allocate memory in the game (" + windowsError(GetLastError()) + ").";
        return std::nullopt;
    }
    RemoteLoad load;
    bool started = false;
    bool freeIt = true;
    if (WriteProcessMemory(game.h, remote, path.c_str(), bytes, nullptr)) {
        auto* loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(loadLibraryAt);
        Handle thread{CreateRemoteThread(game.h, nullptr, 0, loadLibrary, remote, 0, nullptr)};
        if (thread.h) {
            started = true;
            if (WaitForSingleObject(thread.h, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0) {
                DWORD exitCode = 0;
                GetExitCodeThread(thread.h, &exitCode);
                load.finished = true;
                load.result = exitCode;
            } else {
                freeIt = false;  // the thread is still reading the path
            }
        } else {
            problem = "Can't start a thread in the game (" + windowsError(GetLastError()) + ").";
        }
    } else {
        problem = "Can't write to the game (" + windowsError(GetLastError()) + ").";
    }
    if (freeIt) VirtualFreeEx(game.h, remote, 0, MEM_RELEASE);
    if (!started) return std::nullopt;
    return load;
}

std::optional<std::filesystem::path> staged_helper_path(const std::filesystem::path& dll, std::string* error) {
    // Games load a copy, named after the DLL's size and time, so a game holding it never locks
    // the file MMOD is built or updated into.
    std::error_code ec;
    const auto size = std::filesystem::file_size(dll, ec);
    const auto time = std::filesystem::last_write_time(dll, ec).time_since_epoch().count();
    if (ec) {
        if (error) *error = "Can't read " + narrow(dll.wstring()) + ".";
        return std::nullopt;
    }
    const auto folder = std::filesystem::temp_directory_path(ec) / "MMOD";
    std::filesystem::create_directories(folder, ec);
    wchar_t name[64];
    std::swprintf(name, 64, L"MMOD-Helper-%llx-%llx.dll", static_cast<unsigned long long>(time),
                  static_cast<unsigned long long>(size));
    const auto copy = folder / name;
    if (!std::filesystem::exists(copy, ec) &&
        !std::filesystem::copy_file(dll, copy, std::filesystem::copy_options::overwrite_existing, ec)) {
        if (error) *error = "Can't copy the helper to " + narrow(copy.wstring()) + " (" + ec.message() + ").";
        return std::nullopt;
    }
    return copy;
}

std::unique_ptr<HelperConnection> HelperConnection::connect(std::uint32_t pid, std::string* error) {
    const std::wstring name = pipeName(pid);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 5; ++attempt) {
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name.c_str(), 1000)) break;
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error) *error = "The helper isn't answering in the game (" + windowsError(GetLastError()) + ").";
        return nullptr;
    }
    // Only talk to the game itself (not some other program that took the pipe's name first).
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(pipe, &server) || server != pid) {
        CloseHandle(pipe);
        if (error) *error = "The helper's pipe doesn't belong to the game; not using it.";
        return nullptr;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
    return std::unique_ptr<HelperConnection>(new HelperConnection(pid, pipe));
}

std::unique_ptr<HelperConnection> HelperConnection::load(const Process& process, const ModuleMap& modules,
                                                         const std::filesystem::path& dll, std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    const auto findings = detect_anti_cheat_modules(modules);
    if (anti_cheat_running(findings)) {
        problem = describe_anti_cheat(findings) + " MMOD is for single-player and offline games.";
        return nullptr;
    }
    const std::uint32_t pid = process.pid();
    // One load at a time for each game (from any MMOD program): two at once could both find the
    // helper missing and both load it, and Windows would then count it loaded twice, so it would
    // stay in the game after unloading.
    struct LoadTurn {
        HANDLE mutex = nullptr;
        ~LoadTurn() {
            if (mutex) {
                ReleaseMutex(mutex);
                CloseHandle(mutex);
            }
        }
    } turn;
    const std::wstring turnName = L"Local\\mmod-helper-load-" + std::to_wstring(pid);
    if (HANDLE mutex = CreateMutexW(nullptr, FALSE, turnName.c_str())) {
        const DWORD waited = WaitForSingleObject(mutex, 30000);
        if (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED) {
            turn.mutex = mutex;
        } else {
            CloseHandle(mutex);
            problem = "Another MMOD program has been loading the helper into this game for too long.";
            return nullptr;
        }
    }
    if (helper_loaded(process)) {
        auto existing = connect(pid, &problem);
        if (!existing) return nullptr;
        const auto pong = existing->ping(&problem);
        if (!pong) return nullptr;
        if (existing->protocol() >= kHelperProtocol) return existing;
        // An older helper (from an earlier MMOD) is in the game: swap it for this one.
        if (!existing->unload(process, &problem)) {
            problem = "An older MMOD helper is in the game and can't be swapped for the new one: " + problem;
            return nullptr;
        }
    }
    // 32-bit games get the 32-bit helper (built next to it, in x86\).
    const bool is32 = process.pointer_size() == 4;
    const std::filesystem::path helper = is32 ? helper32_path(dll) : dll;
    std::error_code ec;
    if (!std::filesystem::exists(helper, ec)) {
        problem = std::string(is32 ? "MMOD's 32-bit helper, for 32-bit games, is missing" : "MMOD-Helper.dll is missing") +
                  " (expected at " + narrow(helper.wstring()) + ").";
        return nullptr;
    }

    const auto staged = staged_helper_path(helper, &problem);
    if (!staged) return nullptr;
    const auto loaded = load_library_in(process, std::filesystem::absolute(*staged, ec), std::chrono::seconds(10), &problem);
    if (!loaded) return nullptr;
    if (!loaded->finished || loaded->result == 0) {  // LoadLibraryW returned null (or timed out)
        problem = "Windows couldn't load MMOD-Helper.dll into the game.";
        return nullptr;
    }
    // The helper starts its pipe on its own thread; give it a moment.
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (auto connection = connect(pid, &problem)) {
            if (connection->ping(&problem)) return connection;
            return nullptr;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return nullptr;
}

HelperConnection::~HelperConnection() {
    if (pipe_) CloseHandle(pipe_);
}

std::optional<std::string> HelperConnection::request(std::string_view text, std::string* error,
                                                     std::chrono::milliseconds timeout) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    if (!pipe_ && !reconnect_) {
        problem = "Not connected to the helper.";
        return std::nullopt;
    }
    if (!pipe_) {
        // The last request timed out: its answer may still arrive on that connection, so a fresh
        // one is used instead.
        auto fresh = connect(pid_, &problem);
        if (!fresh) return std::nullopt;
        pipe_ = fresh->pipe_;
        fresh->pipe_ = nullptr;
        reconnect_ = false;
    }
    // Drops the connection after a timeout (see above).
    auto abandon = [this] {
        CancelIo(pipe_);
        CloseHandle(pipe_);
        pipe_ = nullptr;
        reconnect_ = true;
    };
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED write{};
    write.hEvent = event.h;
    DWORD done = 0;
    if (!WriteFile(pipe_, text.data(), static_cast<DWORD>(text.size()), nullptr, &write) && GetLastError() != ERROR_IO_PENDING) {
        problem = "Couldn't send to the helper (" + windowsError(GetLastError()) + ").";
        return std::nullopt;
    }
    if (WaitForSingleObject(event.h, static_cast<DWORD>(timeout.count())) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(pipe_, &write, &done, FALSE)) {
        abandon();
        problem = "The helper didn't take the request.";
        return std::nullopt;
    }
    // The answer is one message, which may be longer than one read.
    std::string reply;
    for (;;) {
        ResetEvent(event.h);
        const std::size_t at = reply.size();
        reply.resize(at + 64 * 1024);
        OVERLAPPED read{};
        read.hEvent = event.h;
        if (!ReadFile(pipe_, reply.data() + at, 64 * 1024, nullptr, &read) && GetLastError() != ERROR_IO_PENDING &&
            GetLastError() != ERROR_MORE_DATA) {
            problem = "The helper closed the connection (" + windowsError(GetLastError()) + ").";
            return std::nullopt;
        }
        if (WaitForSingleObject(event.h, static_cast<DWORD>(timeout.count())) != WAIT_OBJECT_0) {
            CancelIo(pipe_);
            GetOverlappedResult(pipe_, &read, &done, TRUE);
            abandon();
            problem = "The helper didn't answer in time.";
            return std::nullopt;
        }
        done = 0;
        const bool complete = GetOverlappedResult(pipe_, &read, &done, FALSE) != 0;
        reply.resize(at + done);
        if (complete) return reply;
        if (GetLastError() != ERROR_MORE_DATA) {
            problem = "The helper's answer couldn't be read (" + windowsError(GetLastError()) + ").";
            return std::nullopt;
        }
    }
}

std::optional<std::string> HelperConnection::ping(std::string* error) {
    auto reply = request("ping", error);
    if (reply && !reply->starts_with("pong ")) {
        if (error) *error = "Unexpected answer from the helper: " + *reply;
        return std::nullopt;
    }
    if (reply) protocol_ = std::atoi(reply->c_str() + 5);
    return reply;
}

namespace {

std::optional<ClockSpeed> parseClockSpeed(const std::string& text) {
    // "speed <x> ahead_ms <ms> hooks <names|none> skipped <names|none>"
    ClockSpeed s;
    char hooks[256]{};
    char skipped[256]{};
    if (sscanf_s(text.c_str(), "speed %lf ahead_ms %lf hooks %255s skipped %255s", &s.speed, &s.ahead_ms, hooks,
                 static_cast<unsigned>(sizeof(hooks)), skipped, static_cast<unsigned>(sizeof(skipped))) != 4) {
        return std::nullopt;
    }
    s.functions = std::string(hooks) == "none" ? "" : hooks;
    s.skipped = std::string(skipped) == "none" ? "" : skipped;
    s.hooked = !s.functions.empty();
    return s;
}

}  // namespace

bool HelperConnection::set_clock_speed(double speed, std::string* error) {
    speed = std::clamp(speed, kMinClockSpeed, kMaxClockSpeed);
    char command[64];
    std::snprintf(command, sizeof(command), "speed %.6g", speed);
    const auto reply = request(command, error);
    if (!reply) return false;
    if (!reply->starts_with("ok ")) {
        if (error) *error = reply->starts_with("error ") ? reply->substr(6) : "Unexpected answer from the helper: " + *reply;
        return false;
    }
    return true;
}

std::optional<ClockSpeed> HelperConnection::clock_speed(std::string* error) {
    const auto reply = request("status", error);
    if (!reply) return std::nullopt;
    auto parsed = parseClockSpeed(*reply);
    if (!parsed && error) *error = "Unexpected answer from the helper: " + *reply;
    return parsed;
}

bool HelperConnection::unload(const Process& process, std::string* error) {
    const auto reply = request("unload", error, std::chrono::seconds(5));
    if (!reply || *reply != "bye") {
        if (error && reply) {
            *error = reply->starts_with("error ") ? "The helper can't leave the game right now: " + reply->substr(6)
                                                  : "Unexpected answer from the helper: " + *reply;
        }
        return false;
    }
    CloseHandle(pipe_);
    pipe_ = nullptr;
    // It leaves on a thread of its own, which a busy game (or computer) can take a while to run.
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (!helper_loaded(process)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (error) *error = "The helper said goodbye but is still loaded in the game.";
    return false;
}

}  // namespace mmod
