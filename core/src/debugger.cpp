#include "mmod/core/debugger.hpp"

#include <windows.h>

#include <algorithm>
#include <future>
#include <system_error>

#include "mmod/core/disasm.hpp"

namespace mmod {
namespace {

constexpr DWORD64 kDr7Slot0Mask = 0x000F0003;  // L0/G0 enable bits + RW0/LEN0 fields
constexpr DWORD kResumeFlag = 0x10000;         // EFLAGS.RF: don't re-trigger an execute breakpoint
#ifndef STATUS_WX86_SINGLE_STEP
constexpr DWORD STATUS_WX86_SINGLE_STEP = 0x4000001E;
#endif

DWORD64 dr7_bits(WatchKind kind, std::size_t size) {
    DWORD64 rw = 0;   // 00 execute
    DWORD64 len = 0;  // 00 one byte
    if (kind == WatchKind::Writes) rw = 1;    // 01 write
    if (kind == WatchKind::Accesses) rw = 3;  // 11 read or write
    if (kind != WatchKind::Executes) {
        switch (size) {
            case 2: len = 1; break;
            case 8: len = 2; break;
            case 4: len = 3; break;
            default: len = 0; break;
        }
    }
    return 1 | (rw << 16) | (len << 18);  // L0 = local enable for DR0
}

std::string message_for(DWORD error) {
    return std::system_category().message(static_cast<int>(error));
}

}  // namespace

std::string_view to_string(WatchKind kind) noexcept {
    switch (kind) {
        case WatchKind::Writes: return "writes";
        case WatchKind::Accesses: return "accesses";
        case WatchKind::Executes: return "executes";
    }
    return "writes";
}

std::unique_ptr<AccessWatcher> AccessWatcher::start(std::uint32_t pid, Address address, std::size_t size,
                                                    WatchKind kind, std::string* error, HitAnnotator annotate) {
    std::unique_ptr<AccessWatcher> w(new AccessWatcher());
    try {
        w->process_ = Process::open(pid);
    } catch (const std::system_error& e) {
        *error = e.what();
        return nullptr;
    }
    {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        USHORT machine = 0;
        USHORT native = 0;
        const bool wow64 = h && IsWow64Process2(h, &machine, &native) && machine != IMAGE_FILE_MACHINE_UNKNOWN;
        if (h) CloseHandle(h);
        if (wow64) {
            *error = "Watching 32-bit games isn't supported yet.";
            return nullptr;
        }
    }
    if (size != 1 && size != 2 && size != 4 && size != 8) size = 4;
    if (kind == WatchKind::Executes || address % size != 0) size = 1;  // hardware needs aligned ranges
    w->modules_ = ModuleMap(w->process_.modules());
    w->annotate_ = std::move(annotate);
    w->address_ = address;
    w->size_ = size;
    w->kind_ = kind;

    // The debugger must be attached, waited on and detached by one thread: the debug loop.
    std::promise<std::string> attached;
    auto result = attached.get_future();
    AccessWatcher* self = w.get();
    w->thread_ = std::thread([self, pid, &attached] {
        if (!DebugActiveProcess(pid)) {
            const DWORD e = GetLastError();
            attached.set_value(e == ERROR_INVALID_PARAMETER || e == ERROR_ACCESS_DENIED
                                   ? "Couldn't attach as a debugger (another debugger may already be attached, "
                                     "or the game blocks it): " + message_for(e)
                                   : "Couldn't attach as a debugger: " + message_for(e));
            return;
        }
        DebugSetProcessKillOnExit(FALSE);  // never take the game down with MMOD
        self->running_ = true;
        attached.set_value({});
        self->loop(pid);
    });
    const std::string problem = result.get();
    if (!problem.empty()) {
        w->thread_.join();
        *error = problem;
        return nullptr;
    }
    return w;
}

AccessWatcher::~AccessWatcher() {
    stop();
}

void AccessWatcher::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

std::string AccessWatcher::problem() const {
    std::lock_guard lock(mutex_);
    return problem_;
}

std::vector<AccessHit> AccessWatcher::hits() const {
    std::vector<AccessHit> out;
    {
        std::lock_guard lock(mutex_);
        out.reserve(hits_.size());
        for (const auto& [address, hit] : hits_) out.push_back(hit);
    }
    for (auto& hit : out) {
        std::sort(hit.callers.begin(), hit.callers.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::sort(hit.notes.begin(), hit.notes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    }
    std::sort(out.begin(), out.end(), [](const AccessHit& a, const AccessHit& b) {
        return a.count != b.count ? a.count > b.count : a.instruction < b.instruction;
    });
    return out;
}

void AccessWatcher::arm(void* thread) const {
    alignas(16) CONTEXT context{};
    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &context)) return;
    context.Dr0 = address_;
    context.Dr7 = (context.Dr7 & ~kDr7Slot0Mask) | dr7_bits(kind_, size_);
    SetThreadContext(thread, &context);
}

void AccessWatcher::disarm(void* thread) const {
    alignas(16) CONTEXT context{};
    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &context)) return;
    context.Dr0 = 0;
    context.Dr7 &= ~kDr7Slot0Mask;
    context.Dr6 = 0;
    SetThreadContext(thread, &context);
}

