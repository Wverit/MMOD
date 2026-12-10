// MMOD test target: a tiny console "game" whose values you can change with the keyboard.
// Use it to practise scans in MMOD: note a value, change it here, then scan for the new value.
// It also contains a small fake Unreal Engine layout (see fake_unreal.cpp) for the Unreal
// browser and pointer features.

#include <windows.h>
#include <conio.h>

#include <timeapi.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include <cstring>
#include <string>

// The fake Unreal and Godot games are 64-bit only (as those engines' games are); the 32-bit build
// (for 32-bit games' tests) leaves them out.
#ifdef _WIN64
#define MMOD_FAKE_ENGINES 1
#include "fake_godot.hpp"
#include "fake_unreal.hpp"
#endif

namespace {

struct Player {
    std::int32_t health = 100;
    float stamina = 75.5f;
    double gold = 1234.5;
    std::int64_t xp = 9'000'000'000;
    char name[32] = "MMOD_TEST_PLAYER";
};

// Heap-allocated like a real game object, so its address changes on every run.
Player* g_player = new Player;

// Hunger drains on its own, from game code on a timer: a known instruction for MMOD's
// "what writes to this address" and "disable instruction" features (and their tests).
struct Survival {
    volatile std::int32_t hunger = 1'000'000;
};
Survival* g_survival = new Survival;

__declspec(noinline) void drain_hunger(Survival* survival) {
    survival->hunger = survival->hunger - 1;
}

void start_hunger_thread() {
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        for (;;) {
            drain_hunger(g_survival);
            Sleep(20);
        }
    }, nullptr, 0, nullptr);
}

// A tiny stand-in for Unreal's Blueprint interpreter: it keeps an FFrame on the stack for the
// function it runs ({vtable, flags, UFunction* Node, UObject* Object, ...}) and changes Thirst
// through a separate helper, like the real one does through memcpy.
struct FakeFrame {
    void* vtable;
    std::uint64_t flags;
    void* node;
    void* object;
    void* code;
    void* locals;
};

__declspec(noinline) void script_write_double(volatile double* to, double value) {
    *to = value;
}

__declspec(noinline) void run_script_function(FakeFrame* frame, volatile double* thirst) {
    // The frame's address escapes here, so it really is on this thread's stack.
    if (frame->node) script_write_double(thirst, *thirst - 0.25);
}

#ifdef MMOD_FAKE_ENGINES
void start_blueprint_thread() {
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        const FakeUnreal& ue = build_fake_unreal();
        for (;;) {
            FakeFrame frame{nullptr, 0, ue.update_thirst, ue.survival, nullptr, nullptr};
            run_script_function(&frame, ue.thirst);
            Sleep(20);
        }
    }, nullptr, 0, nullptr);
}
#endif

// Game time as measured by each Windows clock games use, in seconds since the program started,
// updated 100 times a second: the speedhack's practice values. At normal speed they all keep
// pace with real time; sped up, they run faster.
struct Clocks {
    volatile double performance_counter = 0;  // QueryPerformanceCounter (most games)
    volatile double tick_count = 0;           // GetTickCount64
    volatile double time_get_time = 0;        // timeGetTime (winmm)
    volatile double system_time = 0;          // GetSystemTimePreciseAsFileTime (wall clock)
};
Clocks* g_clocks = new Clocks;

double fileTimeSeconds() {
    FILETIME ft{};
    GetSystemTimePreciseAsFileTime(&ft);
    return static_cast<double>((static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 1e7;
}

void start_clock_thread() {
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        LARGE_INTEGER frequency{};
        LARGE_INTEGER counter0{};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&counter0);
        const ULONGLONG tick0 = GetTickCount64();
        const DWORD time0 = timeGetTime();
        const double system0 = fileTimeSeconds();
        for (;;) {
            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);
            g_clocks->performance_counter =
                static_cast<double>(counter.QuadPart - counter0.QuadPart) / static_cast<double>(frequency.QuadPart);
            g_clocks->tick_count = static_cast<double>(GetTickCount64() - tick0) / 1000.0;
            g_clocks->time_get_time = static_cast<double>(timeGetTime() - time0) / 1000.0;
            g_clocks->system_time = fileTimeSeconds() - system0;
            Sleep(10);
        }
    }, nullptr, 0, nullptr);
}

