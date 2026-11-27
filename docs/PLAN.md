# MMOD — Plan

A fast, modern game-modding tool for single-player and offline games. It takes the
strengths of Cheat Engine (live memory tools), Ghidra (deep analysis) and dnSpy
(readable code) and makes it easy to *find* what matters: the app understands the
game's engine, has one search box for everything, and has an AI assistant that can
run the hunt for you.

## Goals

- **Fast:** native C++20, scans spread across every CPU core.
- **Easy to find things:** engine-aware object browsing, one search box for
  everything, an AI assistant.
- **Trustworthy:** no bundled installers or adware, no kernel driver.
- **Scope:** Windows x64, single-player and offline play only. MMOD does not try
  to get around anti-cheat and is not meant for use in online sessions with
  other players.

## First target: Unreal Engine 5

The first game MMOD was built against is an Unreal Engine 5 (5.4) game with online co-op, so
MMOD is used there in **solo or offline sessions only**. Because it's an Unreal game, the Unreal
object browser moves up the milestone list: listing objects by name
(`BP_PlayerCharacter → Health`) is far faster than hunting for values by trial and error.

## Stack

| Part | Choice |
|---|---|
| Language | C++20, MSVC (Visual Studio 2022) |
| Build | CMake + Ninja, libraries through vcpkg |
| UI | Qt 6 Widgets, dockable panels (LGPL, linked dynamically) |
| Disassembly | Zydis |
| Scripting | Lua 5.4 (its C API; Lua is compiled as C++ so script errors unwind safely) |
| Logging / tests | spdlog / Catch2 |
| Networking (AI) | Qt Network (`QNetworkAccessManager`) |
| Decompiler | Ghidra's decompiler (C++ library, Apache 2.0) with zlib |
| Later | ILSpy decompiler (C#, for Unity Mono games) |

## Architecture

```
mmod/
  core/       engine: processes, memory read/write, scanning, debugging
              (no Qt dependency; tested on its own)
  engines/    engine plugins: unreal/ first, then unity_mono/, unity_il2cpp/
  ai/         AI assistant: Claude API client, tool definitions, approval gate
  scripting/  Lua bindings for core + engines
  app/        Qt UI: panels, search, project files
  tests/      unit tests + a small test-target program with known values
```

- `core` exposes a clean C++ API. The UI, Lua scripts and the AI assistant all
  use the same API, so whatever one can do, the others can too.
- Everything the tool finds (addresses, objects, notes) goes into a **project
  file** per game, which the search box and the AI can read.

## Milestones

Status: milestones 1–15 are done, plus selectable UI themes, pointer entries and the pointer
scanner (moved up from milestone 8). Milestone 4 was verified on a UE 5.4 game on 2026-11-25.

1. **Skeleton:** Qt main window with docking panels, a process list, attach to
   a game, the core library kept separate from the UI, and a test-target program.
2. **Memory scanner:**
   - first and next scans: exact value, changed/unchanged, increased/decreased,
     unknown starting value
   - value types: int8 to int64, float, double, text, byte patterns with
     wildcards
   - scans run on every CPU core
3. **Address list:** save, edit, freeze and label addresses, saved in the
   project file.
4. **Unreal Engine browser:**
   - Find the engine's object table (GUObjectArray) and name table
     (FNamePool) using byte-pattern signatures.
   - List every object, its class and its fields (with offsets) by name.
   - Read live values and add them to the address list in one click.
   - Search objects by name and class.
5. **AI assistant (first version):** chat panel; Claude can search objects,
   read memory and run scans through tools (see below).
6. **Memory viewer (done):** the Memory tab: a live hex view and a disassembly
   view (Zydis) beside it; disable an instruction (NOPs) and restore it.
7. **"What touches this address" (done):** hardware breakpoints (DR0) through
   the Windows debugging API, to find the code that reads or writes a value.
   One watch per game at a time; detaching leaves the game running.
8. **Pointer scanner (done):** stable paths that still work after the game restarts;
   results save to .mmodptr files for rescanning later.
9. **Data dissector (done):** the Dissect tab: define and save named structs
   with typed fields over a memory region (guessed, or from Unreal's
   reflection); compare two snapshots and highlight the fields that changed.
10. **Assembler and Auto Assembler (done):** assemble x86-64 instructions
    (AsmJit + AsmTK); Auto Assembler-style scripts (`alloc`, `label`, `aobscan`,
    `assert`, injection points, enable/disable sections) in the Scripts tab,
    kept in the project; code injection templates from the Memory tab.
11. **Lua scripting (done):** Lua 5.4 in the Scripts tab and for agents (`run_lua`):
    memory, scanning, Unreal paths and objects, Auto Assembler, the address list, dissector
    structs, timers and hotkeys, `memory()` and `unreal.object()` helpers, a console, errors
    with their line, starter scripts. See `docs/LUA.md`.
- **In-game helper (done, groundwork for 12 and 13):** `MMOD-Helper.dll` loaded into the game
    (LoadLibrary on a thread in the game), a private named pipe to talk to it, clean unloading;
    an anti-cheat check that refuses to load it where anti-cheat runs; game time by every Windows
    clock in the practice program.
12. **Speedhack (done):** the game's clocks (QueryPerformanceCounter, GetTickCount,
    GetTickCount64, timeGetTime) run faster or slower through the in-game helper; smooth
    speed changes, wall clock untouched; toolbar, agents (`set_game_speed method=clock`), Lua.
