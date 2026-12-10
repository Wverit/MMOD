#include <mmod/scripting/gamepad.hpp>

#include <windows.h>
#include <xinput.h>

#include <chrono>
#include <mutex>

namespace mmod::scripting {
namespace {

using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// XInput from Windows itself, loaded when first needed (xinput1_4 on Windows 8 and later).
GetState xinput() {
    static const GetState get = [] {
        for (const wchar_t* name : {L"xinput1_4.dll", L"xinput9_1_0.dll"}) {
            if (HMODULE dll = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
                if (auto f = reinterpret_cast<GetState>(GetProcAddress(dll, "XInputGetState"))) return f;
            }
        }
        return GetState{};
    }();
    return get;
}

// XInput's button bits, then the two triggers.
constexpr int kLeftTriggerBit = 16;
constexpr int kRightTriggerBit = 17;

}  // namespace

std::uint32_t pad_buttons() {
    using Clock = std::chrono::steady_clock;
    static std::mutex lock;
    static Clock::time_point readAt{};
    static std::uint32_t held = 0;
    // Asking about a controller that isn't there is slow, so empty places are asked about again
    // only every two seconds; what's held is read at most every 10 ms.
    static Clock::time_point emptyCheckedAt[XUSER_MAX_COUNT]{};
    static bool present[XUSER_MAX_COUNT]{};
    const std::lock_guard guard(lock);
    const auto now = Clock::now();
    if (now - readAt < std::chrono::milliseconds(10)) return held;
    readAt = now;
    held = 0;
    const GetState get = xinput();
    if (!get) return 0;
    for (DWORD user = 0; user < XUSER_MAX_COUNT; ++user) {
        if (!present[user]) {
            if (now - emptyCheckedAt[user] < std::chrono::seconds(2)) continue;
            emptyCheckedAt[user] = now;
        }
        XINPUT_STATE state{};
        present[user] = get(user, &state) == ERROR_SUCCESS;
        if (!present[user]) {
            emptyCheckedAt[user] = now;
            continue;
        }
        held |= state.Gamepad.wButtons;
        if (state.Gamepad.bLeftTrigger > 128) held |= 1u << kLeftTriggerBit;
        if (state.Gamepad.bRightTrigger > 128) held |= 1u << kRightTriggerBit;
    }
    return held;
}

bool key_held(int key) {
    if (is_pad_key(key)) return (pad_buttons() >> (key - kPadKeyBase)) & 1u;
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

}  // namespace mmod::scripting
