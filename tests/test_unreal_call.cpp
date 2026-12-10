// Calling Unreal functions: on the practice program's fake Unreal, which has a stand-in for
// ProcessEvent laid out like Unreal 5.4's (slot 77, FunctionFlags at 0xB0) and the two functions MMOD
// calls. This tests finding them, the parameters, the helper's call and the console's put-back; it
// can't test that the finder works on every real game (that was checked on a real one by hand).

#include <filesystem>
#include <map>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/helper.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/core/live_view.hpp>
#include <mmod/core/unreal_call.hpp>

#include <regex>
#include <string>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;

TEST_CASE("Unreal console commands and the in-game console, through ProcessEvent") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    INFO(error);
    REQUIRE(reader);

    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    INFO(error);
    REQUIRE(pe);
    CHECK(pe->slot == 77);
    CHECK(pe->flags_offset == 0xB0);

    // Online commands are never run.
    std::string why;
    CHECK(mmod::unreal::blocked_console_command("open 192.168.1.5", &why));
    CHECK_THAT(why, ContainsSubstring("single-player"));
    CHECK(mmod::unreal::blocked_console_command("  ServerTravel /Game/Map", nullptr));
    CHECK(mmod::unreal::blocked_console_command("", nullptr));
    CHECK_FALSE(mmod::unreal::blocked_console_command("stat fps", nullptr));
    CHECK_FALSE(mmod::unreal::blocked_console_command("opengl", nullptr));
    // Every part of a chained line is checked, and command files aren't run.
    CHECK(mmod::unreal::blocked_console_command("stat fps | open 10.0.0.1", nullptr));
    CHECK(mmod::unreal::blocked_console_command("exec cheats.txt", &why));
    CHECK_THAT(why, ContainsSubstring("exec"));
    CHECK_FALSE(mmod::unreal::blocked_console_command("stat fps | stat unit", nullptr));

    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(helper);

    // A command reaches the engine's ExecuteConsoleCommand with its text.
    REQUIRE(mmod::unreal::run_console_command(*reader, process, *helper, *pe, "stat fps", &error));
    const std::regex line(R"(unreal console command at 0x([0-9A-Fa-f]+))");
    std::smatch m;
    const std::string output = target.output();
    REQUIRE(std::regex_search(output, m, line));
    const auto at = static_cast<mmod::Address>(std::stoull(m[1].str(), nullptr, 16));
    wchar_t ran[32] = {};
    process.read(at, ran, sizeof(ran) - sizeof(wchar_t));
    CHECK(std::wstring(ran) == L"stat fps");
    CHECK_FALSE(mmod::unreal::run_console_command(*reader, process, *helper, *pe, "connect 1.2.3.4", &error));

    // The game left its console out: it's made, given to the viewport, and not made twice.
    auto state = mmod::unreal::console_state(*reader, process);
    REQUIRE(state.engine);
    REQUIRE(state.viewport);
    CHECK_FALSE(state.console);
    const auto made = mmod::unreal::unlock_console(*reader, process, *helper, *pe, &error);
    INFO(error);
    REQUIRE(made);
    CHECK_THAT(*made, ContainsSubstring("Made the game's console"));
    CHECK_THAT(*made, ContainsSubstring("No key"));
    state = mmod::unreal::console_state(*reader, process);
    REQUIRE(state.console);
    CHECK(reader->is_a(state.console, "Console"));
    CHECK(reader->outer_of(state.console) == state.viewport);
    const auto again = mmod::unreal::unlock_console(*reader, process, *helper, *pe, &error);
    REQUIRE(again);
    CHECK_THAT(*again, ContainsSubstring("already has"));
    CHECK(target.running());
}

