#pragma once

// Private to the debuggers (debugger.cpp, stepper.cpp): a game thread's registers through the
// same calls for 64-bit and 32-bit games.

#include <windows.h>

#include "mmod/core/debugger.hpp"

namespace mmod::debug {

constexpr DWORD kResumeFlag = 0x10000;  // EFLAGS.RF: don't re-trigger an execute breakpoint
constexpr DWORD kTrapFlag = 0x100;      // EFLAGS.TF: stop after the next instruction
#ifndef STATUS_WX86_SINGLE_STEP
constexpr DWORD STATUS_WX86_SINGLE_STEP = 0x4000001E;
#endif
#ifndef STATUS_WX86_BREAKPOINT
constexpr DWORD STATUS_WX86_BREAKPOINT = 0x4000001F;
#endif

// A thread's registers, the 64-bit ones or (32-bit games) the 32-bit ones, through the same calls.
struct Context {
    bool wow64 = false;
    alignas(16) CONTEXT native{};
    WOW64_CONTEXT x86{};

    bool get(HANDLE thread, bool full) {
        if (wow64) {
            x86.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS | (full ? WOW64_CONTEXT_FULL : WOW64_CONTEXT_CONTROL);
            return Wow64GetThreadContext(thread, &x86) != 0;
        }
        native.ContextFlags = CONTEXT_DEBUG_REGISTERS | (full ? CONTEXT_FULL : CONTEXT_CONTROL);
        return GetThreadContext(thread, &native) != 0;
    }
    bool set(HANDLE thread) {
        if (wow64) {
            x86.ContextFlags = WOW64_CONTEXT_DEBUG_REGISTERS | WOW64_CONTEXT_CONTROL;
            return Wow64SetThreadContext(thread, &x86) != 0;
        }
        native.ContextFlags = CONTEXT_DEBUG_REGISTERS | CONTEXT_CONTROL;
        return SetThreadContext(thread, &native) != 0;
    }
    DWORD64 dr6() const { return wow64 ? x86.Dr6 : native.Dr6; }
    DWORD64 dr7() const { return wow64 ? x86.Dr7 : native.Dr7; }
    void setDr0(DWORD64 v) { wow64 ? void(x86.Dr0 = static_cast<DWORD>(v)) : void(native.Dr0 = v); }
    void setDr6(DWORD64 v) { wow64 ? void(x86.Dr6 = static_cast<DWORD>(v)) : void(native.Dr6 = v); }
    void setDr7(DWORD64 v) { wow64 ? void(x86.Dr7 = static_cast<DWORD>(v)) : void(native.Dr7 = v); }
    void setDr1(DWORD64 v) { wow64 ? void(x86.Dr1 = static_cast<DWORD>(v)) : void(native.Dr1 = v); }
    DWORD flags() const { return wow64 ? x86.EFlags : native.EFlags; }
    void setFlags(DWORD v) { wow64 ? void(x86.EFlags = v) : void(native.EFlags = v); }
    void resumeFlag() { wow64 ? void(x86.EFlags |= kResumeFlag) : void(native.EFlags |= kResumeFlag); }
    Address ip() const { return wow64 ? x86.Eip : native.Rip; }
    Address sp() const { return wow64 ? x86.Esp : native.Rsp; }
    Registers registers() const {
        if (wow64) return {x86.Eax, x86.Ebx, x86.Ecx, x86.Edx, x86.Esi, x86.Edi, x86.Ebp, x86.Esp,
                           0, 0, 0, 0, 0, 0, 0, 0, x86.Eip};
        return {native.Rax, native.Rbx, native.Rcx, native.Rdx, native.Rsi, native.Rdi, native.Rbp, native.Rsp,
                native.R8, native.R9, native.R10, native.R11, native.R12, native.R13, native.R14, native.R15, native.Rip};
    }
};

}  // namespace mmod::debug
