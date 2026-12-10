#pragma once

// Calling Unreal Engine functions in a running game (Unreal tab > Console): console commands
// through KismetSystemLibrary.ExecuteConsoleCommand, and putting back a console the game left out.
//
// Everything is worked out from outside the game first, read-only: where UObject::ProcessEvent is
// (the one function in UObject's vtable that tests a UFunction's FUNC_Native flag through its
// second argument; exactly one must be found), the function, and its parameters' layout (from the
// engine's own reflection data). Then MMOD's helper makes the one call on the game thread
// (helper/unreal_call.hpp). Refused where anti-cheat runs (the helper isn't loaded there) and in
// 32-bit games.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/helper.hpp"
#include "mmod/core/unreal.hpp"

namespace mmod::unreal {

struct ProcessEventInfo {
    int slot = 0;                    // index in UObject's vtable
    Address code = 0;                // where it is (in the game's module)
    std::uint32_t flags_offset = 0;  // UFunction::FunctionFlags (NumParms, ParmsSize, ReturnValueOffset follow)
};

// Finds ProcessEvent. nullopt with *error if it can't be found unambiguously.
std::optional<ProcessEventInfo> find_process_event(const Reader& reader, const Process& process, std::string* error);

// Console commands that would take the game online (open <address>, travel, connect...): MMOD is for
// single-player games, so it doesn't run them. *why says so.
bool blocked_console_command(std::string_view command, std::string* why);

// Runs a console command in the game, as if typed into its console. Shipping games leave many
// commands out; those do nothing.
bool run_console_command(const Reader& reader, const Process& process, HelperConnection& helper,
                         const ProcessEventInfo& pe, std::string_view command, std::string* error);

struct ConsoleState {
    Address engine = 0;            // the GameEngine
    Address viewport = 0;          // GEngine->GameViewport (null in a menu-less moment)
    Address console = 0;           // GameViewport->ViewportConsole (null: the game left it out)
    std::vector<std::string> keys; // InputSettings' ConsoleKeys (e.g. "Tilde")
};
ConsoleState console_state(const Reader& reader, const Process& process);

// ---- Calling any function ----------------------------------------------------------------------

struct FunctionParam {
    std::string name;
    std::string type;          // FProperty class, e.g. "IntProperty", "StructProperty"
    std::int32_t offset = 0;   // in the parameter block
    std::int32_t size = 0;
    bool input = true;         // given by the caller (includes by-reference parameters)
    bool output = false;       // written by the function (out parameters and the return value)
    bool returned = false;     // the return value
    Property property;         // the FProperty, for struct fields, object classes and bool masks
};

struct UFunctionInfo {
    Address function = 0;
    std::string name;
    std::string owner;         // the class that has it
    std::uint32_t flags = 0;   // FunctionFlags
    bool is_static = false;
    std::int32_t parms_size = 0;
    std::vector<FunctionParam> params;  // parameters and the return value, in order
    // "SetHealth(IntProperty NewHealth) -> BoolProperty"
    std::string signature() const;
};

// The functions an object (or a class) has, its own class's first, then its parents'.
std::vector<UFunctionInfo> functions_of(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                        Address object_or_class);
// One by name (case-insensitive), or nullopt.
std::optional<UFunctionInfo> function_named(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                            Address object_or_class, std::string_view name);

// Calls `function` on `object` (static functions: on their class's default object, `object` is
// ignored) with one text per input parameter: numbers, true/false, text for strings, "null" or an
// object's address (hex) for objects, "x,y,z" for structs of numbers (a Vector). Returns what came
// back, e.g. "ReturnValue = true, Health = 87"; "" for nothing. nullopt with *error otherwise.
std::optional<std::string> call_function(const Reader& reader, const Process& process, HelperConnection& helper,
                                         const ProcessEventInfo& pe, Address object, const UFunctionInfo& function,
                                         const std::vector<std::string>& arguments, std::string* error);

// The same, giving back the parameter block after the call (for code that reads the results).
std::optional<std::vector<std::uint8_t>> call_function_raw(const Reader& reader, const Process& process,
                                                           HelperConnection& helper, const ProcessEventInfo& pe,
                                                           Address object, const UFunctionInfo& function,
                                                           const std::vector<std::string>& arguments, std::string* error);
// Several calls run together on the game's thread, with nothing drawn in between (e.g. hide the
// fog, take a picture, show the fog again). The parameters after each; stops at the first failure.
struct BatchCall {
    Address object = 0;
    UFunctionInfo function;
    std::vector<std::string> arguments;
};
std::optional<std::vector<std::vector<std::uint8_t>>> call_functions_together(
    const Reader& reader, HelperConnection& helper, const ProcessEventInfo& pe, const std::vector<BatchCall>& calls,
    std::string* error);

// ---- Positions (teleport) ----

struct Position {
    double x = 0, y = 0, z = 0;
    std::string text() const;  // "x,y,z" with full precision
};
// Where an actor is (K2_GetActorLocation), and moving it (K2_SetActorLocation, as a teleport: no
// sweep, no physics in between).
std::optional<Position> actor_location(const Reader& reader, const Process& process, HelperConnection& helper,
                                       const ProcessEventInfo& pe, Address actor, std::string* error);
bool set_actor_location(const Reader& reader, const Process& process, HelperConnection& helper,
                        const ProcessEventInfo& pe, Address actor, const Position& to, std::string* error);

// ---- The overhead map ----

struct MapActor {
    Address actor = 0;
    Position at;             // its root component's location (world, for actors not attached to another)
    std::string name;        // e.g. "BP_Door_C_12"
    std::string class_name;  // e.g. "BP_Door_C"
};
// The loaded world's actors and where they are, read from memory (nothing runs in the game). Actors
// without a place (managers at 0,0,0) are left out.
std::vector<MapActor> actor_positions(const Reader& reader, const Process& process, std::size_t max = 50000);
// An actor's location from memory (its root component's RelativeLocation): fast, for following the
// player on the map.
std::optional<Position> fast_location(const Reader& reader, const Process& process, Address actor);
// The height of the ground (anything solid) at x, y, between from_z and to_z, from the engine's
// own line trace (KismetSystemLibrary.LineTraceSingle on the Visibility channel).
std::optional<double> ground_height(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, double x, double y, double from_z, double to_z,
                                    std::string* error);
// The trace function, found once (slow: it means looking through every object; safe to do off the
// window's thread) and then used for each ground_height (fast).
struct GroundTrace {
    Address library = 0;  // KismetSystemLibrary
    UFunctionInfo function;
};
std::optional<GroundTrace> find_ground_trace(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                             std::string* error);
std::optional<double> ground_height(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, const GroundTrace& trace, double x, double y,
                                    double from_z, double to_z, std::string* error);
// The first solid thing on the line from `from` to `to` (the Visibility channel): where it was hit.
std::optional<Position> trace_line(const Reader& reader, const Process& process, HelperConnection& helper,
                                   const ProcessEventInfo& pe, const GroundTrace& trace, const Position& from,
                                   const Position& to, std::string* error);

// ---- The overhead camera (the map's Game view) ----

// A camera MMOD puts in the world above the player, looking straight down with a 90° view, whose
// pictures are drawn off screen (a SceneCapture2D into a render target) and saved for MMOD to show:
// the player's own view doesn't change. stop_overhead removes it.
struct OverheadCamera {
    Address camera = 0;     // the SceneCapture2D actor
    Address component = 0;  // its CaptureComponent2D
    Address target = 0;     // the render target it draws into
    int width = 0, height = 0;
    Position at;            // where the camera is
    Address rendering = 0;  // KismetRenderingLibrary
    std::optional<UFunctionInfo> capture, save;  // CaptureScene, ExportRenderTarget
};
std::optional<OverheadCamera> start_overhead(const Reader& reader, Process& process, HelperConnection& helper,
                                             const ProcessEventInfo& pe, const Position& at, int width, int height,
                                             std::string* error);
bool move_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   OverheadCamera& camera, const Position& at, std::string* error);
// Raw pictures: only the surfaces' own colours (no lighting, shadows, fog, effects or post
// processing; colours are linear, so they want brightening for the screen), or the game as it looks.
bool set_overhead_raw(const Reader& reader, Process& process, const OverheadCamera& camera, bool raw);
// Brighter or darker pictures: the capture's exposure bias (in stops, e.g. 2 = four times as bright).
bool set_overhead_exposure(const Reader& reader, Process& process, const OverheadCamera& camera, double bias);
// Draws a picture into the camera's render target (the GPU does it over the next frame or so).
bool overhead_draw(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& camera, std::string* error);
// Has the game save the render target as folder/file (a PNG). Done a frame or more after
// overhead_draw, the game doesn't wait for the GPU.
bool overhead_save(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& camera, const std::string& folder, const std::string& file, std::string* error);
// Both at once: takes a picture now and has the game save it as folder/file (a PNG).
bool capture_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      const OverheadCamera& camera, const std::string& folder, const std::string& file, std::string* error);
bool stop_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& camera, std::string* error);
// What's at a point of the camera's picture (u, v from 0 to 1 across and down; aspect = width /
// height): the first solid thing along the ray from the camera through it.
std::optional<Position> pick_overhead(const Reader& reader, const Process& process, HelperConnection& helper,
                                      const ProcessEventInfo& pe, const GroundTrace& trace, const OverheadCamera& camera,
                                      double u, double v, double aspect, std::string* error);