13. **Other engines:** Unreal Engine 4.25-4.27 **(done)**: the same reader with the older
    FField layout (worked out at attach), checked read-only on a 4.27 game; 4.23-4.24 (UProperty
    instead of FProperty) aren't supported. Older Unreal 4 (probed on a ~4.10 game): names are a
    TNameEntryArray (static pointer -> chunk table -> FNameEntry*, the text at +0x10), objects a
    flat array of UObject* (index at +0xC) that nothing static points at, and fields are UProperty
    objects. **(done)**: the objects come from a TStaticIndirectArray in the module (16384
    UObject* per chunk, then the counts; an old copy of the flat array can be lying around), and
    UProperty fields are read with offsets worked out from Object, Actor and Vector; the practice
    program's --ue4old builds that layout. Godot 4 **(first part done)**: ObjectDB, the scene
    tree and GDScript variables read from memory (class names from the C++ run-time type info,
    node fields placed from the root window's link back to the SceneTree), `godot:` paths as
    pointer chains from SceneTree::singleton, agent tools; checked read-only on a 4.1 game. Next:
    a Godot tab, C# (Mono) Godot games, Godot 3. Unity (.NET/Mono) **(done)**: the Unity tab (assemblies, classes,
    fields with live values, methods, objects in memory), Mono paths (`mono:Class.static.field`)
    everywhere addresses are taken, `"mono:Class:Method"` in Auto Assembler, the `mono` Lua
    table and the `mono_` agent tools; read through the game's own Mono runtime via the in-game
    helper. Verified on a Unity Mono game (solo) on 2026-11-25. Unity IL2CPP **(done)**:
    the same features through GameAssembly.dll's il2cpp_* API (`il2cpp:` paths); verified read-only
    on a Unity IL2CPP game (singleplayer) on 2026-11-25.
14. **Static analysis (done):** Ghidra's decompiler (C++, from radareorg/ghidra-native 0.7.3;
    x86-64 compiled to .sla at build time) on the game's code (Memory/Unity tabs, `decompile`,
    Lua `decompile`) and on EXE/DLL files opened from disk (PE sections, imports, exports and the
    x64 function table). Verified on a Unity IL2CPP game (read only). Possible next step:
    C# decompiling for Mono games with ILSpy (needs .NET).
15. **Standalone trainers (done):** File > Export Trainer writes a single-file trainer
    (`MMOD-Trainer.exe`, plain Win32 with the C runtime built in, plus the chosen cheats appended):
    values kept at a value, Auto Assembler and Lua scripts, a hotkey each. It waits for the game,
    refuses anti-cheat games, and switches everything off when it closes or the game exits.
