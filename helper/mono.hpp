#pragma once

#include <string>

// Unity (Mono) inside the game: the helper asks the game's own Mono runtime about its C# code
// (see mono.cpp for the requests). Any pipe thread may call these; Mono calls are serialised.
namespace mono {

// Answers one request, the text after "mono " (e.g. "assemblies"). Attaches the calling thread
// to Mono the first time it needs to.
std::string answer(const std::string& request);
// Whether the game has a Mono runtime loaded.
bool present();
// Detaches the calling thread from Mono if it was attached. Every pipe thread calls this before it
// exits, so the game's garbage collector never waits on a thread that's gone.
void detach_thread();

}  // namespace mono