TEST_CASE("calling any Unreal function: listing, arguments and what comes back") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    const mmod::Address pawn = reader->player_pawn();
    REQUIRE(pawn);

    // The player's functions: AddHealth with its parameter and return value (not its local).
    const auto add = mmod::unreal::function_named(*reader, process, *pe, pawn, "addhealth");
    REQUIRE(add);
    CHECK(add->owner == "BP_TestCharacter_C");
    CHECK(add->signature() == "AddHealth(Float Amount) -> Float");
    CHECK_FALSE(add->is_static);
    REQUIRE(add->params.size() == 2);
    CHECK(add->params[0].input);
    CHECK(add->params[1].returned);

    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const auto result = mmod::unreal::call_function(*reader, process, *helper, *pe, pawn, *add, {"12.5"}, &error);
    INFO(error);
    REQUIRE(result);
    CHECK(*result == "ReturnValue = 100");
    CHECK(process.read<float>(pawn + 0x400).value_or(0) == 100.0f);

    // Wrong arguments are refused before anything runs.
    CHECK_FALSE(mmod::unreal::call_function(*reader, process, *helper, *pe, pawn, *add, {}, &error));
    CHECK_THAT(error, ContainsSubstring("takes 1 argument"));
    CHECK_FALSE(mmod::unreal::call_function(*reader, process, *helper, *pe, pawn, *add, {"lots"}, &error));
    CHECK_THAT(error, ContainsSubstring("isn't a number"));
    CHECK(process.read<float>(pawn + 0x400).value_or(0) == 100.0f);
    CHECK(target.running());
}

TEST_CASE("teleport: where an actor is, and moving it") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    const mmod::Address pawn = reader->player_pawn();
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const auto at = mmod::unreal::actor_location(*reader, process, *helper, *pe, pawn, &error);
    INFO(error);
    REQUIRE(at);
    CHECK(at->x == 100.0);
    CHECK(at->y == 200.0);
    CHECK(at->z == 300.0);
    CHECK(at->text() == "100,200,300");
    REQUIRE(mmod::unreal::set_actor_location(*reader, process, *helper, *pe, pawn, {150.5, 200, 800}, &error));
    const auto moved = mmod::unreal::actor_location(*reader, process, *helper, *pe, pawn, &error);
    REQUIRE(moved);
    CHECK(moved->x == 150.5);
    CHECK(moved->z == 800.0);
    // The Unreal tab and agents find the functions on the player through its parents (Actor).
    const auto set = mmod::unreal::function_named(*reader, process, *pe, pawn, "K2_SetActorLocation");
    REQUIRE(set);
    CHECK(set->owner == "Actor");
    CHECK(set->signature() == "K2_SetActorLocation(Struct NewLocation, Bool bSweep, Bool bTeleport) -> Bool");
}

TEST_CASE("overhead map: the world's actors, the player and the ground") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    // Read from memory: the actors in the level with a place (not the manager at 0,0,0, not a
    // class default).
    const auto actors = mmod::unreal::actor_positions(*reader, process);
    std::map<std::string, mmod::unreal::MapActor> byName;
    for (const auto& a : actors) byName[a.name] = a;
    CHECK(byName.size() == 4);
    REQUIRE(byName.contains("BP_Chest_C_9"));  // in a streamed-in level the world owns
    CHECK(byName["BP_Chest_C_9"].at.z == -500.0);
    CHECK_FALSE(byName.contains("BP_Chest_C_10"));  // another world's
    REQUIRE(byName.contains("BP_Chest_C_1"));
    CHECK(byName["BP_Chest_C_1"].class_name == "BP_Chest_C");
    CHECK(byName["BP_Chest_C_1"].at.x == 1000.0);
    CHECK(byName["BP_Chest_C_1"].at.y == 2000.0);
    CHECK(byName["StaticMeshActor_7"].at.y == -4000.0);
    CHECK_FALSE(byName.contains("GameManager_0"));
    CHECK_FALSE(byName.contains("Default__BP_Chest_C"));
    // The player, fast (no call into the game).
    const mmod::Address pawn = reader->player_pawn();
    const auto at = mmod::unreal::fast_location(*reader, process, pawn);
    REQUIRE(at);
    CHECK(at->x == 100.0);
    CHECK(at->z == 300.0);
    // The ground: the engine's line trace (the fake's ground is at 50 where |x| < 5000).
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const auto ground = mmod::unreal::ground_height(*reader, process, *helper, *pe, 1000, 2000, 5000, -20000, &error);
    INFO(error);
    REQUIRE(ground);
    CHECK(*ground == 50.0);
    CHECK_FALSE(mmod::unreal::ground_height(*reader, process, *helper, *pe, 9000, 0, 5000, -20000, &error));
    CHECK(error.find("Nothing solid") != std::string::npos);
    // The trace's signature, as the Call a function window shows it (the return value first).
    const auto trace = mmod::unreal::function_named(*reader, process, *pe, reader->find_class("KismetSystemLibrary"), "LineTraceSingle");
    REQUIRE(trace);
    CHECK(trace->signature().find("-> Bool, out Struct OutHit") != std::string::npos);
    // Found once, then used for each trace.
    const auto found = mmod::unreal::find_ground_trace(*reader, process, *pe, &error);
    REQUIRE(found);
    const auto again = mmod::unreal::ground_height(*reader, process, *helper, *pe, *found, -3000, 0, 5000, -20000, &error);
    REQUIRE(again);
    CHECK(*again == 50.0);
    // Moving the player shows on the map at once (it reads the same place).
    REQUIRE(mmod::unreal::set_actor_location(*reader, process, *helper, *pe, pawn, {1000, 2000, *ground + 120}, &error));
    const auto moved = mmod::unreal::fast_location(*reader, process, pawn);
    REQUIRE(moved);
    CHECK(moved->x == 1000.0);
    CHECK(moved->z == 170.0);
}

