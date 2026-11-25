# MMOD

A fast, modern game-modding and runtime-analysis tool for Windows x64, for single-player and
offline games. See [docs/PLAN.md](docs/PLAN.md) for the full plan and milestones.

**Status:** milestone 3 (address list and project files) done.

- **Scanner:** exact, bigger/smaller, between and unknown-initial-value first scans, then
  increased/decreased (by), changed/unchanged next scans, for 1/2/4/8-byte integers, floats,
  doubles, text, UTF-16 text and byte patterns with `??` wildcards. Uses every CPU core (about
  10 GB/s on the development PC).
- **Address list:** keep scan results with a description, edit values, change types and freeze
  values. Addresses inside a game file are kept as `Module.exe+offset` (shown in green), so they
  still work after a restart.
- **Projects:** save the address list as a `.mmod` file per game (File menu, recent projects).
- **Themes:** View > Theme: Windows 11, Fusion Dark, Fusion Light, Midnight and Ember.

The Unreal Engine object browser (for MISERY) is next.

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
3. Type `100` in Value and press **First Scan** (value type 4 Bytes).
4. Press `d` in the test target (health drops by 7), choose **Decreased value**, press
   **Next Scan**. Repeat until one address is left; it should match the address the target
   prints for health.
5. Double-click the result to add it to the address list. There you can name it, double-click
   the value to change it, or tick Freeze to hold it (press `d` in the target: health stays put).
6. File > Save Project keeps the list for next time.

The speed benchmark (1 GB buffer) is skipped by default; run it with
`build\release\bin\mmod_core_tests.exe "[benchmark]"`.

Some processes can only be opened when MMOD runs as administrator.
