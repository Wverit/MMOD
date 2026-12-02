#include "mmod/core/stepper.hpp"

#include <windows.h>

#include <future>
#include <system_error>

#include "debug_context.hpp"
#include "mmod/core/disasm.hpp"

namespace mmod {
using namespace debug;

namespace {

constexpr DWORD64 kSlot0Mask = 0x000F0003;  // DR0: L0/G0 + RW0/LEN0
constexpr DWORD64 kSlot0Execute = 0x1;      // L0, execute, one byte
constexpr DWORD64 kSlot1Mask = 0x00F0000C;  // DR1: L1/G1 + RW1/LEN1
constexpr DWORD64 kSlot1Execute = 0x4;      // L1, execute, one byte
constexpr DWORD64 kDr6Slot0 = 0x1;
constexpr DWORD64 kDr6Slot1 = 0x2;
constexpr DWORD64 kDr6SingleStep = 0x4000;  // BS: a trap-flag step finished

std::string message_for(DWORD error) {
    return std::system_category().message(static_cast<int>(error));
}

}  // namespace

std::unique_ptr<CodeStepper> CodeStepper::start(std::uint32_t pid, Address breakpoint, std::string* error) {
    std::unique_ptr<CodeStepper> s(new CodeStepper());
    try {
        s->process_ = Process::open(pid);
    } catch (const std::system_error& e) {
        *error = e.what();
        return nullptr;
    }
    {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        USHORT machine = 0;
        USHORT native = 0;
        s->wow64_ = h && IsWow64Process2(h, &machine, &native) && machine != IMAGE_FILE_MACHINE_UNKNOWN;
        if (h) CloseHandle(h);
    }
    s->breakpoint_ = breakpoint;

    // The debugger must be attached, waited on and detached by one thread: the debug loop.
    std::promise<std::string> attached;
    auto result = attached.get_future();
    CodeStepper* self = s.get();
    s->thread_ = std::thread([self, pid, &attached] {
        if (!DebugActiveProcess(pid)) {
            const DWORD e = GetLastError();
            attached.set_value("Couldn't attach as a debugger (another debugger, or \"what writes to this address\", may "
                               "already be attached): " + message_for(e));
            return;
        }
        DebugSetProcessKillOnExit(FALSE);  // never take the game down with MMOD
        self->running_ = true;
        attached.set_value({});
        self->loop(pid);
    });
    const std::string problem = result.get();
    if (!problem.empty()) {
        s->thread_.join();
        *error = problem;
        return nullptr;
    }
    return s;
}

CodeStepper::~CodeStepper() {
    stop();
}

void CodeStepper::stop() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

StepperState CodeStepper::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

std::string CodeStepper::problem() const {
    std::lock_guard lock(mutex_);
    return problem_;
}

void CodeStepper::step_into() {
    {
        std::lock_guard lock(mutex_);
        if (!state_.paused) return;
        command_ = Command::Into;
    }
    wake_.notify_all();
}

void CodeStepper::step_over() {
    {
        std::lock_guard lock(mutex_);
        if (!state_.paused) return;
        command_ = Command::Over;
    }
    wake_.notify_all();
}

void CodeStepper::run() {
    {
        std::lock_guard lock(mutex_);
        if (!state_.paused) return;
        command_ = Command::Run;
    }
    wake_.notify_all();
}

void CodeStepper::set_breakpoint(Address address) {
    breakpoint_ = address;
    breakpointMoved_ = true;  // applied by the debug loop (while paused: when it carries on)
}

void CodeStepper::armAll(bool on) {
    // Only from the debug loop, with every thread stopped (inside a debug event) or suspended here.
    for (const auto& [tid, handle] : threads_) {
        Context context{wow64_};
        if (!context.get(handle, false)) continue;
        DWORD64 dr7 = context.dr7() & ~kSlot0Mask;
        if (on) {
            context.setDr0(breakpoint_);
            dr7 |= kSlot0Execute;
        } else {
            context.setDr0(0);
            dr7 &= ~kSlot1Mask;
            context.setDr1(0);
            context.setFlags(context.flags() & ~kTrapFlag);
            context.setDr6(0);
        }
        context.setDr7(dr7);
        context.set(handle);
    }
}

void CodeStepper::pause(void* thread, std::uint32_t tid, const char* why) {
    Context context{wow64_};
    if (!context.get(thread, true)) return;
    // Whatever stopped it is done with: the step-over breakpoint and the trap flag.
    context.setDr6(0);
    context.setDr1(0);
    context.setDr7(context.dr7() & ~kSlot1Mask);
    context.setFlags(context.flags() & ~kTrapFlag);
    pending_.erase(tid);

    Command command = Command::None;
    {
        std::unique_lock lock(mutex_);
        state_.paused = true;
        state_.thread = tid;
        state_.ip = context.ip();
        state_.registers = context.registers();
        state_.flags = context.flags();
        state_.why = why;
        ++state_.pauses;
        command_ = Command::None;
        wake_.wait(lock, [this] { return command_ != Command::None || stop_; });
        command = stop_ ? Command::Run : command_;
        command_ = Command::None;
        state_.paused = false;
    }
    if (command == Command::Over) {
        // A call: let it run to the instruction after it (a breakpoint on this thread only).
        const auto decoded = disassemble(process_, context.ip(), 1);
        if (!decoded.empty() && decoded.front().text.rfind("call", 0) == 0) {
            context.setDr1(context.ip() + decoded.front().length);
            context.setDr7((context.dr7() & ~kSlot1Mask) | kSlot1Execute);
            pending_[tid] = 'o';
        } else {
            command = Command::Into;
        }
    }
    if (command == Command::Into && !stop_) {
        context.setFlags(context.flags() | kTrapFlag);
        pending_[tid] = 't';
    }
    context.resumeFlag();  // don't stop on the breakpoint at this same instruction again
    context.set(thread);
    if (breakpointMoved_.exchange(false)) armAll(true);  // every thread is stopped right now
}

void CodeStepper::loop(std::uint32_t pid) {
    bool attachBreakpointSeen = false;
    bool exited = false;
    while (!exited) {
        DEBUG_EVENT event{};
        if (!WaitForDebugEvent(&event, 100)) {
            if (stop_) break;
            if (breakpointMoved_.exchange(false)) {
                for (const auto& [tid, handle] : threads_) SuspendThread(handle);
                armAll(true);
                for (const auto& [tid, handle] : threads_) ResumeThread(handle);
            }
            continue;
        }
        DWORD status = DBG_CONTINUE;
        switch (event.dwDebugEventCode) {
            case CREATE_PROCESS_DEBUG_EVENT:
                if (event.u.CreateProcessInfo.hFile) CloseHandle(event.u.CreateProcessInfo.hFile);
                threads_[event.dwThreadId] = event.u.CreateProcessInfo.hThread;
                armAll(true);
                break;
            case CREATE_THREAD_DEBUG_EVENT:  // also sent for every existing thread on attach
                threads_[event.dwThreadId] = event.u.CreateThread.hThread;
                armAll(true);
                break;
            case EXIT_THREAD_DEBUG_EVENT:
                threads_.erase(event.dwThreadId);
                pending_.erase(event.dwThreadId);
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
                if ((code == EXCEPTION_BREAKPOINT || code == STATUS_WX86_BREAKPOINT) && !attachBreakpointSeen) {
                    attachBreakpointSeen = true;  // Windows' own breakpoint when a debugger attaches
                } else if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) {
                    const auto it = threads_.find(event.dwThreadId);
                    Context context{wow64_};
                    const bool known = it != threads_.end() && context.get(it->second, false);
                    const DWORD64 dr6 = known ? context.dr6() : 0;
                    const auto step = pending_.find(event.dwThreadId);
                    if (known && (dr6 & kDr6Slot0)) {
                        pause(it->second, event.dwThreadId, "breakpoint");
                    } else if (known && step != pending_.end() &&
                               ((dr6 & kDr6Slot1) || (step->second == 't' && (dr6 & kDr6SingleStep)))) {
                        pause(it->second, event.dwThreadId, "step");
                    } else if (known && (dr6 & kDr6Slot1)) {
                        // The step-over breakpoint of a step that's no longer wanted: ours, never the game's.
                        context.setDr6(0);
                        context.setDr1(0);
                        context.setDr7(context.dr7() & ~kSlot1Mask);
                        context.set(it->second);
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
        // Take every breakpoint and step out before letting go, or the game would get exceptions
        // with nobody to handle them.
        for (const auto& [tid, handle] : threads_) SuspendThread(handle);
        armAll(false);
        for (const auto& [tid, handle] : threads_) ResumeThread(handle);
        DEBUG_EVENT event{};
        while (WaitForDebugEvent(&event, 50)) {
            DWORD status = DBG_CONTINUE;
            if (event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT && event.u.LoadDll.hFile) CloseHandle(event.u.LoadDll.hFile);
            if (event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT && event.u.CreateProcessInfo.hFile) {
                CloseHandle(event.u.CreateProcessInfo.hFile);
            }
            if (event.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
                const DWORD code = event.u.Exception.ExceptionRecord.ExceptionCode;
                if (code == EXCEPTION_SINGLE_STEP || code == STATUS_WX86_SINGLE_STEP) {
                    // Raised by a breakpoint or step of ours before they were removed: it must not
                    // reach the game, which has no handler for it.
                    const auto it = threads_.find(event.dwThreadId);
                    Context context{wow64_};
                    if (it != threads_.end() && context.get(it->second, false)) {
                        context.resumeFlag();
                        context.set(it->second);
                    }
                } else if (code != EXCEPTION_BREAKPOINT || attachBreakpointSeen) {
                    status = DBG_EXCEPTION_NOT_HANDLED;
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
    {
        std::lock_guard lock(mutex_);
        state_.paused = false;
    }
    running_ = false;
}

}  // namespace mmod