// With --mono or --il2cpp: a fake Unity game's C# runtime (tools/fake_mono, tools/fake_il2cpp),
// its "game" running a frame every 20 ms, for MMOD's Unity tests.
void* g_monoPlayer = nullptr;
void* g_monoManager = nullptr;

void start_fake_mono(bool il2cpp) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path);
    dir = dir.substr(0, dir.find_last_of(L'\\') + 1);
    HMODULE mono = LoadLibraryW((dir + (il2cpp ? L"fake_il2cpp\\GameAssembly.dll" : L"fake_mono\\mono-2.0-bdwgc.dll")).c_str());
    if (!mono) {
        std::printf("  (fake C# runtime not found)\n");
        return;
    }
    const std::string prefix = il2cpp ? "fake_il2cpp_" : "fake_mono_";
    auto symbol = [&](const char* name) { return reinterpret_cast<void*>(GetProcAddress(mono, (prefix + name).c_str())); };
    auto player = reinterpret_cast<void* (*)()>(symbol("player"));
    auto manager = reinterpret_cast<void* (*)()>(symbol("manager"));
    static auto frame = reinterpret_cast<void (*)()>(symbol("frame"));
    g_monoPlayer = player();
    g_monoManager = manager();
    // IL2CPP: the map's camera draws (MMOD_FAKE_NO_D3D: a game that draws with something else).
    if (auto d3d = reinterpret_cast<void (*)()>(symbol("start_d3d11")); d3d && !std::getenv("MMOD_FAKE_NO_D3D")) d3d();
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        for (;;) {
            frame();
            Sleep(20);
        }
    }, nullptr, 0, nullptr);
}

// A window of its own, handled on the main thread like a real game's, so
// MMOD can run the game's C# methods on its main thread (the helper reaches it through the window).
// It's off-screen: nothing to see.
void open_game_window() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MMODTestTargetGame";
    RegisterClassW(&wc);
    CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"Fake game window", WS_POPUP | WS_VISIBLE,
                    -32000, -32000, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
}

