#pragma once

#include <cstdint>

// Builds (once) a tiny imitation of a Godot 4.1 game in this process: root/Globals,
// root/main/{Player, Enemy, game manager}; Player's script has health (int 100), speed (float
// 2.5), alive (bool) and title (String "Hero").
struct FakeGodot {
    void* player = nullptr;
    std::int64_t* health = nullptr;
    double* speed = nullptr;
};
const FakeGodot& build_fake_godot();
