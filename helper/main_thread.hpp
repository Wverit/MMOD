#pragma once

#include <windows.h>

#include <string>

// Running code on the game's main thread: the thread that owns its window. Game engines (Unity
// among them) only let their own main thread use most of their functions, so calls into the game
// go through here.
//
// How: a hook on that one thread (WH_CALLWNDPROC, for messages sent to its windows) and a message
// of MMOD's own, sent to the game's window. The game runs the job the next time it handles its
// window's messages, which it does every frame. Nothing of the game's is replaced, and removing
// the hook takes it all out again.
namespace main_thread {

using Job = void (*)(void* context);

// Runs job(context) on the game's main thread and waits for it. False with *error if there's no
// game window, the hook couldn't be set, or the game didn't start it within `timeout_ms` (it may
// be loading): the job is then dropped and never runs. Once started, it's waited for until done.
bool run(Job job, void* context, DWORD timeout_ms, std::string* error);

// The thread run() would use (0 if the game has no window yet).
DWORD thread();

// Takes the hook out (before the helper leaves the game). Waits for a job that's running.
void remove();

}  // namespace main_thread
