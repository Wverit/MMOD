# MMOD-Helper.dll: MMOD's helper inside a game (see main.cpp). Self-contained: the C runtime is
# linked in statically, so it doesn't depend on which runtime DLLs the game ships.
add_library(mmod_helper SHARED main.cpp call.cpp call.hpp il2cpp.cpp il2cpp.hpp main_thread.cpp main_thread.hpp mono.cpp mono.hpp
    speedhack.cpp speedhack.hpp unreal_call.cpp unreal_call.hpp live_capture.cpp live_capture.hpp live_capture_slots.cpp)
# Mono calls and jobs on the game's main thread: /EHa, so a crash inside the game's code is caught
# (see mono.cpp, main_thread.cpp).
# The live view too: a fault while copying a picture (caught in live_capture.cpp) lets go of its locks.
set_source_files_properties(call.cpp mono.cpp il2cpp.cpp main_thread.cpp unreal_call.cpp live_capture.cpp PROPERTIES COMPILE_OPTIONS "/EHa")
set_target_properties(mmod_helper PROPERTIES
    OUTPUT_NAME MMOD-Helper
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_link_libraries(mmod_helper PRIVATE advapi32 winmm)
# The 32-bit build (cmake/x86.cmake) makes the copy MMOD loads into 32-bit games.
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set_target_properties(mmod_helper PROPERTIES OUTPUT_NAME MMOD-Helper32)
endif()
mmod_version_info(mmod_helper "MMOD helper (loaded into the single-player game MMOD is attached to)")
