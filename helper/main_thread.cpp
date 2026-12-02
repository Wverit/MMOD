// See main_thread.hpp. Compiled with /EHa: a crash inside a job is caught on the game's thread
// instead of taking the game down.

#include "main_thread.hpp"

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace main_thread {
namespace {

// What run() hands to the game's thread. Shared by the caller and the hook: whichever lets go
// last frees it (a message that timed out can still be delivered later).
struct Pending {
    Job job = nullptr;
    void* context = nullptr;
    std::atomic<int> state{0};  // 0 waiting, 1 running, 2 done, 3 dropped (the caller gave up)
    std::atomic<int> references{2};
    HANDLE done = nullptr;
};

constexpr WPARAM kMagic = 0x4D4D4F44;  // "MMOD"

std::mutex g_lock;  // the hook and the set of pending jobs
HHOOK g_hook = nullptr;
DWORD g_thread = 0;
UINT g_message = 0;
std::unordered_set<Pending*> g_pending;  // only these are ever run (anyone can send a message)
std::atomic<int> g_running{0};

void release(Pending* p) {
    if (p->references.fetch_sub(1) == 1) {
        CloseHandle(p->done);
        delete p;
    }
}

LRESULT CALLBACK hookProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (message->message == g_message && message->wParam == kMagic) {
            auto* p = reinterpret_cast<Pending*>(message->lParam);
            bool ours = false;
            {
                std::lock_guard lock(g_lock);
                ours = g_pending.erase(p) != 0;
            }
            if (ours) {
                int waiting = 0;
                if (p->state.compare_exchange_strong(waiting, 1)) {
                    ++g_running;
                    try {
                        p->job(p->context);
                    } catch (...) {
                        // The job reports its own problems; this only keeps the game alive.
                    }
                    --g_running;
                    p->state = 2;
                    SetEvent(p->done);
                }
                release(p);
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

struct Search {
    DWORD pid = 0;
    HWND best = nullptr;
    long long area = -1;
};

BOOL CALLBACK consider(HWND window, LPARAM param) {
    auto* s = reinterpret_cast<Search*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != s->pid || GetWindow(window, GW_OWNER) || !IsWindowVisible(window)) return TRUE;
    // A text console the game opened (its log) belongs to Windows' console host, not to one of the
    // game's threads: messages sent to it never reach the game.
    wchar_t cls[64] = {};
    GetClassNameW(window, cls, 64);
    if (lstrcmpW(cls, L"ConsoleWindowClass") == 0) return TRUE;
    // A minimized window counts at its normal size (the game keeps handling its messages).
    RECT r{};
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (IsIconic(window) && GetWindowPlacement(window, &placement)) {
        r = placement.rcNormalPosition;
    } else {
        GetWindowRect(window, &r);
    }
    const long long area = static_cast<long long>(r.right - r.left) * (r.bottom - r.top);
    if (area > s->area) {
        s->area = area;
        s->best = window;
    }
    return TRUE;
}

// The game's main window: its biggest visible top-level window.
HWND gameWindow() {
    Search s;
    s.pid = GetCurrentProcessId();
    EnumWindows(&consider, reinterpret_cast<LPARAM>(&s));
    return s.best;
}

// A hook belongs to the thread that set it and goes when that thread ends, so it isn't set by
// whichever pipe thread asked first: this thread of the helper's own sets it, keeps it, and takes
// it out again (remove()).
HANDLE g_keeper = nullptr;
HANDLE g_ask = nullptr;     // signalled: look at g_want (or g_quit)
HANDLE g_answer = nullptr;  // signalled: done
DWORD g_want = 0;           // the thread to hook (under g_lock)
bool g_quit = false;

DWORD WINAPI keep(void*) {
    for (;;) {
        WaitForSingleObject(g_ask, INFINITE);
        {
            std::lock_guard lock(g_lock);
            if (g_hook && (g_quit || g_thread != g_want)) {
                UnhookWindowsHookEx(g_hook);
                g_hook = nullptr;
                g_thread = 0;
            }
            if (!g_quit && !g_hook && g_want) {
                // No module: the hooked thread is in this process, and naming the DLL would make
                // Windows hold on to it (it couldn't leave the game when asked to).
                g_hook = SetWindowsHookExW(WH_CALLWNDPROC, &hookProc, nullptr, g_want);
                if (g_hook) g_thread = g_want;
            }
        }
        SetEvent(g_answer);
        if (g_quit) return 0;
    }
}

// Has the keeper hook `owner` (if it hasn't already). Not under g_lock.
bool hook(DWORD owner) {
    {
        std::lock_guard lock(g_lock);
        if (g_hook && g_thread == owner) return true;
        if (!g_keeper) {
            g_ask = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            g_answer = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            g_quit = false;
            g_keeper = g_ask && g_answer ? CreateThread(nullptr, 0, &keep, nullptr, 0, nullptr) : nullptr;
            if (!g_keeper) return false;
        }
        g_want = owner;
    }
    static std::mutex asking;  // one question at a time
    std::lock_guard one(asking);
    SetEvent(g_ask);
    WaitForSingleObject(g_answer, 5000);
    std::lock_guard lock(g_lock);
    return g_hook && g_thread == owner;
}

}  // namespace

DWORD thread() {
    HWND window = gameWindow();
    return window ? GetWindowThreadProcessId(window, nullptr) : 0;
}

bool run(Job job, void* context, DWORD timeout_ms, std::string* error) {
    HWND window = gameWindow();
    if (!window) {
        *error = "the game has no window yet";
        return false;
    }
    const DWORD owner = GetWindowThreadProcessId(window, nullptr);
    if (owner == GetCurrentThreadId()) {
        *error = "can't wait for the game's own thread from that thread";
        return false;
    }
    auto* p = new Pending;
    p->job = job;
    p->context = context;
    p->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const bool hooked = hook(owner);  // (again if the game made a new window on another thread)
    {
        std::lock_guard lock(g_lock);
        if (!g_message) g_message = RegisterWindowMessageW(L"MMOD-Helper-RunOnMainThread");
        if (!hooked || !g_message || !p->done) {
            *error = "couldn't reach the game's main thread";
            if (p->done) CloseHandle(p->done);
            delete p;
            return false;
        }
        g_pending.insert(p);
    }
    // No lock held while the game's thread works: it takes g_lock itself.
    DWORD_PTR result = 0;
    SendMessageTimeoutW(window, g_message, kMagic, reinterpret_cast<LPARAM>(p), SMTO_NORMAL, timeout_ms, &result);
    int waiting = 0;
    bool ran = true;
    if (p->state.compare_exchange_strong(waiting, 3)) {
        ran = false;  // never started: dropped, so it won't run later either
    } else {
        // Started: wait for it to finish, however long (`context` is in use until then).
        WaitForSingleObject(p->done, INFINITE);
    }
    if (!ran) {
        std::lock_guard lock(g_lock);
        if (g_pending.erase(p)) release(p);  // the hook will never see it now
        *error = "the game didn't get to it in time (is it loading or paused in a menu?)";
        release(p);
        return false;
    }
    release(p);
    return true;
}

void remove() {
    HANDLE keeper = nullptr;
    {
        std::lock_guard lock(g_lock);
        keeper = g_keeper;
        g_quit = true;
    }
    if (keeper) {
        SetEvent(g_ask);
        WaitForSingleObject(keeper, 5000);  // it takes the hook out and ends
        CloseHandle(keeper);
    }
    std::lock_guard lock(g_lock);
    g_keeper = nullptr;
    if (g_ask) CloseHandle(g_ask);
    if (g_answer) CloseHandle(g_answer);
    g_ask = g_answer = nullptr;
    for (Pending* p : g_pending) {
        int waiting = 0;
        p->state.compare_exchange_strong(waiting, 3);
        release(p);  // the hook's reference: it's gone
    }
    g_pending.clear();
    for (int i = 0; i < 500 && g_running > 0; ++i) Sleep(10);
}

}  // namespace main_thread
