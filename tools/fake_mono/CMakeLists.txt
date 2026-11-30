# A stand-in for a Unity game's Mono runtime, for the tests (see fake_mono.cpp). Built as
# bin/fake_mono/mono-2.0-bdwgc.dll; MMOD-TestTarget.exe loads it when started with --mono.
add_library(mmod_fake_mono SHARED fake_mono.cpp)
set_target_properties(mmod_fake_mono PROPERTIES
    OUTPUT_NAME mono-2.0-bdwgc
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/fake_mono
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
