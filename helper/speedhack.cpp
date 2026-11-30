// The speedhack, inside the game: the Windows functions games read time from are replaced by
// versions that let time run faster or slower.
//
// Hooked (each where it's really implemented, following the small jump stubs that kernel32 and
// friends forward through): QueryPerformanceCounter (ntdll!RtlQueryPerformanceCounter and the
// kernel32/kernelbase exports), GetTickCount, GetTickCount64 and timeGetTime. Each function's
// first 12 bytes become "mov rax, <ours>; jmp rax". The originals are never called again, so no
// copies of their code are needed: every fake clock is worked out from one real source,
// ntdll!NtQueryPerformanceCounter (a separate function that isn't hooked).
//
// fake counter = fake0 + (real counter - real0) * speed. A speed change sets fake0/real0 to "now",
// so fake time carries on smoothly from where it was and never runs backwards. The wall clock
// (GetSystemTime*, file times) is left alone.
//
// Patching and unpatching happen with the game's other threads suspended, retrying while any of
// them is inside the bytes being changed (or, when removing, inside the helper's code).

#include "speedhack.hpp"

#include <windows.h>
#include <timeapi.h>
#include <tlhelp32.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace speedhack {
namespace {

using NtQueryPerformanceCounterFn = LONG(NTAPI*)(LARGE_INTEGER*, LARGE_INTEGER*);

NtQueryPerformanceCounterFn g_realCounter = nullptr;
LONGLONG g_frequency = 1;
// Clock values when the hooks went in: the fake clocks start from these.
LONGLONG g_counter0 = 0;
ULONGLONG g_tick0 = 0;
DWORD g_time0 = 0;

// The current speed and where it started from, read without locks (a sequence counter tells a
// reader to retry if it overlapped a change). There is only one writer: the pipe thread.
std::atomic<unsigned> g_sequence{0};
std::atomic<LONGLONG> g_fake0{0};
std::atomic<LONGLONG> g_real0{0};
std::atomic<double> g_speed{1.0};

// Hooked calls running right now (so the helper isn't unloaded under one).
std::atomic<int> g_inFlight{0};

struct InFlight {
    InFlight() { g_inFlight.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlight() { g_inFlight.fetch_sub(1, std::memory_order_acq_rel); }
};

LONGLONG realCounter() {
    LARGE_INTEGER c{};
    g_realCounter(&c, nullptr);
    return c.QuadPart;
}

LONGLONG fakeCounterAt(LONGLONG real) {
    for (;;) {
        const unsigned before = g_sequence.load(std::memory_order_acquire);
        if (before & 1) {
            YieldProcessor();
            continue;
        }
        const LONGLONG fake0 = g_fake0.load(std::memory_order_relaxed);
        const LONGLONG real0 = g_real0.load(std::memory_order_relaxed);
        const double speed = g_speed.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_sequence.load(std::memory_order_relaxed) == before) {
            return fake0 + static_cast<LONGLONG>(static_cast<double>(real - real0) * speed);
        }
    }
}

// Fake seconds since the hooks went in.
double fakeSeconds() {
    return static_cast<double>(fakeCounterAt(realCounter()) - g_counter0) / static_cast<double>(g_frequency);
}

BOOL WINAPI hookQueryPerformanceCounter(LARGE_INTEGER* out) {
    InFlight call;
    if (!out) return FALSE;
    out->QuadPart = fakeCounterAt(realCounter());
    return TRUE;
}

ULONGLONG WINAPI hookGetTickCount64() {
    InFlight call;
    return g_tick0 + static_cast<ULONGLONG>(fakeSeconds() * 1000.0);
}

DWORD WINAPI hookGetTickCount() {
    InFlight call;
    return static_cast<DWORD>(g_tick0 + static_cast<ULONGLONG>(fakeSeconds() * 1000.0));
}

DWORD WINAPI hookTimeGetTime() {
    InFlight call;
    return g_time0 + static_cast<DWORD>(static_cast<ULONGLONG>(fakeSeconds() * 1000.0));
}

#ifdef _WIN64
constexpr std::size_t kPatchSize = 12;  // mov rax, imm64 (10) + jmp rax (2)
#else
constexpr std::size_t kPatchSize = 5;  // jmp rel32 (32-bit games: everything is within reach)
#endif

struct Patch {
    std::string name;  // e.g. "kernel32!GetTickCount"
    BYTE* target = nullptr;
    BYTE original[kPatchSize]{};
    void* hook = nullptr;
};

std::vector<Patch> g_patches;
std::string g_skipped;  // functions that couldn't be hooked safely, for status
bool g_installed = false;

// Follows the jump stubs exports often are (jmp [rip+x], jmp rel32) to the real function.
BYTE* follow(BYTE* code) {
    for (int hops = 0; code && hops < 4; ++hops) {
#ifndef _WIN64
        if (code[0] == 0xFF && code[1] == 0x25) {  // jmp [abs32]
            BYTE** slot = nullptr;
            std::memcpy(&slot, code + 2, 4);
            code = *slot;
            continue;
        }
#endif
        if (code[0] == 0x48 && code[1] == 0xFF && code[2] == 0x25) {
            std::int32_t disp;
            std::memcpy(&disp, code + 3, 4);
            std::memcpy(&code, code + 7 + disp, 8);
        } else if (code[0] == 0xFF && code[1] == 0x25) {
            std::int32_t disp;
            std::memcpy(&disp, code + 2, 4);
            std::memcpy(&code, code + 6 + disp, 8);
        } else if (code[0] == 0xE9) {
            std::int32_t disp;
            std::memcpy(&disp, code + 1, 4);
            code = code + 5 + disp;
        } else {
            break;
        }
    }
    return code;
}

// Whether the function at `code` is at least kPatchSize bytes long (so the patch stays inside it).
bool longEnough(BYTE* code) {
#ifdef _WIN64
    DWORD64 base = 0;
    if (const auto* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(code), &base, nullptr)) {
        return base + entry->BeginAddress == reinterpret_cast<DWORD64>(code) &&
               entry->EndAddress - entry->BeginAddress >= kPatchSize;
    }
#endif
    // A leaf function (no unwind data, like GetTickCount): no return in the first kPatchSize
    // bytes, and one soon after.
    for (std::size_t i = 0; i < kPatchSize; ++i) {
        if (code[i] == 0xC3 || code[i] == 0xC2 || code[i] == 0xCC) return false;
    }
    for (std::size_t i = kPatchSize; i < 64; ++i) {
        if (code[i] == 0xC3) return true;
#ifndef _WIN64
        if (code[i] == 0xC2) return true;  // ret n: 32-bit Windows functions take their arguments off the stack
#endif
    }
    return false;
}