void AccessWatcher::record(void* thread) {
    alignas(16) CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &context)) return;
    if (!(context.Dr6 & 1)) return;  // not our breakpoint

    // Data breakpoints stop after the instruction ran (RIP is the next one); execute breakpoints
    // stop before it runs.
    std::optional<Instruction> instruction;
    if (kind_ == WatchKind::Executes) {
        auto decoded = disassemble(process_, context.Rip, 1);
        if (!decoded.empty()) instruction = decoded.front();
    } else {
        instruction = instruction_before(process_, context.Rip);
    }
    const Address at = instruction ? instruction->address : context.Rip;
    // Where it was called from (read while the thread is paused, so the stack is stable).
    bool first = false;
    {
        std::lock_guard lock(mutex_);
        first = !hits_.contains(at);
    }
    const auto stack = probable_callers(process_, modules_, context.Rsp, first ? 8 : 1, first ? 4096 : 1024);
    const std::string note = annotate_ ? annotate_(process_, context.Rsp) : std::string();
    {
        std::lock_guard lock(mutex_);
        auto [it, added] = hits_.try_emplace(at);
        AccessHit& hit = it->second;
        if (added) {
            hit.instruction = at;
            hit.text = instruction ? instruction->text : "(couldn't decode)";
            hit.registers = {context.Rax, context.Rbx, context.Rcx, context.Rdx, context.Rsi, context.Rdi,
                             context.Rbp, context.Rsp, context.R8,  context.R9,  context.R10, context.R11,
                             context.R12, context.R13, context.R14, context.R15, context.Rip};
            hit.stack = stack;
        }
        ++hit.count;
        if (!note.empty()) {
            auto n = std::find_if(hit.notes.begin(), hit.notes.end(), [&](const auto& x) { return x.first == note; });
            if (n != hit.notes.end()) {
                ++n->second;
            } else if (hit.notes.size() < 32) {
                hit.notes.emplace_back(note, 1);
            }
        }
        if (!stack.empty()) {
            auto caller = std::find_if(hit.callers.begin(), hit.callers.end(),
                                       [&](const auto& c) { return c.first == stack.front(); });
            if (caller != hit.callers.end()) {
                ++caller->second;
            } else if (hit.callers.size() < 32) {
                hit.callers.emplace_back(stack.front(), 1);
            }
        }
    }
    ++total_;

    // Too frequent: each hit stalls a game thread, so stop before the game slows to a crawl.
    const auto now = static_cast<std::uint64_t>(GetTickCount64());
    if (now - window_start_ms_ >= 1000) {
        window_start_ms_ = now;
        window_hits_ = 0;
    }
    if (++window_hits_ > kMaxHitsPerSecond && !stop_) {
        stop_ = true;
        std::lock_guard lock(mutex_);
        problem_ = "Stopped early: this is touched more than " + std::to_string(kMaxHitsPerSecond) +
                   " times a second, and watching it was slowing the game down. The results so far are kept.";
    }

    context.ContextFlags = CONTEXT_DEBUG_REGISTERS | CONTEXT_CONTROL;
    context.Dr6 = 0;
    if (kind_ == WatchKind::Executes) context.EFlags |= kResumeFlag;
    SetThreadContext(thread, &context);
}

