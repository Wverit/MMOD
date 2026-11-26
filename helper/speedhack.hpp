#pragma once

#include <windows.h>

#include <string>

// The speedhack inside the game (see speedhack.cpp). Called from the helper's pipe thread only.
namespace speedhack {

// Hooks the clock functions the first time, then makes time run at `speed` (1 = normal) from now on.
bool set_speed(double speed, std::string* error);
// "speed <x> ahead_ms <ms> hooks <names> skipped <names>": how far the game's clocks are ahead of
// real time (negative: behind) and which functions are hooked.
std::string status();
bool installed();
// Puts the original functions back, once no thread is in them or in the helper's code.
bool remove(HMODULE helper, std::string* error);

}  // namespace speedhack