void addTarget(const wchar_t* module, const char* function, void* hook, const char* label) {
    HMODULE m = GetModuleHandleW(module);
    if (!m) m = LoadLibraryW(module);  // winmm: load it, so timeGetTime is covered when the game loads it
    if (!m) return;
    auto* code = follow(reinterpret_cast<BYTE*>(GetProcAddress(m, function)));
    if (!code) return;
    for (const auto& p : g_patches) {
        if (p.target == code) return;  // the same function through another export
    }
    if (!longEnough(code)) {
        g_skipped += std::string(g_skipped.empty() ? "" : ",") + label;
        return;
    }
    Patch p;
    p.name = label;
    p.target = code;
    std::memcpy(p.original, code, kPatchSize);
    p.hook = hook;
    g_patches.push_back(std::move(p));
}

struct PausedThread {
    HANDLE handle = nullptr;
    bool suspended = false;
};

// Suspends every other thread of the game, checks none is in `ranges` (and, with `noneInFlight`,
// none is in a hooked call), runs `change`, and resumes them. Retries for a while if a thread is
// in the way. Everything that allocates happens before the threads are suspended.
template <class Change>
bool whilePaused(const std::vector<std::pair<std::uintptr_t, std::size_t>>& ranges, bool noneInFlight, Change change) {
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    for (int attempt = 0; attempt < 200; ++attempt) {
        std::vector<PausedThread> threads;
        threads.reserve(512);
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return false;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self) continue;
            if (HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID)) {
                threads.push_back({t, false});
            }
        }
        CloseHandle(snapshot);
        bool clear = true;
        for (auto& t : threads) t.suspended = SuspendThread(t.handle) != static_cast<DWORD>(-1);
        for (auto& t : threads) {
            if (!t.suspended) continue;
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(t.handle, &context)) continue;  // finishes the suspension too
            for (const auto& [start, size] : ranges) {
#ifdef _WIN64
                const std::uintptr_t at = context.Rip;
#else
                const std::uintptr_t at = context.Eip;
#endif
                if (at >= start && at < start + size) clear = false;
            }
        }
        if (clear && noneInFlight && g_inFlight.load(std::memory_order_acquire) != 0) clear = false;
        if (clear) change();
        for (auto& t : threads) {
            if (t.suspended) ResumeThread(t.handle);
            CloseHandle(t.handle);
        }
        if (clear) return true;
        Sleep(1);
    }
    return false;
}

std::vector<std::pair<std::uintptr_t, std::size_t>> patchRanges() {
    std::vector<std::pair<std::uintptr_t, std::size_t>> ranges;
    for (const auto& p : g_patches) ranges.emplace_back(reinterpret_cast<std::uintptr_t>(p.target), kPatchSize);
    return ranges;
}

