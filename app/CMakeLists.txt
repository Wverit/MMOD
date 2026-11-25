find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)
qt_standard_project_setup()

qt_add_executable(mmod WIN32
    main.cpp
    main_window.cpp
    main_window.hpp
)
set_target_properties(mmod PROPERTIES OUTPUT_NAME MMOD)
target_link_libraries(mmod PRIVATE mmod::core Qt6::Widgets)

# Copy the Qt DLLs next to MMOD.exe after each build so it runs straight from the build folder.
get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
find_program(WINDEPLOYQT windeployqt HINTS "${_qt_bin}" REQUIRED)
add_custom_command(TARGET mmod POST_BUILD
    COMMAND "${WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw
            --no-compiler-runtime --verbose 0 "$<TARGET_FILE:mmod>"
    COMMENT "Copying Qt runtime next to MMOD.exe"
)
