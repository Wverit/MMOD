# Lua scripting in MMOD

MMOD runs [Lua 5.4](https://www.lua.org/manual/5.4/) scripts against the attached game. Scripts
live in the **Scripts** tab, next to Auto Assembler scripts, and are saved in the project file.

- **New → Lua script** (or **Lua script from a starter**) creates one. Tick it to run it; untick
  it to call its `onDisable()` function (if it has one) and stop its timers and hotkeys.
- **Check** checks the syntax without running anything.
- Errors show their line, and the editor jumps to it.
- The **Lua console** under the log runs one line at a time. An expression shows its value
  (`readInteger("Game.exe+1A2B0")` prints `= 100`), globals you set there are kept, and
  Up/Down recalls earlier lines.
- Agents can run Lua too (`run_lua`, after your approval; `check_lua` only checks). Their scripts
  show up in the Scripts tab, and **undo** stops them and puts back the memory they wrote.

Each script has its own globals, so two scripts can both use a variable called `target`. A script
that runs for more than 10 seconds without returning is stopped (an endless loop); a timer or
hotkey function gets 2 seconds. Time spent in scans and AOB scans doesn't count (`sleep()`
does), but nothing runs for more than six times its limit, so a loop around scans is stopped too.
The stop can't be caught with `pcall`.

All scripts together can use up to 256 MB of memory; a script that needs more is stopped
with an error (and the memory is given back).

Scripts can't open files, run programs or load precompiled Lua: `io`, `os.execute`,
`require`/`package`, `dofile`/`loadfile` and `debug` are not available. `os.clock`, `os.time`,
`os.date` and `os.difftime` are.

## Addresses

Wherever a function takes an address, you can give:

| Form | Example |
|---|---|
| a number | `0x1F2A3B4C5D0` |
| module + offset (hex) | `"Game.exe+1A2B0"` or `"\"Game.exe\"+1A2B0"` |
| a pointer chain | `"Game.exe+1A2B0 -> 30 -> 8"` |
| an Unreal path | `"player.PlayerInventory.CurrentHunger"`, `"world.GameState"`, `"object:1234"` |
| a Mono path (Unity games) | `"mono:Game.GameManager.instance.player.health"`, `"mono:PlayerHealth:FixedUpdate"` (a method's code) |
| a symbol from an Auto Assembler script | `"luamem"` (after `registersymbol(luamem)`) |
| a `memory()` view or an `unreal.object()` | see below |

Offsets in text are hex, like everywhere else in MMOD. In Lua code, write hex numbers as `0x30`.

## Process

| Function | Returns |
|---|---|
| `isAttached()` | true when attached to a running game |
| `getProcessName()`, `getProcessId()` | the game's EXE name and PID (nil when detached) |
| `getModules()` | `{ {name=, path=, base=, size=}, ... }`, the main EXE first |
| `getModule(name)` | one module, or nil |
| `getAddress(text)` | the address, or `nil, reason` (it never raises an error) |
| `allocateMemory(size [, near])` | new read/write/execute memory (within 2 GB of `near`), or nil |
| `freeMemory(address)` | true if freed |

## Reading and writing memory

The Cheat Engine names work: `readByte`, `readSmallInteger` (2 bytes), `readInteger` (4),
`readQword` (8), `readPointer`, `readFloat`, `readDouble`, and the `write…` versions. MMOD also
has `readInt8/16/32/64` and `writeInt8/16/32/64`.

```lua
local hp = readInteger("Game.exe+1A2B0")   -- nil if it can't be read
writeFloat("Game.exe+1A2B0 -> 30", 100)    -- true if written
```

| Function | Notes |
|---|---|
| `readValue(address, type)`, `writeValue(address, type, value)` | type: `"int8"`, `"int16"`, `"int32"`, `"int64"`, `"float"`, `"double"` |
| `readBytes(address, count)` | a table of byte values, or nil |
| `writeBytes(address, {0x90, 0x90})` or `writeBytes(address, 0x90, 0x90)` | |
| `readString(address [, maxLength [, wide]])` | text up to the first zero; `wide` for UTF-16 |
| `writeString(address, text [, wide])` | no terminating zero is added |
| `readStruct(address, "Name")` | a table of field values, using a layout saved in the Dissect tab |

### memory() views

`memory(address)` gives an object for reading fields at offsets from an address:

```lua
local player = memory("Game.exe+1A2B0"):follow(0)   -- follow the pointer stored there
print(player:int32(0x10), player:float(0x14))
player:setFloat(0x14, 100)
local inventory = player:follow(0x30)              -- nil if that pointer is null
print(player.address, player:at(0x100))
```

Methods: `int8 int16 int32 int64 float double (offset)`, `setInt8 … setDouble (offset, value)`,
`read(type, offset)`, `write(type, offset, value)`, `pointer(offset)` (the pointer value),
`follow(offset)` (a view at that pointer), `at(offset)` (a view further on), and `.address`.

## Unreal Engine games

| Function | |
|---|---|
| `unreal.isUnreal()` | true when MMOD has recognised the game as Unreal Engine 5 |
| `unreal.read(path)` | numbers, booleans and text as Lua values; objects, structs, arrays and maps as objects (below); nil if empty |
| `unreal.write(path, value)` | numbers and booleans |
| `unreal.object(path)` | an object whose fields you use by name |
| `unreal.address(path)` | the field's (or object's) address, or `nil, reason` |
| `unreal.find(text [, max])` | `{ {name=, class=, path="object:N", address=}, ... }` |
| `unreal.instances(className [, max])` | the objects of a class or of classes made from it (`'UserWidget'`: every widget), the same way as `find`; 200 at most unless `max` says (up to 5000) |
| `unreal.fields(pathOrObject)` | `{ {name=, type=, offset=}, ... }` |
| `unreal.gameSpeed()`, `unreal.setGameSpeed(x)` | the world's time dilation, 0.01 to 20 |
| `unreal.console(command)` | runs a console command in the game (`'stat fps'`); `true`, or `nil, reason` (online commands are refused) |
| `unreal.call(object, name, args...)` | runs one of an object's functions through the engine; what it gave back as text (`"ReturnValue = 90"`), or `nil, reason`. `object` is a path, an `unreal.object()` or an address |
| `unreal.functions(object)` | the object's functions' signatures (`"AddHealth(Float Amount) -> Float"`) |
| `unreal.position()` | the player's `x, y, z` (centimetres; z is up) |
| `unreal.teleport(x, y, z)`, `unreal.moveBy(dx, dy, dz)` | moves the player (as a teleport); `true`, or `nil, reason` |
| `unreal.fly(on [, throughWalls])` | the player flies (or walks again); through walls flies too |
| `unreal.flyVertical(direction)` | while flying: up (1), down (-1) or stop (0), at the flying speed (call it again and again while a key is held) |
| `unreal.level()` | the loaded level's (world's) name |
| `unreal.characterSpeed()`, `unreal.setCharacterSpeed(x)` | only the player character's speed (its own time dilation, 0.01 to 20): it moves and animates faster, the world doesn't. nil, or `false, reason`, when there's no character (a menu, loading) |

