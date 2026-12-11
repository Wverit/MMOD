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

# AsmJit + AsmTK: x86-64 assembler and its Intel-syntax text parser (zlib licence). They have no
# release tags, so they're pinned to commits that work together (AsmTK expects AsmJit's
# snake_case API from late 2025). AsmTK builds AsmJit itself from ASMJIT_DIR.
FetchContent_Declare(asmjit
    GIT_REPOSITORY https://github.com/asmjit/asmjit.git
    GIT_TAG c87860217e43e2a06060fcaae5b468f6a55b9963  # 2025-12-13
    SOURCE_SUBDIR do-not-add  # only download; AsmTK adds it
)
FetchContent_MakeAvailable(asmjit)
set(ASMJIT_DIR "${asmjit_SOURCE_DIR}" CACHE PATH "" FORCE)
set(ASMJIT_STATIC ON CACHE BOOL "" FORCE)
set(ASMTK_STATIC ON CACHE BOOL "" FORCE)
set(ASMTK_TEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(asmtk
    GIT_REPOSITORY https://github.com/asmjit/asmtk.git
    GIT_TAG 1261a46fabb0b353be1f52ff77b0245aa9c170f4  # 2025-12-28
)
FetchContent_MakeAvailable(asmtk)

add_library(mmod_core STATIC
    src/debugger.cpp
    src/assembler.cpp
    src/autoassembler.cpp
    src/disasm.cpp
    src/dissect.cpp
    src/dll.cpp
    src/stepper.cpp
    src/symbols.cpp
    src/helper.cpp
    src/mono.cpp
    src/pe.cpp
    src/xref.cpp
    src/program.cpp
    src/pointer.cpp
    src/process.cpp
    src/scanner.cpp
    src/signature.cpp
    src/trainer.cpp
    src/godot.cpp
    src/unreal.cpp
    src/live_view.cpp
    src/unreal_call.cpp
    src/unreal_path.cpp
    src/unreal_usmap.cpp
    src/unity_resources.cpp
    src/value.cpp
)
add_library(mmod::core ALIAS mmod_core)

target_include_directories(mmod_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mmod_core PRIVATE advapi32 bcrypt wintrust crypt32 dbghelp Zydis asmtk)
target_include_directories(mmod_core PRIVATE "${asmjit_SOURCE_DIR}/src" "${asmtk_SOURCE_DIR}/src")
target_compile_definitions(mmod_core PRIVATE ASMJIT_STATIC ASMTK_STATIC)