void write(BYTE* target, const BYTE* bytes) {
    DWORD old = 0;
    VirtualProtect(target, kPatchSize, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(target, bytes, kPatchSize);
    VirtualProtect(target, kPatchSize, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, kPatchSize);
}

bool install(std::string* error) {
    if (g_installed) return true;
    g_realCounter = reinterpret_cast<NtQueryPerformanceCounterFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryPerformanceCounter")));
    if (!g_realCounter) {
        *error = "NtQueryPerformanceCounter wasn't found";
        return false;
    }
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    g_frequency = frequency.QuadPart > 0 ? frequency.QuadPart : 1;

    g_patches.clear();
    g_skipped.clear();
    g_patches.reserve(16);
    addTarget(L"ntdll.dll", "RtlQueryPerformanceCounter", reinterpret_cast<void*>(&hookQueryPerformanceCounter), "QueryPerformanceCounter");
    addTarget(L"kernel32.dll", "QueryPerformanceCounter", reinterpret_cast<void*>(&hookQueryPerformanceCounter), "QueryPerformanceCounter");
    addTarget(L"kernelbase.dll", "QueryPerformanceCounter", reinterpret_cast<void*>(&hookQueryPerformanceCounter), "QueryPerformanceCounter");
    addTarget(L"kernel32.dll", "GetTickCount", reinterpret_cast<void*>(&hookGetTickCount), "GetTickCount");
    addTarget(L"kernelbase.dll", "GetTickCount", reinterpret_cast<void*>(&hookGetTickCount), "GetTickCount");
    addTarget(L"kernel32.dll", "GetTickCount64", reinterpret_cast<void*>(&hookGetTickCount64), "GetTickCount64");
    addTarget(L"kernelbase.dll", "GetTickCount64", reinterpret_cast<void*>(&hookGetTickCount64), "GetTickCount64");
    addTarget(L"winmm.dll", "timeGetTime", reinterpret_cast<void*>(&hookTimeGetTime), "timeGetTime");
    if (g_patches.empty()) {
        *error = "none of the clock functions could be hooked safely";
        return false;
    }

    // Where the fake clocks start: the real values now (read before anything is hooked).
    g_counter0 = realCounter();
    g_tick0 = GetTickCount64();
    g_time0 = timeGetTime();
    g_fake0 = g_counter0;
    g_real0 = g_counter0;
    g_speed = 1.0;

    std::vector<std::array<BYTE, kPatchSize>> code(g_patches.size());
    for (std::size_t i = 0; i < g_patches.size(); ++i) {
#ifdef _WIN64
        code[i][0] = 0x48;  // mov rax, imm64
        code[i][1] = 0xB8;
        const auto hook = reinterpret_cast<std::uint64_t>(g_patches[i].hook);
        std::memcpy(&code[i][2], &hook, 8);
        code[i][10] = 0xFF;  // jmp rax
        code[i][11] = 0xE0;
#else
        code[i][0] = 0xE9;  // jmp rel32
        const auto distance = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(g_patches[i].hook) -
                                                        (reinterpret_cast<std::uintptr_t>(g_patches[i].target) + 5));
        std::memcpy(&code[i][1], &distance, 4);
#endif
    }
    const bool done = whilePaused(patchRanges(), false, [&] {
        for (std::size_t i = 0; i < g_patches.size(); ++i) write(g_patches[i].target, code[i].data());
    });
    if (!done) {
        *error = "the game's threads kept running through the clock functions; try again";
        g_patches.clear();
        return false;
    }
    g_installed = true;
    return true;
}

}  // namespace

bool set_speed(double speed, std::string* error) {
    if (!(speed > 0.0) || speed > 100.0) {
        *error = "the speed must be above 0 and at most 100";
        return false;
    }
    if (!install(error)) return false;
    const LONGLONG real = realCounter();
    const LONGLONG fake = fakeCounterAt(real);
    g_sequence.fetch_add(1, std::memory_order_acq_rel);  // odd: readers wait
    g_fake0.store(fake, std::memory_order_relaxed);
    g_real0.store(real, std::memory_order_relaxed);
    g_speed.store(speed, std::memory_order_relaxed);
    g_sequence.fetch_add(1, std::memory_order_release);
    return true;
}

std::string status() {
    std::string hooks;
    for (const auto& p : g_patches) {
        if (hooks.find(p.name) == std::string::npos) hooks += (hooks.empty() ? "" : ",") + p.name;
    }
    double ahead = 0;
    if (g_installed) {
        const LONGLONG real = realCounter();
        ahead = static_cast<double>(fakeCounterAt(real) - real) * 1000.0 / static_cast<double>(g_frequency);
    }
    char text[512];
    std::snprintf(text, sizeof(text), "speed %g ahead_ms %.1f hooks %s skipped %s", g_installed ? g_speed.load() : 1.0,
                  ahead, hooks.empty() ? "none" : hooks.c_str(), g_skipped.empty() ? "none" : g_skipped.c_str());
    return text;
}

bool installed() {
    return g_installed;
}

bool remove(HMODULE helper, std::string* error) {
    if (!g_installed) return true;
    auto ranges = patchRanges();
    // Nobody may be in the helper's own code either, or about to return into it.
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(helper);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<BYTE*>(helper) + dos->e_lfanew);
    ranges.emplace_back(reinterpret_cast<std::uintptr_t>(helper), nt->OptionalHeader.SizeOfImage);
    const bool done = whilePaused(ranges, true, [] {
        for (const auto& p : g_patches) write(p.target, p.original);
    });
    if (!done) {
        *error = "the game's threads kept running through the helper; try again";
        return false;
    }
    g_patches.clear();
    g_installed = false;
    return true;
}

}  // namespace speedhack
