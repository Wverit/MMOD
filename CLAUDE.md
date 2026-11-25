Read `AGENTS.md` before changing MMOD. In particular: tools are defined once in `app/ai/toolbox.cpp`
(and `app/service/session.cpp`), the CLI/MCP server/docs are generated from them, and
`docs/CLI.md` must be regenerated with `cmake --build --preset release --target update_cli_docs`
whenever tools change.
