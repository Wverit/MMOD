// MMOD-Helper.dll: MMOD's small helper inside a game. MMOD loads it (only into games without
// anti-cheat) when a feature needs code running in the game itself, such as the speedhack or
// reading a Unity game's C# classes.
//
// It answers on a named pipe, \\.\pipe\mmod-helper-<game PID>, that only the same Windows user
// can open and that refuses connections from other computers (several connections at once). One
// request per message, one reply per message (plain text, any length):
//   ping       -> "pong <protocol version> <PID>"
//   speed <x>  -> "ok <status>": the game's clocks run at x times normal speed from now on
//   status     -> the speedhack's status (see speedhack.hpp)
//   mono ...   -> Unity requests (the game's C# classes, and calling its static methods on its main
//                 thread), see mono.cpp; answered by il2cpp.cpp in
//                 IL2CPP games
//   unload     -> "bye", then the helper takes its hooks out, closes every connection and removes
//                 itself from the game ("error ..." if it can't safely do that right now)
// Anything else -> "error unknown command: <text>"
//
// DllMain only starts a thread; everything happens there (nothing runs under the loader lock).

#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "il2cpp.hpp"
#include "main_thread.hpp"
#include "mono.hpp"
#include "speedhack.hpp"

namespace {

constexpr int kProtocolVersion = 6;

HMODULE g_module = nullptr;

// A security descriptor that lets only the current user (and SYSTEM) open the pipe.
bool currentUserOnly(SECURITY_ATTRIBUTES* attributes) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::string buffer(size, '\0');
    const bool ok = GetTokenInformation(token, TokenUser, buffer.data(), size, &size) != 0;
    CloseHandle(token);
    if (!ok) return false;
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid)) return false;
    const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;SY)(A;;GA;;;") + sid + L")";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        return false;
    }
    attributes->nLength = sizeof(*attributes);
    attributes->lpSecurityDescriptor = descriptor;  // kept for the helper's lifetime
    attributes->bInheritHandle = FALSE;
    return true;
}

std::mutex g_speedLock;  // the speedhack's commands (and unloading), one at a time
std::atomic<bool> g_leaving{false};  // an unload was accepted: there's only ever one

std::string answer(const std::string& request, bool* unload) {
    if (request == "ping") {
        char reply[64];
        std::snprintf(reply, sizeof(reply), "pong %d %lu", kProtocolVersion, GetCurrentProcessId());
        return reply;
    }
    // The game's C# runtime: Mono, or IL2CPP for games compiled ahead of time.
    if (request.rfind("mono ", 0) == 0) {
        if (!mono::present() && il2cpp::present()) {
            if (request.rfind("mono call", 0) == 0) {
                return "error calling the game's functions works in Unity games that use Mono; this one uses IL2CPP";
            }
            return il2cpp::answer(request.substr(5));
        }
        return mono::answer(request.substr(5));
    }
    std::lock_guard lock(g_speedLock);
    if (request.rfind("speed ", 0) == 0) {
        char* end = nullptr;
        const double speed = std::strtod(request.c_str() + 6, &end);
        if (end == request.c_str() + 6) return "error the speed isn't a number";
        std::string error;
        if (!speedhack::set_speed(speed, &error)) return "error " + error;
        return "ok " + speedhack::status();
    }
    if (request == "status") return speedhack::status();
    if (request == "unload") {
        if (g_leaving) return "error the helper is already leaving the game";
        std::string error;
        if (!speedhack::remove(g_module, &error)) return "error " + error;
        main_thread::remove();
        g_leaving = true;
        *unload = true;
        return "bye";
    }
    return "error unknown command: " + request;
}

// Every connection has its own thread (MMOD's window, an agent and the command line may all be
// connected at once). Each thread holds a reference to the DLL and drops it as it exits, so the
// DLL only leaves the game once the last of them is done.
struct Connection {
    HANDLE pipe = nullptr;
    HANDLE thread = nullptr;
};
std::mutex g_connectionsLock;
std::vector<Connection> g_connections;
std::atomic<bool> g_stopping{false};
HANDLE g_listener = nullptr;  // the listening thread, for CancelSynchronousIo
wchar_t g_pipeName[64];
SECURITY_ATTRIBUTES g_security{};
bool g_secured = false;

