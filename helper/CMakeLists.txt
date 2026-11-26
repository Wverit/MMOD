# MMOD-Helper.dll: MMOD's helper inside a game (see main.cpp). Self-contained: the C runtime is
# linked in statically, so it doesn't depend on which runtime DLLs the game ships.
add_library(mmod_helper SHARED main.cpp speedhack.cpp speedhack.hpp)
set_target_properties(mmod_helper PROPERTIES
    OUTPUT_NAME MMOD-Helper
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_link_libraries(mmod_helper PRIVATE advapi32 winmm)