TEST_CASE("overhead camera: the map's game view") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const mmod::Address pawn = reader->player_pawn();
    const auto controllerField = reader->find_property(reader->class_of(pawn), "Controller");
    REQUIRE(controllerField);
    const mmod::Address controller = process.read<mmod::Address>(pawn + controllerField->offset).value_or(0);
    const auto viewField = reader->find_property(reader->class_of(controller), "ViewTargetForTests");
    REQUIRE(viewField);
    auto viewTarget = [&] { return process.read<mmod::Address>(controller + viewField->offset).value_or(0); };

    // On: a SceneCapture2D 25 m above the player looking straight down, drawing into a render
    // target of the asked size, only when asked; the player's own view doesn't change.
    auto camera = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {100, 200, 2800}, 64, 36, &error);
    INFO(error);
    REQUIRE(camera);
    CHECK(reader->class_name(camera->camera) == "SceneCapture2D");
    CHECK(viewTarget() == 0);
    REQUIRE(camera->target);
    CHECK(process.read<std::int32_t>(camera->target + 0x100).value_or(0) == 64);
    CHECK(process.read<mmod::Address>(camera->component + 0x110).value_or(0) == camera->target);  // TextureTarget
    CHECK(process.read<std::uint8_t>(camera->component + 0x118).value_or(0) == 2);                 // FinalColorLDR
    CHECK(process.read<float>(camera->component + 0x11C).value_or(0) == 90.0f);
    CHECK((process.read<std::uint8_t>(camera->component + 0x120).value_or(0xFF) & 3) == 0);  // not every frame
    // A picture, saved by the game where MMOD asks.
    REQUIRE(mmod::unreal::set_overhead_exposure(*reader, process, *camera, 3));
    CHECK(process.read<float>(camera->component + 0x140 + 4).value_or(0) == 3.0f);
    CHECK((process.read<std::uint8_t>(camera->component + 0x140).value_or(0) & 1) == 1);
    const auto folder = std::filesystem::temp_directory_path();
    std::filesystem::remove(folder / "mmod-test-overhead.bmp");
    REQUIRE(mmod::unreal::capture_overhead(*reader, process, *helper, *pe, *camera, folder.string(), "mmod-test-overhead.bmp", &error));
    CHECK(process.read<std::int32_t>(camera->component + 0x200).value_or(0) == 1);  // CaptureScene
    CHECK(std::filesystem::file_size(folder / "mmod-test-overhead.bmp") > 54);
    std::filesystem::remove(folder / "mmod-test-overhead.bmp");
    const auto at = mmod::unreal::fast_location(*reader, process, camera->camera);
    REQUIRE(at);
    CHECK(at->z == 2800.0);
    CHECK(process.read<float>(camera->camera + 0x4F0).value_or(0) == -90.0f);  // Pitch: straight down
    // What's in the middle of its picture: the ground below it.
    const auto trace = mmod::unreal::find_ground_trace(*reader, process, *pe, &error);
    REQUIRE(trace);
    const auto hit = mmod::unreal::pick_overhead(*reader, process, *helper, *pe, *trace, *camera, 0.5, 0.5, 16.0 / 9, &error);
    REQUIRE(hit);
    CHECK(hit->x == 100.0);
    CHECK(hit->z == 50.0);
    // Raw pictures (the surfaces' own colours) and the game's look again; effects left out of the
    // camera's pictures only.
    REQUIRE(mmod::unreal::set_overhead_raw(*reader, process, *camera, true));
    CHECK(process.read<std::uint8_t>(camera->component + 0x118).value_or(0) == 7);  // SCS_BaseColor
    REQUIRE(mmod::unreal::set_overhead_raw(*reader, process, *camera, false));
    CHECK(process.read<std::uint8_t>(camera->component + 0x118).value_or(0) == 2);
    // Moving it.
    REQUIRE(mmod::unreal::move_overhead(*reader, process, *helper, *pe, *camera, {600, 200, 4000}, &error));
    CHECK(mmod::unreal::fast_location(*reader, process, camera->camera)->x == 600.0);
    // Off: the camera and its render target gone.
    REQUIRE(mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *camera, &error));
    CHECK(process.read<std::uint8_t>(camera->camera + 0x4FC).value_or(0) == 1);
    CHECK(process.read<std::uint8_t>(camera->target + 0x108).value_or(1) == 0);  // left to the engine
}

