#pragma once

// MMOD's side of the helper's live view (helper/live_capture.hpp): the pictures the helper copies
// off the game's graphics card, read from the shared memory it writes them to.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mmod {

class LiveView {
public:
    // The shared memory the helper named ("Local\MMOD-Live-<pid>"); null with *error if it's not there.
    static std::unique_ptr<LiveView> open(const std::string& name, std::string* error);
    ~LiveView();
    LiveView(const LiveView&) = delete;
    LiveView& operator=(const LiveView&) = delete;

    struct Frame {
        int width = 0, height = 0;
        std::uint64_t number = 0;          // how many pictures the helper has written so far
        std::uint32_t drawing = 0;         // the "live want" it answers
        std::vector<std::uint8_t> rgba;    // width * height * 4, red first
    };
    // How many pictures there have been (0: none yet).
    std::uint64_t frames() const;
    // The latest whole picture, if there's one newer than `after`.
    bool latest(std::uint64_t after, Frame* out) const;

private:
    LiveView() = default;
    void* mapping_ = nullptr;
    const std::uint8_t* view_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace mmod
