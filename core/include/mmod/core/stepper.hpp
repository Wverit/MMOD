#pragma once

// Stepping through the game's code: a breakpoint pauses the game when a thread reaches an
// instruction, then the user steps one instruction at a time (into calls, or over them) or lets
// it run on to the breakpoint again. Uses CPU hardware breakpoints through the Windows debugging
// API, like AccessWatcher, so the game's code isn't changed. While paused, the whole game is
// paused. Stopping (or destroying the stepper) always lets the game carry on and detaches; it
// never closes the game.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include "mmod/core/debugger.hpp"
#include "mmod/core/process.hpp"

namespace mmod {

struct StepperState {
    bool paused = false;
    std::uint32_t thread = 0;  // the game thread that stopped
    Address ip = 0;            // the next instruction it will run
    Registers registers;
    std::uint32_t flags = 0;   // EFLAGS
    std::uint64_t pauses = 0;  // how many times it has stopped (to notice a new stop)
    std::string why;           // "breakpoint" or "step"
};

class CodeStepper {
public:
    // Attaches as a debugger and puts an execute breakpoint at `breakpoint` on every thread.
    // One debugger per game at a time (Windows allows only one).
    static std::unique_ptr<CodeStepper> start(std::uint32_t pid, Address breakpoint, std::string* error);
    ~CodeStepper();
    CodeStepper(const CodeStepper&) = delete;
    CodeStepper& operator=(const CodeStepper&) = delete;

    StepperState state() const;
    bool running() const noexcept { return running_; }  // false once stopped or the game exited
    std::string problem() const;  // why it stopped by itself, if it did
    Address breakpoint() const noexcept { return breakpoint_; }

    // While paused (ignored otherwise); each returns at once, and the game runs until the next stop.
    void step_into();  // run one instruction, going into calls
    void step_over();  // the same, but a call runs to its end
    void run();        // carry on until the breakpoint is reached again
    // Moves the breakpoint (paused or not).
    void set_breakpoint(Address address);

    // Removes the breakpoints, lets the game carry on and detaches. Safe to call twice.
    void stop();

private:
    enum class Command { None, Into, Over, Run };
    CodeStepper() = default;
    void loop(std::uint32_t pid);
    void pause(void* thread, std::uint32_t tid, const char* why);
    void armAll(bool on);

    Process process_;
    bool wow64_ = false;
    std::atomic<Address> breakpoint_{0};
    std::atomic<bool> breakpointMoved_{false};
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::unordered_map<std::uint32_t, void*> threads_;  // debug loop thread only
    // Steps under way, per thread (debug loop thread only): 't' a trap-flag step, 'o' a step over
    // a call. Several threads can be part-way through one while another one stops.
    std::unordered_map<std::uint32_t, char> pending_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Command command_ = Command::None;
    StepperState state_;
    std::string problem_;
};

}  // namespace mmod
