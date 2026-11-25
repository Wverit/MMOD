# mmod_core: process and memory access. No Qt dependency, so it can be tested on its own
# and used by the UI, Lua scripts and the AI assistant alike.

# Zydis: x86-64 disassembler (MIT licence).
include(FetchContent)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(Zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG v4.1.1
    GIT_SHALLOW TRUE
    GIT_SUBMODULES "dependencies/zycore"
)
FetchContent_MakeAvailable(Zydis)

add_library(mmod_core STATIC
    src/debugger.cpp
    src/disasm.cpp
    src/dissect.cpp
    src/pointer.cpp
    src/process.cpp
    src/scanner.cpp
    src/unreal.cpp
    src/unreal_path.cpp
    src/value.cpp
)
add_library(mmod::core ALIAS mmod_core)

target_include_directories(mmod_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mmod_core PRIVATE advapi32 Zydis)