// Waits up to `ms`, handling the window's messages meanwhile (calls sent by MMOD's helper run here).
void wait_and_pump(DWORD ms) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, ms, QS_ALLINPUT);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void print() {
    const Player& p = *g_player;
    std::printf("\n  MMOD test target   PID %lu\n", GetCurrentProcessId());
    std::printf("  ------------------------------------------------------------\n");
    std::printf("  health  (int32)   %-14d  at 0x%p\n", p.health, static_cast<const void*>(&p.health));
    std::printf("  stamina (float)   %-14.2f  at 0x%p\n", p.stamina, static_cast<const void*>(&p.stamina));
    std::printf("  gold    (double)  %-14.2f  at 0x%p\n", p.gold, static_cast<const void*>(&p.gold));
    std::printf("  xp      (int64)   %-14lld  at 0x%p\n", p.xp, static_cast<const void*>(&p.xp));
    std::printf("  name    (text)    %-14s  at 0x%p\n", p.name, static_cast<const void*>(p.name));
#ifdef MMOD_FAKE_ENGINES
    const FakeUnreal& ue = build_fake_unreal();
    if (ue.last_console_command) {
        std::printf("  unreal console command at 0x%p  (what the fake ExecuteConsoleCommand last ran)\n",
                    static_cast<const void*>(ue.last_console_command));
    }
    std::printf("  unreal health (float) %-10.2f  at 0x%p  (BP_TestCharacter_C_0.Health)\n", *ue.health,
                static_cast<const void*>(ue.health));
#endif
    std::printf("  hunger  (int32)   %-14d  at 0x%p  (drained 50x/s by code at 0x%p)\n",
                static_cast<int>(g_survival->hunger), static_cast<const void*>(const_cast<std::int32_t*>(&g_survival->hunger)),
                reinterpret_cast<const void*>(&drain_hunger));
#ifdef MMOD_FAKE_ENGINES
    std::printf("  thirst  (double)  %-14.2f  at 0x%p  (changed by Blueprint BP_Survival_C.UpdateThirst)\n",
                *ue.thirst, static_cast<const void*>(ue.thirst));
#endif
    std::printf("  clocks  (4 doubles) at 0x%p  (QPC %.1f s, GetTickCount64 %.1f s, timeGetTime %.1f s, system %.1f s)\n",
                static_cast<const void*>(g_clocks), g_clocks->performance_counter, g_clocks->tick_count,
                g_clocks->time_get_time, g_clocks->system_time);
    if (g_monoPlayer) {
        std::printf("  mono player (Game.PlayerStats)  at 0x%p  health %.1f\n", g_monoPlayer,
                    static_cast<double>(*reinterpret_cast<float*>(static_cast<char*>(g_monoPlayer) + 2 * sizeof(void*))));
        std::printf("  mono manager (Game.GameManager) at 0x%p\n", g_monoManager);
    }
    std::printf("  ------------------------------------------------------------\n");
    std::printf("  [d] take 7 damage  [h] heal 5  [s] use 2.25 stamina  [g] +100 gold\n");
    std::printf("  [x] +1 xp  [u] unreal health -10  [r] show values  [q] quit\n");
    std::fflush(stdout);  // so a program reading our output (like MMOD's GUI test) sees it at once
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleTitleW(L"MMOD test target");
    const bool unity = argc > 1 && (std::strcmp(argv[1], "--mono") == 0 || std::strcmp(argv[1], "--il2cpp") == 0);
    if (argc > 1 && std::strcmp(argv[1], "--mono") == 0) start_fake_mono(false);
    if (argc > 1 && std::strcmp(argv[1], "--il2cpp") == 0) start_fake_mono(true);
    open_game_window();  // every mode: MMOD runs game-thread calls through it (Unity, Unreal)
#ifdef MMOD_FAKE_ENGINES
    if (argc > 1 && std::strcmp(argv[1], "--ue4") == 0) use_unreal4_layout();  // before anything builds it
    if (argc > 1 && std::strcmp(argv[1], "--ue4old") == 0) use_old_unreal4_layout();
    if (argc > 1 && std::strcmp(argv[1], "--ue57") == 0) use_unreal57_items();
    if (argc > 1 && std::strcmp(argv[1], "--godot") == 0) build_fake_godot();
    if (argc > 1 && std::strcmp(argv[1], "--d3d11") == 0) start_fake_d3d11();
    if (argc > 1 && std::strcmp(argv[1], "--d3d11two") == 0) start_fake_d3d11(true);
    if (argc > 1 && std::strcmp(argv[1], "--d3d12") == 0) start_fake_d3d12();
#endif
    start_hunger_thread();
    // --threads: three more threads run the same drain code (for the debugger's tests: steps on one
    // thread while others reach the breakpoint).
    if (argc > 1 && std::strcmp(argv[1], "--threads") == 0) {
        for (int i = 0; i < 3; ++i) start_hunger_thread();
    }
    start_clock_thread();
    print();
#ifdef MMOD_FAKE_ENGINES
    start_blueprint_thread();
#endif
    for (;;) {
        // Poll instead of blocking, so it idles quietly when started without a console.
        if (!_kbhit()) {
            wait_and_pump(20);
            continue;
        }
        Player& p = *g_player;
        switch (_getch()) {
            case 'd': p.health -= 7; break;
            case 'h': p.health += 5; break;
            case 's': p.stamina -= 2.25f; break;
            case 'g': p.gold += 100.0; break;
            case 'x': p.xp += 1; break;
#ifdef MMOD_FAKE_ENGINES
            case 'u': *build_fake_unreal().health -= 10.0f; break;
#endif
            case 'r': break;
            case 'q': return 0;
            default: continue;
        }
        print();
    }
}
