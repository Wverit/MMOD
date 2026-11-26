# The standalone trainer: what an exported trainer does (runtime.*, no Qt) and its window (main.cpp).

add_library(mmod_trainer_runtime STATIC runtime.cpp runtime.hpp)
target_include_directories(mmod_trainer_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mmod_trainer_runtime PUBLIC mmod::scripting mmod::core)

if(MMOD_TRAINER_ONLY)
    add_executable(mmod_trainer WIN32 main.cpp trainer.rc)
    target_link_libraries(mmod_trainer PRIVATE mmod_trainer_runtime comctl32)
    set_target_properties(mmod_trainer PROPERTIES OUTPUT_NAME MMOD-Trainer)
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
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target mmod_trainer
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS ${CMAKE_BINARY_DIR}/bin/MMOD-Trainer.exe
    USES_TERMINAL_BUILD ON
)
# Downloaded by the main build first.
add_dependencies(mmod_trainer_build mmod_core mmod_scripting)