void addReference() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&addReference), &self);
}

// Reads one whole message (it may be longer than the buffer).
bool readMessage(HANDLE pipe, std::string* message) {
    message->clear();
    char buffer[4096];
    for (;;) {
        DWORD got = 0;
        if (ReadFile(pipe, buffer, sizeof(buffer), &got, nullptr)) {
            message->append(buffer, got);
            return true;
        }
        if (GetLastError() != ERROR_MORE_DATA) return false;
        message->append(buffer, got);
    }
}

// Asks the other connections and the listener to finish, and waits (a little) until they have.
void stopOthers(HANDLE self) {
    g_stopping = true;
    for (int attempt = 0; attempt < 200; ++attempt) {
        bool others = false;
        {
            std::lock_guard lock(g_connectionsLock);
            for (const auto& c : g_connections) {
                if (c.thread == self) continue;
                others = true;
                CancelSynchronousIo(c.thread);
                DisconnectNamedPipe(c.pipe);
            }
        }
        if (g_listener) {
            if (WaitForSingleObject(g_listener, 0) == WAIT_OBJECT_0) {
                CloseHandle(g_listener);
                g_listener = nullptr;
            } else {
                others = true;
                CancelSynchronousIo(g_listener);
                // Wake ConnectNamedPipe by connecting (and closing straight away).
                HANDLE wake = CreateFileW(g_pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
            }
        }
        if (!others) return;
        Sleep(10);
    }
}

DWORD WINAPI serveConnection(void* param) {
    HANDLE pipe = param;
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
    {
        std::lock_guard lock(g_connectionsLock);
        g_connections.push_back({pipe, self});
    }
    bool unload = false;
    std::string request;
    while (!unload && !g_stopping && readMessage(pipe, &request)) {
        const std::string reply = answer(request, &unload);
        DWORD written = 0;
        WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr);
    }
    if (unload) {
        FlushFileBuffers(pipe);
        stopOthers(self);
        il2cpp::stop();
    }
    mono::detach_thread();
    il2cpp::detach_thread();
    {
        std::lock_guard lock(g_connectionsLock);
        for (auto it = g_connections.begin(); it != g_connections.end(); ++it) {
            if (it->thread == self) {
                g_connections.erase(it);
                break;
            }
        }
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    CloseHandle(self);
    if (unload) {
        if (g_secured) LocalFree(g_security.lpSecurityDescriptor);
        FreeLibrary(g_module);  // the reference MMOD's LoadLibrary made
    }
    FreeLibraryAndExitThread(g_module, 0);  // this thread's own reference
}

DWORD WINAPI listen(void*) {
    g_secured = currentUserOnly(&g_security);
    while (!g_stopping) {
        HANDLE pipe = CreateNamedPipeW(g_pipeName, PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       PIPE_UNLIMITED_INSTANCES, 64 * 1024, 4096, 0, g_secured ? &g_security : nullptr);
        if (pipe == INVALID_HANDLE_VALUE) break;
        const bool connected = ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (!connected || g_stopping) {
            CloseHandle(pipe);
            continue;
        }
        addReference();
        if (HANDLE thread = CreateThread(nullptr, 0, serveConnection, pipe, 0, nullptr)) {
            CloseHandle(thread);
        } else {
            CloseHandle(pipe);
            FreeLibrary(g_module);
        }
    }
    FreeLibraryAndExitThread(g_module, 0);  // the listener's reference (see DllMain)
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;  // (no DisableThreadLibraryCalls: the static C runtime needs thread notifications)
        std::swprintf(g_pipeName, 64, L"\\\\.\\pipe\\mmod-helper-%lu", GetCurrentProcessId());
        // The listening thread keeps a reference of its own, so the DLL can't disappear under it.
        addReference();
        g_listener = CreateThread(nullptr, 0, listen, nullptr, 0, nullptr);
    }
    return TRUE;
}
