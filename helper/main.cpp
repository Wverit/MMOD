// MMOD-Helper.dll: MMOD's small helper inside a game. MMOD loads it (only into games without
// anti-cheat) when a feature needs code running in the game itself, such as the speedhack.
//
// It answers on a named pipe, \\.\pipe\mmod-helper-<game PID>, that only the same Windows user
// can open and that refuses connections from other computers. One request per message, one
// reply per message (plain text):
//   ping       -> "pong <protocol version> <PID>"
//   speed <x>  -> "ok <status>": the game's clocks run at x times normal speed from now on
//   status     -> the speedhack's status (see speedhack.hpp)
//   unload     -> "bye", then the helper takes its hooks out and removes itself from the game
//                 ("error ..." if it can't safely do that right now)
// Anything else -> "error unknown command: <text>"
//
// DllMain only starts a thread; everything happens there (nothing runs under the loader lock).

#include <windows.h>
#include <sddl.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "speedhack.hpp"

namespace {

constexpr int kProtocolVersion = 2;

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

std::string answer(const std::string& request, bool* unload) {
    if (request == "ping") {
        char reply[64];
        std::snprintf(reply, sizeof(reply), "pong %d %lu", kProtocolVersion, GetCurrentProcessId());
        return reply;
    }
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
        std::string error;
        if (!speedhack::remove(g_module, &error)) return "error " + error;
        *unload = true;
        return "bye";
    }
    return "error unknown command: " + request;
}

DWORD WINAPI serve(void*) {
    wchar_t name[64];
    std::swprintf(name, 64, L"\\\\.\\pipe\\mmod-helper-%lu", GetCurrentProcessId());
    SECURITY_ATTRIBUTES security{};
    const bool secured = currentUserOnly(&security);
    bool unload = false;
    while (!unload) {
        HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       1, 4096, 4096, 0, secured ? &security : nullptr);
        if (pipe == INVALID_HANDLE_VALUE) break;
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            char buffer[4096];
            DWORD got = 0;
            while (!unload && ReadFile(pipe, buffer, sizeof(buffer), &got, nullptr)) {
                const std::string reply = answer(std::string(buffer, got), &unload);
                DWORD written = 0;
                WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr);
            }
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
    if (secured) LocalFree(security.lpSecurityDescriptor);
    // Two references to drop: the one MMOD's LoadLibrary made, and our own (see DllMain).
    FreeLibrary(g_module);
    FreeLibraryAndExitThread(g_module, 0);
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;  // (no DisableThreadLibraryCalls: the static C runtime needs thread notifications)
        // Keep a reference of our own, released by FreeLibraryAndExitThread when unloading, so the
        // DLL can't disappear under the server thread.
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&serve), &self);
        if (HANDLE thread = CreateThread(nullptr, 0, serve, nullptr, 0, nullptr)) CloseHandle(thread);
    }
    return TRUE;
}
