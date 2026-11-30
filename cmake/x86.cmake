# The 32-bit parts of MMOD, for 32-bit games: MMOD-Helper32.dll (what MMOD loads into a 32-bit
# game), and for the tests a 32-bit practice program with its fake Unity runtimes. Built by a
# second build of this source tree with the 32-bit compiler (MMOD_X86_ONLY), into bin/x86.
#
# The compiler's 32-bit environment comes from vcvarsall.bat next to the 64-bit compiler.

if(CMAKE_CONFIGURATION_TYPES)
    message(WARNING "The 32-bit helper is only built with single-configuration generators (the Ninja presets); "
                    "MMOD won't reach the C# code of 32-bit games in this build.")
    return()
endif()

cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH _bin)  # ...\VC\Tools\MSVC\<version>\bin\Hostx64\x64
cmake_path(GET _bin PARENT_PATH _bin)                # ...\bin\Hostx64
cmake_path(GET _bin PARENT_PATH _bin)                # ...\bin
cmake_path(GET _bin PARENT_PATH _msvc)               # ...\VC\Tools\MSVC\<version>
cmake_path(GET _msvc FILENAME _msvc_version)
cmake_path(GET _msvc PARENT_PATH _vc)
cmake_path(GET _vc PARENT_PATH _vc)
cmake_path(GET _vc PARENT_PATH _vc)                  # ...\VC
set(_vcvars "${_vc}/Auxiliary/Build/vcvarsall.bat")
if(NOT EXISTS "${_vcvars}")
    message(WARNING "vcvarsall.bat wasn't found next to the compiler (${_vcvars}); "
                    "the 32-bit helper isn't built, so MMOD won't reach the C# code of 32-bit games.")
    return()
endif()
file(TO_NATIVE_PATH "${_vcvars}" _vcvars_native)
# Runs a command in the 32-bit compiler's environment.
set(_x86 ${CMAKE_BINARY_DIR}/x86-env.cmd)
file(WRITE ${_x86} "@call \"${_vcvars_native}\" x64_x86 -vcvars_ver=${_msvc_version} >nul || exit /b 1\r\n%*\r\n")

include(ExternalProject)
set(_deps ${CMAKE_BINARY_DIR}/_deps)
ExternalProject_Add(mmod_x86_build
    SOURCE_DIR ${CMAKE_SOURCE_DIR}
    BINARY_DIR ${CMAKE_BINARY_DIR}/x86
    CONFIGURE_COMMAND ${_x86} ${CMAKE_COMMAND} -G Ninja -S <SOURCE_DIR> -B <BINARY_DIR>
        -DMMOD_X86_ONLY=ON
        -DMMOD_BUILD_TESTS=OFF
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -DCMAKE_CXX_COMPILER=cl
        -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_BINARY_DIR}/bin/x86
    BUILD_COMMAND ${_x86} ${CMAKE_COMMAND} --build <BINARY_DIR>
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS ${CMAKE_BINARY_DIR}/bin/x86/MMOD-Helper32.dll
    USES_TERMINAL_BUILD ON
)