TEST_CASE("live view: the map camera's pictures straight off the graphics card") {
    // The fake game draws with Direct3D 11, or 12 (both WARP), or with two Direct3D 11 devices
    // (the pictures drawn with one, frames presented with the other).
    const wchar_t* graphics = GENERATE(L"--d3d11", L"--d3d12", L"--d3d11two");
    INFO((graphics[6] == '2' ? "Direct3D 12" : graphics[7] ? "two Direct3D 11 devices" : "Direct3D 11"));
    TestTarget target(graphics);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    // The helper watches for a render target of this (odd) size before the camera makes it.
    const auto started = helper->request("live start 101 57", &error, std::chrono::seconds(10));
    INFO(error);
    REQUIRE(started);
    REQUIRE(started->rfind("ok ", 0) == 0);
    auto camera = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {100, 200, 2800}, 101, 57, &error);
    REQUIRE(camera);
    auto view = mmod::LiveView::open(started->substr(3), &error);
    REQUIRE(view);
    // The camera draws; the picture comes out of the graphics card at the end of a frame.
    mmod::LiveView::Frame frame;
    // Each drawing asked for by number: its picture comes marked with it (not an earlier one).
    for (int i = 1; i <= 100 && !frame.number; ++i) {
        mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *camera, &error);
        helper->request("live want " + std::to_string(i), &error, std::chrono::seconds(5));
        for (int wait = 0; wait < 30; ++wait) {  // a few frames on (the fake draws every 16 ms)
            Sleep(20);
            if (view->latest(0, &frame) && frame.drawing == static_cast<std::uint32_t>(i)) break;
            frame.number = 0;
        }
    }
    const auto status = helper->request("live status", &error, std::chrono::seconds(5));
    INFO(status.value_or(error));
    REQUIRE(frame.number > 0);
    CHECK(frame.width == 101);
    CHECK(frame.height == 57);
    // The fake's test colour, red first (the texture is blue first: swapped).
    const std::size_t middle = (static_cast<std::size_t>(28) * 101 + 50) * 4;
    CHECK(frame.rgba[middle] == 32);
    CHECK(frame.rgba[middle + 1] == 160);
    CHECK(frame.rgba[middle + 2] == 96);
    if (graphics[6] == '2') {
        // Direct3D 12: copied from the state the game left the target in (shader-readable: 0x80).
        REQUIRE(status);
        CHECK(status->find(" d3d12=1 state=128 ") != std::string::npos);
    }
    // Off: the camera out, the hooks out; the game carries on drawing.
    REQUIRE(mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *camera, &error));
    const auto stopped = helper->request("live stop", &error, std::chrono::seconds(10));
    REQUIRE(stopped);
    CHECK(*stopped == "ok");
    Sleep(100);
    CHECK(target.running());
    {
        // On again: the watching starts over, and pictures come as before.
        const auto again = helper->request("live start 101 57", &error, std::chrono::seconds(10));
        REQUIRE(again);
        REQUIRE(again->rfind("ok ", 0) == 0);
        auto camera2 = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {100, 200, 2800}, 101, 57, &error);
        REQUIRE(camera2);
        auto view2 = mmod::LiveView::open(again->substr(3), &error);
        REQUIRE(view2);
        mmod::LiveView::Frame frame2;
        for (int i = 1; i <= 100 && !frame2.number; ++i) {
            mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *camera2, &error);
            helper->request("live want " + std::to_string(i), &error, std::chrono::seconds(5));
            for (int wait = 0; wait < 30; ++wait) {
                Sleep(20);
                if (view2->latest(0, &frame2) && frame2.drawing == static_cast<std::uint32_t>(i)) break;
                frame2.number = 0;
            }
        }
        CHECK(frame2.number > 0);
        REQUIRE(mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *camera2, &error));
        CHECK(helper->request("live stop", &error, std::chrono::seconds(10)).value_or("") == "ok");
        Sleep(100);
        CHECK(target.running());
    }
    CHECK(helper->unload(process, &error));  // the helper can leave with the game still drawing
    Sleep(200);
    CHECK(target.running());
}

