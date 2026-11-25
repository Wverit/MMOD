#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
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
};

// "What writes / accesses this address": attaches to the game as a debugger and uses a CPU
// hardware breakpoint (debug register DR0) on every thread to catch the instructions that touch
// `address`. The game keeps running; stopping removes the breakpoints and detaches without
// closing the game. One watcher per game at a time (Windows allows only one debugger).
class AccessWatcher {
public:
    // size: 1, 2, 4 or 8 bytes (an unaligned address is watched as 1 byte). 64-bit games only.
    static std::unique_ptr<AccessWatcher> start(std::uint32_t pid, Address address, std::size_t size,
                                                WatchKind kind, std::string* error);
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
    Address address_ = 0;
    std::size_t size_ = 1;
    WatchKind kind_ = WatchKind::Writes;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> total_{0};
    std::unordered_map<std::uint32_t, void*> threads_;  // debug loop thread only
    mutable std::mutex mutex_;
    std::unordered_map<Address, AccessHit> hits_;
    std::string problem_;
};

}  // namespace mmod
