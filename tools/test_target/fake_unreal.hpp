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
    // A Blueprint-style object whose Thirst is changed by "script": BP_Survival_C_0, its Thirst
    // (DoubleProperty at 0x30) and the UFunction BP_Survival_C.UpdateThirst.
    void* survival = nullptr;
    double* thirst = nullptr;
    void* update_thirst = nullptr;
    // The last command the fake ExecuteConsoleCommand was given (64-bit builds).
    wchar_t* last_console_command = nullptr;
};

const FakeUnreal& build_fake_unreal();
// Before build_fake_unreal(): lay properties out like Unreal 4.25-4.27 instead of Unreal 5.
void use_unreal4_layout();
// ... or like Unreal 4 before 4.23: TNameEntryArray, the old object chunk table, UProperty objects.
void use_old_unreal4_layout();
// ... or with Unreal 5.7's object list entries (the UObject* 8 bytes in).
void use_unreal57_items();
// --d3d11: the fake game draws with Direct3D 11 (for the map's live view).
void start_fake_d3d11(bool two_devices = false);  // (--d3d11two: drawn with one device, presented with another)
// --d3d12: the same with Direct3D 12.
void start_fake_d3d12();
