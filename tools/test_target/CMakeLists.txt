# A tiny console "game" with known values, for practising scans and testing MMOD safely.
# It also builds a small fake Unreal Engine 5.4 layout for the Unreal reader tests, and with
# --godot a small fake Godot 4.1 game for the Godot reader tests.
add_executable(mmod_test_target main.cpp)
# (The 32-bit build, for 32-bit games' tests, has no fake Unreal or Godot game: see main.cpp.)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_sources(mmod_test_target PRIVATE fake_unreal.cpp fake_unreal.hpp fake_godot.cpp fake_godot.hpp)
    target_link_libraries(mmod_test_target PRIVATE d3d11 d3d12 dxgi)  # --d3d11, --d3d12: the map's live view
endif()
set_target_properties(mmod_test_target PROPERTIES OUTPUT_NAME MMOD-TestTarget)
mmod_version_info(mmod_test_target "MMOD practice program (a pretend game to learn on)")
target_link_libraries(mmod_test_target PRIVATE winmm)  # timeGetTime, for the clocks
add_dependencies(mmod_test_target mmod_fake_mono mmod_fake_il2cpp)  # loaded with --mono / --il2cpp
