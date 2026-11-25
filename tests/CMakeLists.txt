include(FetchContent)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(mmod_core_tests
    test_pointer.cpp
    test_process.cpp
    test_scanner.cpp
    test_unreal.cpp
    test_value.cpp
)
target_link_libraries(mmod_core_tests PRIVATE mmod::core Catch2::Catch2WithMain)
target_compile_definitions(mmod_core_tests PRIVATE
    MMOD_TEST_TARGET_PATH_W=L"$<TARGET_FILE:mmod_test_target>")
add_dependencies(mmod_core_tests mmod_test_target)
# With _UNICODE defined (see the top-level CMakeLists), Catch2's main is wmain().
target_link_options(mmod_core_tests PRIVATE /ENTRY:wmainCRTStartup)

include(Catch)
catch_discover_tests(mmod_core_tests)

# GUI test: drives a real MainWindow against MMOD-TestTarget.exe.
qt_add_executable(mmod_gui_tests gui/test_main_window.cpp)
target_link_libraries(mmod_gui_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_gui_tests PRIVATE
    MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>")
add_dependencies(mmod_gui_tests mmod_test_target mmod)  # mmod's post-build copies the Qt DLLs

# Assistant tests: a scripted stand-in for the Claude API (no network, no key).
qt_add_executable(mmod_ai_tests gui/test_assistant.cpp)
target_link_libraries(mmod_ai_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_ai_tests PRIVATE MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>")
add_dependencies(mmod_ai_tests mmod_test_target mmod)

get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
add_test(NAME gui_main_window COMMAND mmod_gui_tests)
set_tests_properties(gui_main_window PROPERTIES
    TIMEOUT 60
    # Offscreen: no window pops up during the build. Unset it to watch the test run.
    # The build folder only has the Windows platform plugin, so point Qt at its full plugin folder.
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins"
)
add_test(NAME ai_assistant COMMAND mmod_ai_tests)
set_tests_properties(ai_assistant PROPERTIES
    TIMEOUT 90
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins"
)
