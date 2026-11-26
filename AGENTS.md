# Working on MMOD (for AI agents and people)

MMOD is a C++20 / Qt 6 game-modding tool for single-player and offline Windows games. See
`README.md` for what it does and `docs/PLAN.md` for the roadmap.

## Build and test

```
scripts\build.cmd            # debug build + all tests
scripts\build.cmd release    # release build + all tests
```

All tests must pass before committing. If `build\debug\bin\MMOD.exe` is running, build the
`release` preset instead (the running EXE can't be replaced).

## Layout

| Folder | What's in it |
|---|---|
| `core/` | Process/memory access, scanner, pointers, Unreal reader. No Qt. |
| `helper/` | `MMOD-Helper.dll`, loaded into games (no anti-cheat) by `core/src/helper.cpp`; static C runtime, no Qt. |
| `scripting/` | The Lua engine (`LuaEngine`) and its functions. No Qt. Documented in `docs/LUA.md`; keep that in step. |
| `app/` | The Qt window, the address list, themes. |
| `tools/csharp/` | `MMOD-CSharp.exe` (.NET, ILSpy's decompiler): C# source for Unity Mono games; built when the .NET SDK is installed. `tools/csharp_sample/` is a sample game assembly for the tests. |
| `decompiler/` | Ghidra's decompiler (fetched and built here) and MMOD's wrapper (`mmod::decompiler`). |
| `app/ai/` | The AI assistant: `toolbox.*` defines and runs every tool; `assistant.*` is the Claude API loop. |
| `app/service/` | The session and pipe server behind `mmod-cli`. |
| `tools/cli/` | `mmod-cli` (CLI + MCP server). |
| `tools/trainer/` | `MMOD-Trainer.exe`, what File > Export Trainer copies: `runtime.*` (no Qt) and a Win32 window. Built by a second CMake build of this tree (`MMOD_TRAINER_ONLY`, static C runtime) so trainers are one file. The cheat format is `core/.../trainer.hpp`. |
| `tests/` | Core tests (Catch2), GUI/assistant/CLI tests (Qt Test). |

## Keeping the CLI, MCP server and assistant in sync (required)

MMOD has one list of tools, used by three frontends: the in-app assistant, `mmod-cli`, and
`mmod-cli mcp`. **Nothing lists tools by hand anywhere else.**

- **New capability an agent could use?** Add it as a tool in `app/ai/toolbox.cpp`
  (`Toolbox::definitions()` + `Toolbox::run()`), or, if it only makes sense outside the window
  (attaching, project files), in `app/service/session.cpp` (`Session::sessionToolDefinitions()` +
  `Session::call()`). The CLI command, its help, the MCP tool and the docs follow automatically.
- **Tools that change the game** go through `Toolbox::prepare()` / `apply()` (approval in the
  window, undo everywhere) and must be listed in `Toolbox::needsApproval()`. Read-only tools are
  listed in `Session::isReadOnly()` (sets the MCP `readOnlyHint`).
- **Visibility:** agent commands normally run inside MMOD's window (`service::Session` in hosted
  mode, with `MainWindow` as its `SessionHost`) and are listed in the Agent Activity panel. Keep
  new session tools working in both modes (window and hidden service), and never add a way for
  agents to act without it showing up there.
- **Messages** that mention how to do something ("attach in the Processes tab" vs "use attach")
  must respect `Toolbox::Frontend`.
- **Then regenerate the CLI reference:**
  `cmake --build --preset release --target update_cli_docs` (rewrites `docs/CLI.md`). The
  `cli_docs_current` test fails while it's stale.
- **Tests:** `tests/cli/test_cli.cpp` checks that every assistant tool is reachable through the CLI
  and MCP (hidden service); `tests/gui/test_agent_window.cpp` drives a real window with
  `mmod-cli`. Add checks for new behaviour there, and assistant checks in
  `tests/gui/test_assistant.cpp`. Tests that create a `MainWindow` must set their own `MMOD_PIPE`
  so they never touch the user's MMOD.

## Conventions

- User-facing text is plain language (no jargon without explanation).
- Every widget a test needs has an `objectName`.
- Scope: single-player/offline only. Don't add features for online play, anti-cheat evasion,
  packet editing, or kernel drivers.
