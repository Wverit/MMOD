# Checks (or with -DUPDATE=ON, rewrites) docs/CLI.md against `mmod-cli docs`.
# Used by the update_cli_docs target and the cli_docs_current test.
execute_process(COMMAND "${CLI}" docs OUTPUT_VARIABLE generated RESULT_VARIABLE result ENCODING UTF-8)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "mmod-cli docs failed (${result})")
endif()
string(REPLACE "\r\n" "\n" generated "${generated}")

if(UPDATE)
    file(WRITE "${DOC}" "${generated}")
    message(STATUS "Wrote ${DOC}")
    return()
endif()

if(NOT EXISTS "${DOC}")
    message(FATAL_ERROR "${DOC} is missing. Run: cmake --build --preset release --target update_cli_docs")
endif()
file(READ "${DOC}" current)
string(REPLACE "\r\n" "\n" current "${current}")
if(NOT current STREQUAL generated)
    message(FATAL_ERROR "docs/CLI.md is out of date with the tool definitions. "
                        "Run: cmake --build --preset release --target update_cli_docs")
endif()
message(STATUS "docs/CLI.md is current")
