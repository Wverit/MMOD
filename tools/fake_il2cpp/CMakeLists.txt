# A stand-in for a Unity IL2CPP game's runtime, for the tests (see fake_il2cpp.cpp). Built as
# bin/fake_il2cpp/GameAssembly.dll; MMOD-TestTarget.exe loads it when started with --il2cpp.
add_library(mmod_fake_il2cpp SHARED fake_il2cpp.cpp)
set_target_properties(mmod_fake_il2cpp PROPERTIES
    OUTPUT_NAME GameAssembly
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/fake_il2cpp
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
target_link_libraries(mmod_fake_il2cpp PRIVATE d3d11 dxgi)  # the map's camera draws (see fake_il2cpp.cpp)
target_compile_features(mmod_fake_il2cpp PRIVATE cxx_std_20)
