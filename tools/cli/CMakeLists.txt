# mmod-cli: MMOD for terminals and local agents (CLI + MCP server). See docs/CLI.md.
qt_add_executable(mmod_cli main.cpp mmod-cli.rc)
set_target_properties(mmod_cli PROPERTIES OUTPUT_NAME mmod-cli)
mmod_version_info(mmod_cli "MMOD command line and MCP server")
target_link_libraries(mmod_cli PRIVATE mmod_app)
add_dependencies(mmod_cli mmod)  # mmod's post-build copies the Qt DLLs into the same folder

# docs/CLI.md is generated from the tool definitions. Regenerate after changing tools:
#   cmake --build --preset release --target update_cli_docs
add_custom_target(update_cli_docs
    COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:mmod_cli> -DDOC=${PROJECT_SOURCE_DIR}/docs/CLI.md -DUPDATE=ON
            -P ${PROJECT_SOURCE_DIR}/cmake/cli_docs.cmake
    DEPENDS mmod_cli
    COMMENT "Regenerating docs/CLI.md"
)