// ---- The free camera (photo mode) ----

// A camera MMOD puts in the world where the player is, which the game is shown through while the
// player holds still (its movement set to None); turned with the mouse as the player's view is
// (the controller's ControlRotation), moved with move_free_camera. stop_free_camera puts the
// player's own view and movement back and removes the camera.
struct FreeCamera {
    Address camera = 0;      // the CameraActor
    Address controller = 0;  // the player's controller
    Address pawn = 0;
    Address movement = 0;    // its CharacterMovementComponent (0: none)
    int movement_mode = -1;  // what it was (-1: not changed)
    Position at;
};
std::optional<FreeCamera> start_free_camera(const Reader& reader, const Process& process, HelperConnection& helper,
                                            const ProcessEventInfo& pe, std::string* error);
// Where the player looks now (the controller's ControlRotation: pitch, yaw, roll in degrees).
std::optional<Position> view_rotation(const Reader& reader, const Process& process, const FreeCamera& camera);
bool move_free_camera(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      FreeCamera& camera, const Position& at, const Position& rotation, std::string* error);
bool stop_free_camera(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      const FreeCamera& camera, std::string* error);

// ---- Spawning ----

// The classes that can be put in the world now: loaded Actor classes (native and Blueprint, by
// name) whose name contains `text` (case-insensitive), sorted. At most `max`. (Abstract classes
// are listed too; the game refuses to make those.)
std::vector<std::string> spawnable_classes(const Reader& reader, std::string_view text, std::size_t max);
// Puts a new actor of class `class_name` (a loaded class's name, or a class's path such as
// "/Game/Items/BP_Torch.BP_Torch_C", loaded first) in the world at `at`, turned by `yaw` degrees, the way
// the engine's own spawning does (BeginDeferredActorSpawnFromClass + FinishSpawningActor), moved
// out of the way of anything solid there. Returns the actor; remove_actor takes it out again.
std::optional<Address> spawn_actor(const Reader& reader, const Process& process, HelperConnection& helper,
                                   const ProcessEventInfo& pe, std::string_view class_name, const Position& at, double yaw,
                                   std::string* error);