16. **Readable names for obfuscated games (a-c done, c with the clues below that need no code
    reading: field names elsewhere, singletons, unique field types; d planned).** Obfuscators replace names with gibberish
    (e.g. random non-ASCII letters); the originals aren't in the game and can't be recovered, so
    MMOD gives stand-ins people can rename. Raw names stay the identity everywhere (the helper,
    C# source, saved keys); readable names are a view, and every lookup accepts the raw name, the
    stand-in and the user's name.
    - **a. Stand-ins (Unity):** a name counts as obfuscated if it has a character outside ASCII
      or a control/space character (decided per name). Each namespace, class, field and method
      gets a stand-in from its kind and type plus a fixed hash of the raw name (FNV-1a 64-bit,
      low 40 bits in Crockford base 32, `[A-Za-z0-9_]`): `Class_SDM0EEAA`, `float_TV0A51PW`.
      Same names every session, in the Unity tab, paths, agents, Lua and the decompiler
      (replacing its per-session `Class_<handle>`), with the raw name still shown. Collisions
      aren't resolved (about 1 in 10^5 for 5,000 names). ASCII gibberish (8+ capitals, or one or two letters starting lower case) counts too in games whose own classes are mostly named like that (a quarter or more, at least 20); names in other alphabets can be switched off per project for games with real non-English names.
    - **b. Renames:** rename a class, field or method in the Unity tab, by an agent or from Lua;
      saved in the project (`names`), applied again on reconnect. A rename can't equal a real
      name or another name in the same scope; paths written with the stand-in keep working.
    - **c. Suggestions:** names guessed from clues (Unity callbacks, base classes, field types,
      strings a method uses, property pairs), offered, never applied silently.
    - **d. Native games:** names for decompiled functions (FunctionNotes: `name_function`, the
      decompiler's Rename) and dissected structures (Dissect layouts) already exist and are saved
      with the project; native code has stripped names rather than scrambled ones, so there's
      nothing to stand in for.

**Not planned:** the packet inspection/editing and hypervisor (DBVM-style)
modules from the original spec. Packet editing targets
online games, and a hypervisor's main use is hiding from anti-cheat. Both are
outside MMOD's single-player scope.

## AI assistant

**What it does:** you describe a goal in plain words ("find my stamina", "what
controls how fast hunger drops?") and the assistant drives MMOD's own tools to
find the answer.

**Example:** *"Find my health."*
1. It searches Unreal objects for health-like fields on the player character.
2. It reads their live values and asks you to take some damage.
3. It reads the values again, confirms which one changed and adds it to the
   address list with a label.
4. If the engine browser can't find it, it falls back to value scans
   ("decreased by about 15"), asking you to act in the game between scans.

**How it works:**
- MMOD calls the Claude API directly over HTTPS (Qt Network). There is no
  official C++ SDK, so it sends plain JSON to `POST /v1/messages`, with
  streaming.
- The app runs the tool loop itself: Claude asks for a tool, MMOD runs it
  locally against the game, sends the result back, and repeats until done.
- Model: `claude-opus-5-5` by default (can be changed in Settings), with
  adaptive thinking and refusal fallbacks.
- Tools Claude can call (a first set):
  - **read-only (no approval needed):** `search_objects`, `get_object_fields`,
    `read_value`, `list_address_list`
  - **scans (asks you to act in the game):** `start_scan`, `next_scan`,
    `get_scan_results`, `ask_user`
  - **changes to the game (need your approval):** `write_value`,
    `freeze_value`, `add_to_address_list`
- **Safety rules for changes:**
  - Before any write, freeze or script activation, MMOD shows the address, the
    current value, the proposed value and why the AI wants the change, and
    waits for you to approve it.
  - A switch turns AI writes off entirely.
  - Every AI scan and write is logged, and recent AI edits can be undone.
  - Scan results sent to the AI are capped (for example the first 200 matches
    plus a count), and unreadable memory is skipped without errors.
- Your API key is stored in Windows Credential Manager, never in the project
  file or the repo.
- What gets sent to Anthropic: object and field names, values and scan
  summaries. Never whole memory dumps. Each response shows its token use and
  cost.

## Things to know

- **Antivirus:** any tool that reads another program's memory can be flagged.
  MMOD gets built from source on this machine, which avoids most of it.
- **Game updates:** a game patch can move addresses and object layouts. The
  engine browser and signature scans keep working where raw addresses would
  break.
- **Unreal versions:** UE5 changed some internal layouts (FName storage,
  property classes). The browser detects the engine version and picks layouts
  to match.
