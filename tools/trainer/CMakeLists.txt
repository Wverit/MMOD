# The standalone trainer: what an exported trainer does (runtime.*, no Qt) and its window (main.cpp).

add_library(mmod_trainer_runtime STATIC runtime.cpp runtime.hpp)
target_include_directories(mmod_trainer_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mmod_trainer_runtime PUBLIC mmod::scripting mmod::core)

if(MMOD_TRAINER_ONLY)
    # The licences of what's built into the EXE (MMOD, Lua, Zydis/Zycore, AsmJit/AsmTK), shown by
    # the trainer's Licences button: an exported trainer is passed around on its own.
    include(FetchContent)
    foreach(_dep Zydis asmjit asmtk lua)
        FetchContent_GetProperties(${_dep})
    endforeach()
    file(READ "${lua_SOURCE_DIR}/src/lua.h" _lua)
    string(FIND "${_lua}" "Copyright (C) 1994" _at REVERSE)
    string(SUBSTRING "${_lua}" ${_at} -1 _lua_licence)
    string(REPLACE "*" "" _lua_licence "${_lua_licence}")
    string(REGEX REPLACE "/[ \t\r\n]*#endif[ \t\r\n]*$" "" _lua_licence "${_lua_licence}")  # the header's end
    set(_notices "This trainer was made with MMOD. It contains the following software.
")
    foreach(_part
            "MMOD|${CMAKE_SOURCE_DIR}/LICENSE"
            "Zydis|${zydis_SOURCE_DIR}/LICENSE"
            "Zycore|${zydis_SOURCE_DIR}/dependencies/zycore/LICENSE"
            "AsmJit|${asmjit_SOURCE_DIR}/LICENSE.md"
            "AsmTK|${asmtk_SOURCE_DIR}/LICENSE.md")
        string(REPLACE "|" ";" _pair "${_part}")
        list(GET _pair 0 _name)
        list(GET _pair 1 _file)
        file(READ "${_file}" _text)
        string(APPEND _notices "
==== ${_name} ====

${_text}
")
    endforeach()
    string(APPEND _notices "
==== Lua 5.4 ====

${_lua_licence}
")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/notices.txt" "${_notices}")
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../app/resources/mmod.ico" MMOD_ICON)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_BINARY_DIR}/notices.txt" MMOD_NOTICES)
    # MMOD's helper, built into the trainer for cheats that run the game's functions (the main build
    # passes it; a trainer built without it just can't run them).
    set(MMOD_HELPER_RESOURCE "")
    if(MMOD_HELPER_DLL)
        file(TO_CMAKE_PATH "${MMOD_HELPER_DLL}" _helper)
        set(MMOD_HELPER_RESOURCE "HELPER RCDATA \"${_helper}\"")
    endif()
    # And the 32-bit one, for 32-bit games (when the main build made it).
    set(MMOD_HELPER32_RESOURCE "")
    if(MMOD_HELPER32_DLL AND EXISTS "${MMOD_HELPER32_DLL}")
        file(TO_CMAKE_PATH "${MMOD_HELPER32_DLL}" _helper32)
        set(MMOD_HELPER32_RESOURCE "HELPER32 RCDATA \"${_helper32}\"")
    endif()
    configure_file(trainer.rc.in "${CMAKE_CURRENT_BINARY_DIR}/trainer.rc" @ONLY)
    if(MMOD_HELPER_DLL)
        set(_rc_depends "${MMOD_HELPER_DLL}")
        if(MMOD_HELPER32_RESOURCE)
            list(APPEND _rc_depends "${MMOD_HELPER32_DLL}")
        endif()
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/trainer.rc" PROPERTIES OBJECT_DEPENDS "${_rc_depends}")
    endif()

    add_executable(mmod_trainer WIN32 main.cpp "${CMAKE_CURRENT_BINARY_DIR}/trainer.rc")
    target_link_libraries(mmod_trainer PRIVATE mmod_trainer_runtime comctl32)
    set_target_properties(mmod_trainer PROPERTIES OUTPUT_NAME MMOD-Trainer)
    mmod_version_info(mmod_trainer "Game trainer made with MMOD (single-player games)")
    return()
endif()

# The second build below assumes one configuration per build folder (the Ninja presets).
if(CMAKE_CONFIGURATION_TYPES)
    message(WARNING "MMOD-Trainer.exe is only built with single-configuration generators (the Ninja presets); "
                    "File > Export Trainer won't work in this build.")
    return()
endif()

# In the main build, MMOD-Trainer.exe comes from a second build of this source tree with only the
# core, the Lua engine and the trainer, and the C runtime linked in statically (MMOD itself uses
# the runtime DLLs, as Qt does). It reuses the libraries the main build already downloaded.
include(ExternalProject)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_runtime MultiThreadedDebug)
else()
    set(_runtime MultiThreaded)
endif()
set(_deps ${CMAKE_BINARY_DIR}/_deps)
ExternalProject_Add(mmod_trainer_build
    SOURCE_DIR ${CMAKE_SOURCE_DIR}
    BINARY_DIR ${CMAKE_BINARY_DIR}/trainer
    CMAKE_ARGS
        -DMMOD_TRAINER_ONLY=ON
        -DMMOD_BUILD_TESTS=OFF
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCMAKE_MSVC_RUNTIME_LIBRARY=${_runtime}
        -DCMAKE_POLICY_DEFAULT_CMP0091=NEW
        -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_BINARY_DIR}/bin
        -DFETCHCONTENT_SOURCE_DIR_ZYDIS=${_deps}/zydis-src
        -DFETCHCONTENT_SOURCE_DIR_ASMJIT=${_deps}/asmjit-src
        -DFETCHCONTENT_SOURCE_DIR_ASMTK=${_deps}/asmtk-src
        -DFETCHCONTENT_SOURCE_DIR_LUA=${_deps}/lua-src
        -DMMOD_HELPER_DLL=${CMAKE_BINARY_DIR}/bin/MMOD-Helper.dll
        -DMMOD_HELPER32_DLL=${CMAKE_BINARY_DIR}/bin/x86/MMOD-Helper32.dll
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target mmod_trainer
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS ${CMAKE_BINARY_DIR}/bin/MMOD-Trainer.exe
    USES_TERMINAL_BUILD ON
)
# Built along with MMOD.exe, which copies it for File > Export Trainer; after the helper, which it
# carries inside.
add_dependencies(mmod mmod_trainer_build)
add_dependencies(mmod_trainer_build mmod_helper)
if(TARGET mmod_x86_build)
    add_dependencies(mmod_trainer_build mmod_x86_build)
endif()
