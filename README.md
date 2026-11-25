# MMOD

A fast, modern game-modding and runtime-analysis tool for Windows x64, for single-player and
offline games. See [docs/PLAN.md](docs/PLAN.md) for the full plan and milestones.

**Status:** milestone 1 (skeleton). You can list processes, attach to one, and see its modules
and memory. The memory scanner is next.

## Building

You need:

- Visual Studio 2022 with the **Desktop development with C++** workload
- CMake 3.25+ and Ninja (Visual Studio includes both)
- Qt 6.8 for MSVC 2022 x64, installed at `C:\Qt\6.8.3\msvc2022_64`

Then run:

```
scripts\build.cmd            # debug build + tests
scripts\build.cmd release    # optimized build + tests
```

The app is written to `build\<preset>\bin\MMOD.exe`, with the Qt DLLs copied next to it.

If Qt is installed somewhere else, create a `CMakeUserPresets.json` (it's git-ignored) that
inherits the `debug` preset and sets `CMAKE_PREFIX_PATH` to your Qt folder.

You can also open the folder in Visual Studio (**File > Open > Folder**). It reads
`CMakePresets.json` automatically.

## Layout

| Folder | What's in it |
|---|---|
| `core/` | Process and memory access (no Qt). Used by the UI, and later by Lua and the AI assistant. |
| `app/` | The Qt user interface. |
| `tools/test_target/` | `MMOD-TestTarget.exe`, a tiny console "game" with known values to practise on. |
| `tests/` | Unit tests (Catch2). |

## Trying it

1. Run `build\debug\bin\MMOD-TestTarget.exe`. It prints its values and their addresses.
2. Run `build\debug\bin\MMOD.exe`, type `MMOD-Test` in the search box, and double-click the
   test target to attach.
3. The Modules panel lists everything loaded in it, and the main area shows its memory totals.

Some processes can only be opened when MMOD runs as administrator.