TEST_CASE("free camera: the game seen through a camera while the player holds still") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const mmod::Address pawn = reader->player_pawn();
    const auto movementField = reader->find_property(reader->class_of(pawn), "CharacterMovement");
    const mmod::Address movement = process.read<mmod::Address>(pawn + movementField->offset).value_or(0);
    auto camera = mmod::unreal::start_free_camera(*reader, process, *helper, *pe, &error);
    INFO(error);
    REQUIRE(camera);
    const auto viewField = reader->find_property(reader->class_of(camera->controller), "ViewTargetForTests");
    REQUIRE(viewField);
    CHECK(process.read<mmod::Address>(camera->controller + viewField->offset).value_or(0) == camera->camera);
    CHECK(reader->class_name(camera->camera) == "CameraActor");
    CHECK(process.read<std::uint8_t>(movement + 0x201).value_or(9) == 0);  // the player holds still (MOVE_None)
    const auto look = mmod::unreal::view_rotation(*reader, process, *camera);
    REQUIRE(look);
    CHECK(look->x == -10.0);  // pitch
    CHECK(look->y == 45.0);   // yaw
    REQUIRE(mmod::unreal::move_free_camera(*reader, process, *helper, *pe, *camera, {500, 600, 700}, *look, &error));
    CHECK(mmod::unreal::fast_location(*reader, process, camera->camera)->x == 500.0);
    CHECK(process.read<float>(camera->camera + 0x4F0 + 4).value_or(0) == 45.0f);  // turned as the player looks
    // The lens: field of view, then depth of field on (focus and aperture) and off again.
    CHECK(mmod::unreal::free_camera_fov(*reader, process, *camera) == 90.0);
    REQUIRE(mmod::unreal::set_free_camera_lens(*reader, process, *camera, 60, 350, 2.8, &error));
    const mmod::Address lens = process.read<mmod::Address>(camera->camera + 0x2B0).value_or(0);
    REQUIRE(lens);
    CHECK(process.read<float>(lens + 0x200).value_or(0) == 60.0f);
    CHECK(process.read<std::uint8_t>(lens + 0x300).value_or(0) == 3);  // both overrides on
    CHECK(process.read<float>(lens + 0x310).value_or(0) == 350.0f);
    CHECK(process.read<float>(lens + 0x314).value_or(0) == 2.8f);
    REQUIRE(mmod::unreal::set_free_camera_lens(*reader, process, *camera, 300, 0, 2.8, &error));
    CHECK(process.read<float>(lens + 0x200).value_or(0) == 170.0f);  // as wide as it goes
    CHECK(process.read<std::uint8_t>(lens + 0x300).value_or(9) == 0);
    REQUIRE(mmod::unreal::stop_free_camera(*reader, process, *helper, *pe, *camera, &error));
    CHECK(process.read<mmod::Address>(camera->controller + viewField->offset).value_or(0) == pawn);
    CHECK(process.read<std::uint8_t>(movement + 0x201).value_or(0) == 1);  // walking again
    CHECK(process.read<std::uint8_t>(camera->camera + 0x4FC).value_or(0) == 1);  // gone
}

