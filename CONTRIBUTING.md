# Contributing to MMOD

Thanks for helping. MMOD is a C++20 / Qt 6 game-modding tool for **single-player and offline**
Windows games. Bug reports, fixes and features that fit that are welcome.

## Scope

MMOD stays out of online play. Changes that help cheating in multiplayer, get around anti-cheat,
edit network traffic or add kernel drivers won't be accepted. MMOD refuses to load into games
running anti-cheat; keep it that way.

MMOD is **universal**: nothing in it is specific to one game. Game-specific things (address lists,
trainers, scripts) belong in what people make with MMOD, not in MMOD itself.

## Building

You need Visual Studio 2022 with **Desktop development with C++**, CMake 3.25+ and Ninja (both come
with Visual Studio) and Qt 6.8 for MSVC 2022 x64 at `C:\Qt\6.8.3\msvc2022_64` (elsewhere: a
`CMakeUserPresets.json` that sets `CMAKE_PREFIX_PATH`). Then:

```
scripts\build.cmd            # debug build + all tests
scripts\build.cmd release    # release build + all tests
scripts\package.cmd          # release zip (build\release\package)
```

The build also makes the 32-bit helper for 32-bit games (with Visual Studio's 32-bit compiler) and
compiles the decompiler's language files; the first build downloads its libraries. All tests must
pass before a change goes in, and GitHub Actions runs them on every push and pull request.

## Layout

| Folder | What's in it |
|---|---|
| `core/` | Process and memory access, scanner, pointer chains, Unreal/Unity/Godot readers, Auto Assembler. No Qt. |
| `helper/` | `MMOD-Helper.dll` (and the 32-bit `MMOD-Helper32.dll`), loaded into games without anti-cheat for the speedhack and Unity's C# runtime. Static C runtime, no Qt. |
| `scripting/` | The Lua engine. Documented in `docs/LUA.md`; keep that in step. |
| `decompiler/` | Ghidra's decompiler (fetched and built) and MMOD's wrapper. |
| `app/` | The Qt window and its panels. `app/ai/` is the assistant and the tool list; `app/service/` the session behind `mmod-cli`. |
| `tools/cli/` | `mmod-cli` (command line and MCP server). |
| `tools/trainer/` | `MMOD-Trainer.exe`, what exported trainers are made of (a second build of this tree with a static C runtime). |
| `tools/test_target/`, `tools/fake_*` | The practice program and the fake Unity runtimes the tests use. |
| `tests/` | Core tests (Catch2) and GUI, assistant and CLI tests (Qt Test). |

## Tools for agents and the command line

MMOD has one list of tools, used by the in-app assistant, `mmod-cli` and its MCP server. Add a
capability as a tool in `app/ai/toolbox.cpp` (or, for attaching and project files,
`app/service/session.cpp`); the CLI command, MCP tool and docs follow from it. Tools that change the
game go through the approval and undo path (`Toolbox::prepare()` / `apply()`, listed in
`Toolbox::needsApproval()`). After changing tools, regenerate `docs/CLI.md`:

```
cmake --build --preset release --target update_cli_docs
```

## Conventions

- Text people read in MMOD is plain language, without unexplained jargon.
- Widgets tests need have an `objectName`.
- Tests that open MMOD's window set their own `MMOD_PIPE`, so they never touch a running MMOD.
- Note user-visible changes in `CHANGELOG.md` under **Next**.

## Testing notes

- A read-only check against a real Unreal game runs when `MMOD_LIVE_GAME` is set, e.g.
  `set MMOD_LIVE_GAME=MyGame-Win64-Shipping.exe` then `build\release\bin\mmod_gui_tests.exe liveGame`.
- The speed benchmark (1 GB buffer) is skipped by default: `build\release\bin\mmod_core_tests.exe "[benchmark]"`.
- `MMOD_SCREENSHOTS` / `MMOD_SCREENSHOT_DIR` (a folder) make the GUI tests save pictures of each tab.
- `tools/ue_probe` (`MMOD-UEProbe.exe <process> [search | class:Name | field:Name]`) is a
  read-only command-line probe for Unreal games, used while developing the reader.
- Release zips: `scripts\package.cmd` builds the release preset, runs every test, and writes
  `build\release\package\MMOD-<version>-win64.zip` (contents: `cmake/package.cmake`).- `scripts\sandbox.cmd` opens Windows Sandbox (a clean, throwaway Windows) with the newest release zip
  unpacked on its desktop, to check a release runs on a PC with nothing installed.