// The same with a class (e.g. from load_class).
std::optional<Address> spawn_actor_class(const Reader& reader, const Process& process, HelperConnection& helper,
                                         const ProcessEventInfo& pe, Address actor_class, const Position& at, double yaw,
                                         std::string* error);
bool remove_actor(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                  Address actor, std::string* error);
// Every Blueprint class in the game, loaded or not, from the engine's asset registry (the game's
// list of its assets): "/Game/Items/BP_Torch.BP_Torch_C". Calls GetAllAssets once in the game.
std::vector<std::string> registry_classes(const Reader& reader, const Process& process, HelperConnection& helper,
                                          const ProcessEventInfo& pe, std::string* error);
// Loads a class by its path (as registry_classes gives it), the engine's way
// (KismetSystemLibrary.LoadClassAsset_Blocking); a class already loaded is just found.
std::optional<Address> load_class(const Reader& reader, const Process& process, HelperConnection& helper,
                                  const ProcessEventInfo& pe, std::string_view path, std::string* error);
// A place `distance` units in front of the player (where it looks, level), and its yaw.
std::optional<std::pair<Position, double>> in_front_of_player(const Reader& reader, const Process& process,
                                                              HelperConnection& helper, const ProcessEventInfo& pe,
                                                              double distance, std::string* error);

