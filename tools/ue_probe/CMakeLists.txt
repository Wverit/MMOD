# Development probe for Unreal Engine internals (read-only). Not part of the app.
add_executable(mmod_ue_probe main.cpp)
set_target_properties(mmod_ue_probe PROPERTIES OUTPUT_NAME MMOD-UEProbe)
target_link_libraries(mmod_ue_probe PRIVATE mmod::core)