```lua
local player = unreal.object("player")
local inventory = player.PlayerInventory          -- object fields are followed
print(inventory.CurrentHunger)
inventory.CurrentHunger = 100                     -- writes the game's value
print(player.MovementSpeeds["Standard Sprinting"], #player.MovementSpeeds)  -- maps by key
print(player.SomeArray[0])                        -- arrays from 0, like MMOD's paths
print(player)                                     -- "Unreal object player (BP_..._C_..., BP_..._C)"
```

A field name that doesn't exist raises an error (catch it with `pcall` when you're unsure).

## Unity games (Mono and IL2CPP)

The `mono` functions work in both kinds of Unity game. The first call connects to the game's C#
runtime (loading MMOD's helper into the game; refused where anti-cheat runs). Paths can start
with `mono:` or `il2cpp:` in either. Class names are `Namespace.Class`, or just `Class` when only one
class has that name; nested classes are `Outer+Inner`.

| Function | |
|---|---|
| `mono.isMono()` | true for a Unity game (Mono or IL2CPP) |
| `mono.connect()` | connects now (otherwise the first call does) |
| `mono.find(class [, assembly])` | `{name=, assembly=, parent=, isStruct=, vtable=, staticData=, fields={ {name=, type=, offset=, static=, const=}, ... }, methods={ {name=, parameters=, returns=, static=}, ... } }`, or `nil, reason` |
| `mono.classes([text [, assembly]])` | the full names of classes whose name contains `text` |
| `mono.read(path)` | numbers and booleans as Lua values, strings as text, objects as their address; nil if null |
| `mono.write(path, value)` | numbers and booleans |
| `mono.address(path)` | the field's address, or `nil, reason` |
| `mono.instances(class [, max])` | the addresses of the class's objects in memory (default at most 100) |
| `mono.method("Class:Method")` | the address of the method's compiled code (it's compiled first if it hasn't run) |
| `mono.call("Class:Method", ...)` | runs one of the game's static C# methods on its main thread (Unity games, Mono or IL2CPP), with the arguments as text (numbers, booleans, strings; `nil` for null; Unity objects by name, e.g. an item prefab; a class's full name for a `System.Type`, e.g. `mono.callOn("Player", "UnityEngine.GameObject:AddComponent(System.Type)", "UnityEngine.Light")`): what it returned as text (`""` for void), or `nil, reason`. When it returned an object, a second value is where it is, `"object:<hex>"`, to call on or pass on next (`local text, light = mono.callOn(...)`) |
| `mono.callOn(object, "Class:Method", ...)` | the same for a method that isn't static, called on `object`: `"object:<hex>"`, a `mono:` path to a field holding it (e.g. `"mono:Game.GameManager.instance.player"`, read each time), or a Unity object's name (when several objects have that name, one that's switched on in the scene is picked). A struct's method (a Vector3's): a `mono:` path to the struct field (it runs on it there, so it can change it), or its fields as numbers (`"1,2,3"`: a copy) |
| `mono.source(class [, method])` | Mono games: the class's (or one method's) C# source, decompiled from the game's assembly on disk (needs the .NET runtime), or `nil, reason` |
| `mono.rename(target, name)` | obfuscated games: names a class (`"Class_SDM0EEAA"`), field (`"Class_SDM0EEAA.float_TV0A51PW"`) or method (`"Class_SDM0EEAA:Method_NDK6YMDP"`) shown as a stand-in; saved with the project, and the stand-in keeps working. `""` goes back to the stand-in. `true`, or `nil, reason` |
| `mono.methodAt(address)` | the C# method some code belongs to (`"Namespace.Class.Method"`), where it starts, and how many other methods share that code (IL2CPP merges methods whose code is identical, so the name is then one of several; `nil` while MMOD is still indexing) |

Paths start at a class's static field and follow fields from there: object fields are followed,
struct fields are entered, and `[i]` picks an element of an array or `List`. The `mono:` in front
is optional here. A path can also start at an object found with `mono.instances`:
`"mono:object:" .. string.format("%X", address) .. ".health"`. Properties are found by their name
too (`IsOwner` reads `<IsOwner>k__BackingField`).

```lua
local players = mono.read("GameProgressionManager.allP")            -- a List<PlayerNetworking>
print(mono.read("GameProgressionManager.allP[0].health.maxHealth"))  -- 100
mono.write("GameProgressionManager.allP[0].health.maxHealth", 250)
for _, at in ipairs(mono.instances("PlayerHealth")) do
  print(string.format("%X", at), mono.read(string.format("mono:object:%X.IsOwner", at)))
end
print(mono.methodAt(mono.method("PlayerHealth:FixedUpdate")))         -- PlayerHealth.FixedUpdate
```

In Auto Assembler scripts, write a method as a quoted name: `"mono:PlayerHealth:FixedUpdate"+1A:`.

## Unity scenes

After `mono.connect()` (or with the Unity tab connected): the loaded scenes' objects, like the
Unity tab's Scene page. Objects are `{id=, name=, active=, children=, scene=}`.

| Function | What it does |
|---|---|
| `unity.scene()` | the loaded scenes' top-level objects |
| `unity.children(id)` | an object's children |
| `unity.all([levels])` | every shown (active) object down to `levels` (3) below the top, in one call: nearest the top first, at most 4000 |
| `unity.player()` | the player's object, as the map finds it (tagged Player, else what the main camera is part of); or `nil, reason` |
| `unity.position(id)` | its world position `x, y, z` |
| `unity.setPosition(id, x, y, z)`, `unity.setActive(id, on)` | moves it, or hides/shows it with its children; `true`, or `nil, reason` |

## Decompiling

| Function | |
|---|---|
| `decompile(address)` | the function containing `address` as C (Ghidra's decompiler), or `nil, reason` |
| `findReferences(address [, module [, max]])` | code that calls, jumps to, reads, writes or takes the address of `address`, searched in one module (default: the one holding `address`): `{ {address=, kind=, text=}, ... }`, kind `"call"`, `"jump"`, `"read"`, `"write"` or `"address"` |
| `findStrings(text [, module [, max]])` | text strings (ASCII or UTF-16) containing `text` in a module (default: the game's EXE): `{ {address=, text=, wide=}, ... }` |

```lua
print(decompile("Game.exe+1A2B0"))                 -- any address inside the function
print(decompile("mono:PlayerHealth:FixedUpdate"))   -- a C# method in a Unity game
for _, s in ipairs(findStrings("Game Over")) do     -- the code behind a message
  for _, r in ipairs(findReferences(s.address)) do print(r.kind, string.format("%X", r.address)) end
end
```

## Scanning

```lua
local count = scan.first("int32", "exact", 100)    -- or "unknown", "bigger", "between", ...
-- change the value in the game, then:
count = scan.next("decreased")                     -- "exact", "increased_by", "changed", ...
for _, address in ipairs(scan.results(10)) do print(string.format("0x%X", address)) end
```

`scan.count()` and `scan.reset()` too. Lua has its own scanner, separate from the Scanner tab's.
Scripts run in MMOD's window, so a scan (or an `aobScan` of all memory) in a big game pauses the
window until it's done, usually a few seconds; `aobScan(pattern, module)` on one module is quick.

## Code

| Function | |
|---|---|
| `aobScan(pattern [, module])` | addresses where the bytes match (`"89 01 ?? C3"`), all memory or one module, up to 1000 |
| `aobScanModule(module, pattern)` | the same, Cheat Engine's argument order |
| `assemble(code [, address])` | a table of bytes, or `nil, problem` (normal syntax: `0x` for hex) |
| `disassemble(address)` | `text, length`; with a count, `{ {address=, text=, length=}, ... }` |
| `autoAssemble(script [, disable [, name]])` | runs a script's [ENABLE] (or [DISABLE]) part; `true` or `false, problem` |

```lua
local script = [[
[ENABLE]
aobscanmodule(patch, "Game.exe", 89 01 ?? C3)
registersymbol(patch)
patch:
  nop 2
[DISABLE]
patch:
  db 89 01
unregistersymbol(patch)
]]
assert(autoAssemble(script))
function onDisable() autoAssemble(script, true) end
```

## The address list

| Function | |
|---|---|
| `addressList.count()` | |
| `addressList.get(indexOrDescription)` | `{index=, description=, address=, type=, value=, frozen=}` (index from 1) |
| `addressList.getValue(indexOrDescription)` | the current value (a number when it is one) |
| `addressList.setValue(indexOrDescription, value)` | writes it to the game |
| `addressList.setFrozen(indexOrDescription [, frozen])` | freezes (or with `false`, unfreezes) it |
| `addressList.add(target, type, description)` | adds an address, pointer chain or Unreal path; returns its index |

Descriptions are matched without regard to case.

## Game speed (the speedhack)

| Function | |
|---|---|
| `setSpeed(x)` | the game's clocks run at x times normal speed (0.01 to 20; 1 = normal); MMOD's helper goes into the game the first time (refused if anti-cheat is running) |
| `getSpeed()` | the current speed |

Cheat Engine's names `speedhack_setSpeed` and `speedhack_getSpeed` work too. In Unreal games,
`unreal.setGameSpeed(x)` changes the world's time dilation instead. An agent's script that changes
the speed has it put back by undo.

## Timers, hotkeys and time

```lua
local t = createTimer(100, function()   -- every 100 ms (at least 10)
  if readInteger("Game.exe+1A2B0") < 50 then writeInteger("Game.exe+1A2B0", 100) end
end)
t:stop()            -- or t:setInterval(500), t:isActive()

createHotkey("Ctrl+F5", function() print("pressed") end)   -- also F1-F24, A-Z, 0-9,
-- Numpad0-9, Shift, Alt, Insert, Delete, Home, End, PageUp, PageDown, arrows, Space, Enter,
-- and the punctuation keys by their US-layout name: Minus, Equals, LeftBracket, RightBracket,
-- Backslash, Semicolon, Quote, Comma, Period, Slash, Backtick.
createHotkey("Pad Back+Pad A", function() print("controller") end)  -- controller buttons:
-- Pad A, B, X, Y, LB, RB, LT, RT, Back, Start, LS, RS, Up, Down, Left, Right (XInput)

function onDisable()  -- runs when the script is unticked (or stopped by undo)
  print("stopping")
end
```

Hotkeys fire only while the game has the keyboard focus, so pressing F6 in your browser does
nothing; `createHotkey("F6", fn, {anywhere = true})` makes one work in any window. `isKeyDown('Space')`
(or `'Ctrl+Q'`) says whether keys are held right now, also only while the game is in front (for
things that last as long as a key is held, from a timer). A timer or hotkey function that raises an error is stopped
and the error is shown in the log. `sleep(ms)` waits up to 2 seconds (it pauses MMOD's window
meanwhile, so keep it short); `getTickCount()` gives milliseconds since Windows started.
`print(...)` writes to the Scripts tab's log (and to the agent who ran the script).

## Starter scripts

**New → Lua script from a starter** has:

- **Hotkey: double game speed (Unreal):** F6 switches between normal and double speed.
- **Keep a value topped up:** a timer that keeps a value at a minimum.
- **Unreal: list the player's values:** every plain field of the player with its value.
- **Read a pointer chain:** follows a chain and prints the value.
- **Patch code found by bytes (AOB):** an Auto Assembler patch from Lua, undone on untick.
