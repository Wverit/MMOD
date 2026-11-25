# mmod_core: process and memory access. No Qt dependency, so it can be tested on its own
# and used by the UI, Lua scripts and the AI assistant alike.
add_library(mmod_core STATIC
    src/pointer.cpp
    src/process.cpp
    src/scanner.cpp
    src/unreal.cpp
    src/unreal_path.cpp
    src/value.cpp
)
add_library(mmod::core ALIAS mmod_core)

target_include_directories(mmod_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mmod_core PRIVATE advapi32)
