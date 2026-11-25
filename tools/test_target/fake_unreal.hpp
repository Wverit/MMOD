#pragma once

// Builds (once) a tiny imitation of Unreal Engine 5.4's internal tables in this process.
// See fake_unreal.cpp for what it contains.
struct FakeUnreal {
    void* pawn = nullptr;         // BP_TestCharacter_C_0, the "player"
    float* health = nullptr;      // its Health field (FloatProperty at 0x400)
    void* world = nullptr;        // the UWorld GWorld points to
    void* name_pool = nullptr;    // static, in the EXE
    void* object_array = nullptr; // static, in the EXE
    void* gworld = nullptr;       // static, in the EXE
};

const FakeUnreal& build_fake_unreal();