// ---- Photo tools for the free camera ----

// The free camera's lens: its field of view (degrees), and depth of field focused `focus` units
// (centimetres) away with aperture `fstop` (smaller: more blur); focus 0 switches depth of field
// off. Written into its CameraComponent (FieldOfView and PostProcessSettings), which the engine
// reads each frame. Games set to low effects may draw no depth of field.
bool set_free_camera_lens(const Reader& reader, Process& process, const FreeCamera& camera, double fov, double focus,
                          double fstop, std::string* error);
std::optional<double> free_camera_fov(const Reader& reader, const Process& process, const FreeCamera& camera);

// The sun: the world's directional lights that can move, each with the rotation it had (pitch,
// yaw, roll), so it can be put back. Games that move their own sun (a day and night cycle) set it
// again each frame; then the sun can't be held.
struct SunLight {
    Address actor = 0;
    Position rotation;
};
std::vector<SunLight> find_suns(const Reader& reader, const Process& process, HelperConnection& helper,
                                const ProcessEventInfo& pe, std::string* error);
// Points the suns `height` degrees above the horizon (90: straight down), from `direction`
// degrees around (0 to 360).
bool set_suns(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
              const std::vector<SunLight>& suns, double height, double direction, std::string* error);
bool restore_suns(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                  const std::vector<SunLight>& suns, std::string* error);
// How many of the suns still point where set_suns put them (within a few degrees): a moment
// later, the ones a game turns itself (a day cycle) have moved again.
int suns_held(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
              const std::vector<SunLight>& suns, double height, double direction);

// ---- Fly and through walls ----

struct MoveState {
    bool flying = false;     // CharacterMovement's MovementMode is Flying
    bool collision = true;   // the actor collides (GetActorEnableCollision)
};
std::optional<MoveState> move_state(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, Address pawn, std::string* error);
// Fly (CharacterMovementComponent.SetMovementMode: Flying, or back to Walking) and walk through
// walls (SetActorEnableCollision). The player keeps flying where it looks, like the engine's own
// "fly" command. Through walls always flies too (walking without collision would fall through the
// floor).
bool set_move_state(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                    Address pawn, const MoveState& state, std::string* error);
// Up or down while flying, for games whose flying only goes where the player walks (not where it
// looks): sets the vertical part of CharacterMovement's Velocity to direction (-1..1) times its
// MaxFlySpeed, written in memory (nothing runs in the game). Called again and again while a key
// is held; the engine's own movement still sweeps, so walls and floors still stop the player.
bool push_vertical(const Reader& reader, Process& process, Address pawn, double direction, std::string* error);

// Creates the in-game console (GameplayStatics.SpawnObject of GEngine's ConsoleClass inside the
// viewport) and makes it the viewport's console, if it has none. Returns what happened, for people.
std::optional<std::string> unlock_console(const Reader& reader, const Process& process, HelperConnection& helper,
                                          const ProcessEventInfo& pe, std::string* error);

}  // namespace mmod::unreal