void AccessWatcher::loop(std::uint32_t pid) {
    bool attach_breakpoint_seen = false;
    bool exited = false;
    while (!exited) {
        DEBUG_EVENT event{};
        if (!WaitForDebugEvent(&event, 100)) {
            if (stop_) break;
            continue;
        }
        DWORD status = DBG_CONTINUE;
        switch (event.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT:
                if (event.u.CreateProcessInfo.hFile) CloseHandle(event.u.CreateProcessInfo.hFile);
                threads_[event.dwThreadId] = event.u.CreateProcessInfo.hThread;
                arm(event.u.CreateProcessInfo.hThread);  // the thread is paused during the event
                break;
            case CREATE_THREAD_DEBUG_EVENT:  // also sent for every existing thread on attach
                threads_[event.dwThreadId] = event.u.CreateThread.hThread;
                arm(event.u.CreateThread.hThread);
                break;
            case EXIT_THREAD_DEBUG_EVENT:
                threads_.erase(event.dwThreadId);
                break;
            case LOAD_DLL_DEBUG_EVENT:
                if (event.u.LoadDll.hFile) CloseHandle(event.u.LoadDll.hFile);
                break;
            case EXIT_PROCESS_DEBUG_EVENT: {
                exited = true;
                std::lock_guard lock(mutex_);
                problem_ = "The game exited.";
                break;
            }
            case EXCEPTION_DEBUG_EVENT: {
                const DWORD code = event.u.Exception.ExceptionRecord.ExceptionCode;
                if (code == EXCEPTION_BREAKPOINT && !attach_breakpoint_seen) {
                    attach_breakpoint_seen = true;  // Windows' own breakpoint when a debugger attaches
                } else if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) {
                    auto it = threads_.find(event.dwThreadId);
                    alignas(16) CONTEXT context{};
                    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (it != threads_.end() && GetThreadContext(it->second, &context) && (context.Dr6 & 1)) {
                        record(it->second);
                    } else {
                        status = DBG_EXCEPTION_NOT_HANDLED;  // the game's own single-step
                    }
                } else {
                    status = DBG_EXCEPTION_NOT_HANDLED;  // the game's own exceptions: let it handle them
                }
                break;
            }
            default:
                break;
        }
        ContinueDebugEvent(event.dwProcessId, event.dwThreadId, status);
        if (stop_ && !exited) break;
    }

    if (!exited) {
        // Remove the breakpoint from every thread before letting go, or the game would get
        // single-step exceptions with nobody to handle them.
        for (const auto& [tid, handle] : threads_) {
            if (SuspendThread(handle) == static_cast<DWORD>(-1)) continue;
            disarm(handle);
            ResumeThread(handle);
        }
        // A breakpoint may have fired just before disarming; its event is queued. Handle anything
        // queued (ours: swallow; the game's: pass back) before detaching.
        DEBUG_EVENT event{};
        while (WaitForDebugEvent(&event, 50)) {
            DWORD status = DBG_CONTINUE;
            if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile) CloseHandle(event.u.LoadDll.hFile);
            if (event.dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT) disarm(event.u.CreateThread.hThread);
            if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
                const DWORD code = event.u.Exception.ExceptionRecord.ExceptionCode;
                if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) {
                    // Raised by our breakpoint before it was removed. Its DR6 flag was cleared by
                    // disarm(), so it can't be checked any more; it must not reach the game, which
                    // has no handler for it and would crash.
                    status = DBG_CONTINUE;
                    if (kind_ == WatchKind::Executes) {
                        auto it = threads_.find(event.dwThreadId);
                        alignas(16) CONTEXT context{};
                        context.ContextFlags = CONTEXT_CONTROL;
                        if (it != threads_.end() && GetThreadContext(it->second, &context)) {
                            context.EFlags |= kResumeFlag;
                            SetThreadContext(it->second, &context);
                        }
                    }
                } else if (code != EXCEPTION_BREAKPOINT || attach_breakpoint_seen) {
                    status = DBG_EXCEPTION_NOT_HANDLED;  // the game's own exceptions
                }
            }
            ContinueDebugEvent(event.dwProcessId, event.dwThreadId, status);
            if (event.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) break;
        }
        if (!DebugActiveProcessStop(pid)) {
            std::lock_guard lock(mutex_);
            problem_ = "Couldn't detach: " + message_for(GetLastError());
        }
    }
    threads_.clear();
    running_ = false;
}

}  // namespace mmod
