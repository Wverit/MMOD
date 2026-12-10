#pragma once

// Controller (gamepad) buttons as hotkey keys: each button has a code above every virtual-key
// code, so a hotkey such as "Pad Back+Pad A" is a list of codes like any other. Read through
// XInput (Xbox controllers, and most others through Steam or their own drivers), any of four
// controllers. Only reads; nothing is sent to a controller.

#include <cstdint>

namespace mmod::scripting {

constexpr int kPadKeyBase = 0x10000;  // a button's code: kPadKeyBase + its bit in pad_buttons()

constexpr bool is_pad_key(int key) { return key >= kPadKeyBase && key < kPadKeyBase + 32; }

// The buttons held on any controller now (bit i: kPadKeyBase + i), the triggers counted as
// buttons when pressed past half way. 0 without a controller or without XInput.
std::uint32_t pad_buttons();

// A keyboard key (GetAsyncKeyState) or a controller button held now.
bool key_held(int key);

}  // namespace mmod::scripting
