# mmod_decompiler: Ghidra's decompiler (C++, Apache 2.0), turning machine code into C-like code.
#
# The sources come from radareorg/ghidra-native, a copy of just the decompiler and processor
# specs from Ghidra (the full Ghidra repository is huge), pinned to a release. The decompiler
# needs zlib (its .sla language files are compressed). At build time MMOD's own small SLEIGH
# compiler turns the x86-64 processor description (.slaspec) into x86-64.sla, which is copied
# next to MMOD.exe with the other language files (bin/ghidra/x86).
include(FetchContent)

# Ghidra calls the ANSI Windows functions (GetFileAttributesA ...): no UNICODE here.
get_directory_property(defs COMPILE_DEFINITIONS)
list(REMOVE_ITEM defs UNICODE _UNICODE)
set_directory_properties(PROPERTIES COMPILE_DEFINITIONS "${defs}")

set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG v1.3.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(zlib)

FetchContent_Declare(ghidra_native
    GIT_REPOSITORY https://github.com/radareorg/ghidra-native.git
    GIT_TAG 927605e33c9079161d218b9610e506d380de5b13  # 0.7.3, 2026-11-05 (Ghidra 84782699)
    SOURCE_SUBDIR do-not-add  # only download; built below
)
FetchContent_MakeAvailable(ghidra_native)
set(GHIDRA_SRC ${ghidra_native_SOURCE_DIR}/src/decompiler)
set(GHIDRA_X86 ${ghidra_native_SOURCE_DIR}/src/Processors/x86/data/languages)

# Fix for Windows: the SLEIGH scanner reads numbers with std::stoul, and long is 32 bits on Windows,
# so 64-bit constants in the x86-64 description (0xffffffffffffffff) fail. std::stoull is right.
foreach(scanner slghscan.cc slghscan.l)
    file(READ ${GHIDRA_SRC}/${scanner} text)
    string(REPLACE "std::stoul(numtext" "std::stoull(numtext" patched "${text}")
    if(NOT patched STREQUAL text)
        file(WRITE ${GHIDRA_SRC}/${scanner} "${patched}")
    endif()
endforeach()

set(GHIDRA_BASE_SRCS marshal space float address pcoderaw translate opcodes metatype globalcontext xml)
set(GHIDRA_DECOMPILER_SRCS
    capability architecture options graph cover block cast typeop database cpool comment stringmanage
    modelrules fspec action loadimage varnode op type variable varmap jumptable emulate emulateutil flow
    userop expression multiprecision funcdata funcdata_block funcdata_varnode unionresolve funcdata_op
    pcodeinject heritage prefersplit rangeutil ruleaction subflow transform blockaction merge double
    coreaction condexe override dynamic crc32 prettyprint printlanguage printc printjava memstate
    opbehavior paramid signature constseq bitfield)
set(GHIDRA_SLEIGH_SRCS
    sleigh sleigh_arch inject_sleigh pcodecompile sleighbase slghsymbol slghpatexpress slghpattern
    semantics context slaformat compression filemanage pcodeparse grammar)

function(ghidra_sources out)
    set(list)
    foreach(name ${ARGN})
        list(APPEND list ${GHIDRA_SRC}/${name}.cc)
    endforeach()
    set(${out} ${list} PARENT_SCOPE)
endfunction()
ghidra_sources(base_files ${GHIDRA_BASE_SRCS})
ghidra_sources(decompiler_files ${GHIDRA_DECOMPILER_SRCS})
ghidra_sources(sleigh_files ${GHIDRA_SLEIGH_SRCS})

# Ghidra's code, built quietly (it's third-party) and as Ghidra builds it on Windows.
function(ghidra_settings target)
    target_include_directories(${target} PUBLIC ${GHIDRA_SRC})
    target_compile_definitions(${target} PUBLIC _WINDOWS _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    target_compile_options(${target} PRIVATE /W0 /bigobj /EHsc)
    target_link_libraries(${target} PUBLIC zlibstatic)
    target_include_directories(${target} PUBLIC ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
endfunction()

add_library(mmod_ghidra STATIC ${base_files} ${decompiler_files} ${sleigh_files})
ghidra_settings(mmod_ghidra)

# The SLEIGH compiler, only for building the language files.
ghidra_sources(compiler_files slgh_compile slghparse slghscan)
add_executable(mmod_sleigh ${compiler_files})
ghidra_settings(mmod_sleigh)
target_link_libraries(mmod_sleigh PRIVATE mmod_ghidra)
set_target_properties(mmod_sleigh PROPERTIES OUTPUT_NAME mmod-sleigh)

# x86-64: compiled once, then copied with its descriptions next to the program.
set(GHIDRA_LANG_DIR ${CMAKE_BINARY_DIR}/bin/ghidra/x86)
file(GLOB x86_specs ${GHIDRA_X86}/*.ldefs ${GHIDRA_X86}/*.pspec ${GHIDRA_X86}/*.cspec)
file(GLOB x86_sources ${GHIDRA_X86}/*.slaspec ${GHIDRA_X86}/*.sinc)
add_custom_command(
    OUTPUT ${GHIDRA_LANG_DIR}/x86-64.sla
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GHIDRA_LANG_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${x86_specs} ${GHIDRA_LANG_DIR}
    COMMAND $<TARGET_FILE:mmod_sleigh> ${GHIDRA_X86}/x86-64.slaspec ${GHIDRA_LANG_DIR}/x86-64.sla
    DEPENDS mmod_sleigh ${x86_sources} ${x86_specs}
    COMMENT "Compiling the x86-64 language for the decompiler"
    VERBATIM
)
# And 32-bit x86, for 32-bit games.
add_custom_command(
    OUTPUT ${GHIDRA_LANG_DIR}/x86.sla
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GHIDRA_LANG_DIR}
    COMMAND $<TARGET_FILE:mmod_sleigh> ${GHIDRA_X86}/x86.slaspec ${GHIDRA_LANG_DIR}/x86.sla
    DEPENDS mmod_sleigh ${x86_sources} ${GHIDRA_LANG_DIR}/x86-64.sla
    COMMENT "Compiling the 32-bit x86 language for the decompiler"
    VERBATIM
)
add_custom_target(mmod_ghidra_languages DEPENDS ${GHIDRA_LANG_DIR}/x86-64.sla ${GHIDRA_LANG_DIR}/x86.sla)

# MMOD's side: decompile functions from a running game (or any memory) to C.
add_library(mmod_decompiler STATIC src/decompiler.cpp include/mmod/decompiler/decompiler.hpp)
target_include_directories(mmod_decompiler PUBLIC include)
target_link_libraries(mmod_decompiler PUBLIC mmod::core PRIVATE mmod_ghidra)
# Ghidra registers its parts (the C printer, ...) through static objects nothing else refers to;
# keep all of them in the programs that use the decompiler.
target_link_options(mmod_decompiler INTERFACE "/WHOLEARCHIVE:$<TARGET_LINKER_FILE:mmod_ghidra>")
target_compile_options(mmod_decompiler PRIVATE /bigobj)
add_dependencies(mmod_decompiler mmod_ghidra_languages)
add_library(mmod::decompiler ALIAS mmod_decompiler)
