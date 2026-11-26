#pragma once

#include <string>

// Unity IL2CPP games inside the game (see il2cpp.cpp): the same requests as mono.hpp, answered
// by GameAssembly.dll's IL2CPP runtime. Calls are serialised.
namespace il2cpp {

// Whether the game has an IL2CPP runtime (GameAssembly.dll is loaded).
bool present();
std::string answer(const std::string& request);
// Detaches the calling thread from IL2CPP if it was attached (before it exits).
void detach_thread();
// Stops (and waits for) the background work, before the helper leaves the game.
void stop();

}  // namespace il2cpp
