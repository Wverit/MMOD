#pragma once

// The map's live game view: the picture of a render target MMOD made in the game (an Unreal scene
// capture), copied off the graphics card as the game finishes each frame, without making the game
// wait, and handed to MMOD in shared memory.
//
// Direct3D 11 and 12. The render target is found by its size: MMOD asks for one nothing else uses,
// and the device's CreateTexture2D (11) or CreateRenderTargetView (12) is watched for it. At the end
// of each frame (the swap chain's Present, on the game's own rendering thread) it's copied to a
// staging texture (11) or a readback buffer on the game's queue (12); a later frame reads that copy
// once the graphics card is done with it (never waiting for it). In Direct3D 12 the copy moves the
// target from the state the game's command lists last left it in (their ResourceBarrier is
// watched), and isn't made until that state is known.
//
// Requests (after "live "):
//   start <width> <height> [watch]
//                           -> "ok <shared memory name>": the watching begins (before the render
//                              target is made); "watch": everything but the copies (to look first)
//   want <n>                -> "ok": the camera has just drawn (its n-th picture): copy the target
//                              once the game has finished drawing it (three frames on; again if it is still black), marked n
//   status                  -> "ok <found 0|1> <frames copied> <d3d11 0|1> ... d3d12=<0|1> state=<the
//                              target's last state, -1 unknown> barriers=<n> enhanced=<on target>/<all>"
//   stop                    -> "ok": the hooks are taken out again and everything let go
//
// The shared memory starts with a Header; the picture (rows of width * 4 bytes, RGBA) follows.

#include <cstdint>
#include <string>

namespace live_capture {

struct Header {
    std::uint32_t magic;     // 'MMLV'
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t sequence;  // odd while a picture is being written, even when it's whole
    std::uint64_t frames;    // pictures written so far
    std::uint32_t format;    // the texture's DXGI_FORMAT (87, 88, 90, 91: blue first, BGRA)
    std::uint32_t drawing;   // the "want" this picture answers (0: none asked for)
};
constexpr std::uint32_t kMagic = 0x564C4D4D;  // "MMLV"

std::string answer(const std::string& request);
// Takes the hooks out (the helper is leaving the game): waits until no game thread is inside them.
void stop();

}  // namespace live_capture
