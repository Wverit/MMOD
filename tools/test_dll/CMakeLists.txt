# A DLL that does nothing, for the "Inject a DLL" tests: loaded only into MMOD-TestTarget.exe.
# Built as bin/test_dll/MMOD-TestDll.dll.
add_library(mmod_test_dll SHARED test_dll.cpp)
set_target_properties(mmod_test_dll PROPERTIES
    OUTPUT_NAME MMOD-TestDll
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/test_dll
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