TEST_CASE("spawning: an actor class put in the world in front of the player, and taken out") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    const auto classes = mmod::unreal::spawnable_classes(*reader, "camera", 20);
    CHECK(std::find(classes.begin(), classes.end(), "CameraActor") != classes.end());
    CHECK(std::find(classes.begin(), classes.end(), "Actor") == classes.end());
    CHECK(mmod::unreal::spawnable_classes(*reader, "TestStats", 20).empty());  // a struct, not an actor
    const auto front = mmod::unreal::in_front_of_player(*reader, process, *helper, *pe, 200, &error);
    INFO(error);
    REQUIRE(front);
    CHECK(front->second == 45.0);  // where the player looks
    const auto actor = mmod::unreal::spawn_actor(*reader, process, *helper, *pe, "CameraActor", front->first, front->second, &error);
    REQUIRE(actor);
    CHECK(reader->class_name(*actor) == "CameraActor");
    const auto at = mmod::unreal::fast_location(*reader, process, *actor);
    REQUIRE(at);
    CHECK(std::abs(at->x - front->first.x) < 0.01);
    CHECK_FALSE(mmod::unreal::spawn_actor(*reader, process, *helper, *pe, "NoSuchThing", front->first, 0, &error));
    CHECK(error.find("no loaded class") != std::string::npos);
    REQUIRE(mmod::unreal::remove_actor(*reader, process, *helper, *pe, *actor, &error));
    CHECK(process.read<std::uint8_t>(*actor + 0x4FC).value_or(0) == 1);  // gone
    // By path: a class that's loaded already is just found (one that isn't is loaded first).
    const auto byPath = mmod::unreal::spawn_actor(*reader, process, *helper, *pe, "/Script/Engine.CameraActor", front->first, 0, &error);
    REQUIRE(byPath);
    CHECK(reader->class_name(*byPath) == "CameraActor");
    CHECK(mmod::unreal::remove_actor(*reader, process, *helper, *pe, *byPath, &error));
    // Not an actor: refused.
    CHECK_FALSE(mmod::unreal::spawn_actor(*reader, process, *helper, *pe, "/Script/Engine.TestStats", front->first, 0, &error));
    // The made-up game has no asset registry: said so.
    CHECK(mmod::unreal::registry_classes(*reader, process, *helper, *pe, &error).empty());
    CHECK(error.find("asset list") != std::string::npos);
}

TEST_CASE("fly: going up and down (the movement's velocity)") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const mmod::Address pawn = reader->player_pawn();
    const auto movementField = reader->find_property(reader->class_of(pawn), "CharacterMovement");
    REQUIRE(movementField);
    const mmod::Address movement = process.read<mmod::Address>(pawn + movementField->offset).value_or(0);
    REQUIRE(movement);
    REQUIRE(mmod::unreal::push_vertical(*reader, process, pawn, 1.0, &error));
    CHECK(process.read<float>(movement + 0x100 + 8).value_or(0) == 800.0f);  // Velocity.Z = MaxFlySpeed
    REQUIRE(mmod::unreal::push_vertical(*reader, process, pawn, -1.0, &error));
    CHECK(process.read<float>(movement + 0x100 + 8).value_or(0) == -800.0f);
    CHECK(process.read<float>(movement + 0x100).value_or(1) == 0.0f);  // sideways untouched
    REQUIRE(mmod::unreal::push_vertical(*reader, process, pawn, 0.0, &error));
    // Something that isn't a Character can't.
    CHECK_FALSE(mmod::unreal::push_vertical(*reader, process, reader->world(), 1.0, &error));
}

TEST_CASE("fly and through walls") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const auto pe = mmod::unreal::find_process_event(*reader, process, &error);
    REQUIRE(pe);
    const mmod::Address pawn = reader->player_pawn();
    auto helper = mmod::HelperConnection::load(process, modules, MMOD_HELPER_PATH_W, &error);
    REQUIRE(helper);
    auto state = mmod::unreal::move_state(*reader, process, *helper, *pe, pawn, &error);
    INFO(error);
    REQUIRE(state);
    CHECK_FALSE(state->flying);
    CHECK(state->collision);
    REQUIRE(mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {true, false}, &error));
    state = mmod::unreal::move_state(*reader, process, *helper, *pe, pawn, &error);
    REQUIRE(state);
    CHECK(state->flying);
    CHECK_FALSE(state->collision);
    REQUIRE(mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {false, true}, &error));
    state = mmod::unreal::move_state(*reader, process, *helper, *pe, pawn, &error);
    REQUIRE(state);
    CHECK_FALSE(state->flying);
    CHECK(state->collision);
    // Through walls alone still flies: walking without collision would fall through the floor.
    REQUIRE(mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {false, false}, &error));
    state = mmod::unreal::move_state(*reader, process, *helper, *pe, pawn, &error);
    REQUIRE(state);
    CHECK(state->flying);
    CHECK_FALSE(state->collision);
    REQUIRE(mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {false, true}, &error));
}
