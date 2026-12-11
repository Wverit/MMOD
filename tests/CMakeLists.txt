include(FetchContent)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(mmod_core_tests
    test_assembler.cpp
    test_autoassembler.cpp
    test_debugger.cpp
    test_decompiler.cpp
    test_dissect.cpp
    test_dll.cpp
    test_helper.cpp
    test_lua.cpp
    test_godot.cpp
    test_mono.cpp
    test_pe.cpp
    test_pointer.cpp
    test_program.cpp
    test_process.cpp
    test_scanner.cpp
    test_stepper.cpp
    test_symbols.cpp
    test_unreal.cpp
    test_unity_resources.cpp
    test_unreal_call.cpp
    test_trainer.cpp
    test_value.cpp
    test_xref.cpp
)
target_link_libraries(mmod_core_tests PRIVATE mmod::core mmod::scripting mmod::decompiler mmod_trainer_runtime Catch2::Catch2WithMain)
target_compile_definitions(mmod_core_tests PRIVATE
    MMOD_TEST_TARGET_PATH_W=L"$<TARGET_FILE:mmod_test_target>"
    MMOD_HELPER_PATH_W=L"$<TARGET_FILE:mmod_helper>"
    MMOD_TEST_DLL_PATH_W=L"$<TARGET_FILE:mmod_test_dll>"
    MMOD_TEST_TARGET32_PATH_W=L"${CMAKE_BINARY_DIR}/bin/x86/MMOD-TestTarget.exe"
    MMOD_GHIDRA_DIR_W=L"${CMAKE_BINARY_DIR}/bin/ghidra")
add_dependencies(mmod_core_tests mmod_test_target mmod_helper mmod_test_dll)
if(TARGET mmod_x86_build)  # the 32-bit practice program, for 32-bit games' tests
    add_dependencies(mmod_core_tests mmod_x86_build)
endif()
# With _UNICODE defined (see the top-level CMakeLists), Catch2's main is wmain().
target_link_options(mmod_core_tests PRIVATE /ENTRY:wmainCRTStartup)

include(Catch)
# A test that hangs fails after two minutes instead of stalling the whole run.
catch_discover_tests(mmod_core_tests PROPERTIES TIMEOUT 120)

# GUI test: drives a real MainWindow against MMOD-TestTarget.exe.
qt_add_executable(mmod_gui_tests gui/test_main_window.cpp)
target_link_libraries(mmod_gui_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_gui_tests PRIVATE
    MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>"
    MMOD_TEST_DLL_PATH="$<TARGET_FILE:mmod_test_dll>")
add_dependencies(mmod_gui_tests mmod_test_target mmod mmod_test_dll)  # mmod's post-build copies the Qt DLLs

# Memory tab + "what writes to this address" window.
qt_add_executable(mmod_memory_tests gui/test_memory_panel.cpp)
target_link_libraries(mmod_memory_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_memory_tests PRIVATE MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>")
add_dependencies(mmod_memory_tests mmod_test_target mmod)

# Assistant tests: a scripted stand-in for the Claude API (no network, no key).
qt_add_executable(mmod_ai_tests gui/test_assistant.cpp)
target_link_libraries(mmod_ai_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_ai_tests PRIVATE MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>")
add_dependencies(mmod_ai_tests mmod_test_target mmod)

get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
# The offscreen platform has no fonts of its own; without these, tests would draw no text.
file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" _win_fonts)
add_test(NAME gui_main_window COMMAND mmod_gui_tests -o gui_main_window.log,txt)  # the Qt tests' own report (their console output is lost)
set_tests_properties(gui_main_window PROPERTIES
    TIMEOUT 120  # its all-types scan reads the whole test process: slow when the machine is busy
    # Offscreen: no window pops up during the build. Unset it to watch the test run.
    # The build folder only has the Windows platform plugin, so point Qt at its full plugin folder.
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins;QT_QPA_FONTDIR=set:${_win_fonts}"
)
# CLI + MCP tests: run mmod-cli as real processes.
qt_add_executable(mmod_cli_tests cli/test_cli.cpp)
target_link_libraries(mmod_cli_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_cli_tests PRIVATE
    MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>"
    MMOD_CLI_PATH="$<TARGET_FILE:mmod_cli>"
    MMOD_APP_PATH="$<TARGET_FILE:mmod>")
add_dependencies(mmod_cli_tests mmod_test_target mmod_cli mmod)

# Agents driving MMOD's window through mmod-cli.
qt_add_executable(mmod_agent_window_tests gui/test_agent_window.cpp)
target_link_libraries(mmod_agent_window_tests PRIVATE mmod_app Qt6::Test)
target_compile_definitions(mmod_agent_window_tests PRIVATE
    MMOD_TEST_TARGET_PATH="$<TARGET_FILE:mmod_test_target>"
    MMOD_CLI_PATH="$<TARGET_FILE:mmod_cli>")
add_dependencies(mmod_agent_window_tests mmod_test_target mmod_cli)

add_test(NAME memory_panel COMMAND mmod_memory_tests -o memory_panel.log,txt)  # the Qt tests' own report (their console output is lost)
set_tests_properties(memory_panel PROPERTIES
    TIMEOUT 90
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins;QT_QPA_FONTDIR=set:${_win_fonts}"
)
add_test(NAME ai_assistant COMMAND mmod_ai_tests -o ai_assistant.log,txt)  # the Qt tests' own report (their console output is lost)
set_tests_properties(ai_assistant PROPERTIES
    TIMEOUT 90
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins;QT_QPA_FONTDIR=set:${_win_fonts}"
)
add_test(NAME agent_window COMMAND mmod_agent_window_tests -o agent_window.log,txt)  # the Qt tests' own report (their console output is lost)
set_tests_properties(agent_window PROPERTIES
    TIMEOUT 180
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_qt_bin};QT_QPA_PLATFORM=set:offscreen;QT_PLUGIN_PATH=set:${_qt_bin}/../plugins;QT_QPA_FONTDIR=set:${_win_fonts}"
)
add_test(NAME cli_and_mcp COMMAND mmod_cli_tests)
set_tests_properties(cli_and_mcp PROPERTIES TIMEOUT 180 ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin}")

# docs/CLI.md must match the tool definitions (regenerate with the update_cli_docs target).
add_test(NAME cli_docs_current
    COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:mmod_cli> -DDOC=${PROJECT_SOURCE_DIR}/docs/CLI.md
            -P ${PROJECT_SOURCE_DIR}/cmake/cli_docs.cmake)
set_tests_properties(cli_docs_current PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin}")
