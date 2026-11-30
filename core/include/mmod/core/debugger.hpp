#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

enum class WatchKind {
    Writes,    // instructions that write the value
    Accesses,  // instructions that read or write it
    Executes,  // the instruction at the address runs
};

std::string_view to_string(WatchKind kind) noexcept;

struct Registers {
    std::uint64_t rax = 0, rbx = 0, rcx = 0, rdx = 0, rsi = 0, rdi = 0, rbp = 0, rsp = 0;
    std::uint64_t r8 = 0, r9 = 0, r10 = 0, r11 = 0, r12 = 0, r13 = 0, r14 = 0, r15 = 0, rip = 0;
};

// One instruction that touched the watched address.
struct AccessHit {
    Address instruction = 0;  // the instruction that did it
    std::string text;         // its disassembly
    std::uint64_t count = 0;  // how many times
    Registers registers;      // CPU registers the first time (after a write/read, before an execute)
    // Probable call stack the first time (return addresses, nearest first). Most useful when the
    // instruction is shared code such as memcpy: the callers say which game code used it.
    std::vector<Address> stack;
    // Where it was called from each time (the nearest probable return address), most frequent first.
    std::vector<std::pair<Address, std::uint64_t>> callers;
    // What the annotator said each time (e.g. the Blueprint function running), most frequent first.
    std::vector<std::pair<std::string, std::uint64_t>> notes;
};

// Called on every hit while the thread is paused, with the game and the thread's stack pointer;
// returns a short description of what was running (or ""). Runs on the watcher's thread.
using HitAnnotator = std::function<std::string(const Process& process, Address stack_pointer)>;

// "What writes / accesses this address": attaches to the game as a debugger and uses a CPU
// hardware breakpoint (debug register DR0) on every thread to catch the instructions that touch
// `address`. The game keeps running; stopping removes the breakpoints and detaches without
// closing the game. One watcher per game at a time (Windows allows only one debugger).
// Every hit pauses a game thread briefly, so a watch on something touched more than
// kMaxHitsPerSecond times a second stops by itself (keeping its results) before the game bogs down.
class AccessWatcher {
public:
    static constexpr std::uint64_t kMaxHitsPerSecond = 10'000;

    // size: 1, 2, 4 or 8 bytes (an unaligned address is watched as 1 byte). 64-bit games only.
    static std::unique_ptr<AccessWatcher> start(std::uint32_t pid, Address address, std::size_t size,
                                                WatchKind kind, std::string* error, HitAnnotator annotate = {});
    ~AccessWatcher();
    AccessWatcher(const AccessWatcher&) = delete;
    AccessWatcher& operator=(const AccessWatcher&) = delete;

    void stop();  // removes the breakpoints and detaches; safe to call twice
    bool running() const noexcept { return running_; }
    std::string problem() const;  // why it stopped by itself (e.g. the game exited), if it did

    Address address() const noexcept { return address_; }
    std::size_t size() const noexcept { return size_; }
    WatchKind kind() const noexcept { return kind_; }
    std::uint64_t total() const noexcept { return total_; }
    std::vector<AccessHit> hits() const;  // most frequent first

private:
    AccessWatcher() = default;
    void loop(std::uint32_t pid);
    void arm(void* thread) const;
    void disarm(void* thread) const;
    void record(void* thread);

    Process process_;
    ModuleMap modules_;  // snapshot at start, for finding callers
    HitAnnotator annotate_;
    Address address_ = 0;
    std::size_t size_ = 1;
    WatchKind kind_ = WatchKind::Writes;
    bool wow64_ = false;  // a 32-bit game: its threads' 32-bit registers
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> total_{0};
    std::unordered_map<std::uint32_t, void*> threads_;  // debug loop thread only
    std::uint64_t window_start_ms_ = 0;  // debug loop thread only: hit-rate window
    std::uint64_t window_hits_ = 0;
    mutable std::mutex mutex_;
    std::unordered_map<Address, AccessHit> hits_;
    std::string problem_;
};

}  // namespace mmod
