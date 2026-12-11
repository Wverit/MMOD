// Development probe for MMOD's Unreal reader (read-only).
// Usage: MMOD-UEProbe <process name or PID> [object name to search for]

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <array>
#include <map>
#include <vector>
#include <cstdio>
#include <string>

#include <mmod/core/disasm.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/live_view.hpp>
#include <mmod/core/free_look.hpp>
#include <mmod/core/godot.hpp>
#include <thread>
#include <mmod/core/mono.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/core/unreal_call.hpp>
#include <mmod/core/trainer.hpp>
#include <mmod/core/unity_resources.hpp>

using mmod::Address;

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::printf("usage: MMOD-UEProbe <process name or PID> [search]\n");
        return 2;
    }
    if (argc >= 3 && std::wstring(argv[1]) == L"resources") {
        // A Unity game's Resources prefabs, read from its data folder argv[2].
        std::string why;
        const auto t = std::chrono::steady_clock::now();
        const auto paths = mmod::unity::resource_prefabs(argv[2], &why);
        std::printf("%zu prefab path(s) in %.0f ms%s%s\n", paths.size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(), why.empty() ? "" : ": ", why.c_str());
        for (std::size_t i = 0; i < paths.size() && (std::getenv("MMOD_PROBE_ALL") || i < 12); ++i) std::printf("  %s\n", paths[i].c_str());
        return 0;
    }
    if (argc >= 5 && std::wstring(argv[1]) == L"maketrainer") {
        // A trainer for checking the trainer's window: MMOD-Trainer.exe argv[2] made into argv[3],
        // for the game argv[4], with a few Lua cheats that only print.
        mmod::trainer::Spec spec;
        spec.title = "Practice program trainer";
        spec.process = argv[4];
        const char* names[] = {"Infinite health", "Fly", "Lots of money", "Slow motion"};
        const char* keys[] = {"F1", "F2", "Ctrl+F3", ""};
        for (int i = 0; i < 4; ++i) {
            mmod::trainer::Cheat c;
            c.kind = mmod::trainer::Cheat::Kind::Lua;
            c.name = names[i];
            c.hotkey = keys[i];
            c.script = std::string("print('") + names[i] + " on')";
            spec.cheats.push_back(c);
        }
        std::string why;
        const bool ok = mmod::trainer::make_trainer(argv[2], spec, argv[3], &why);
        std::printf("make_trainer: %s\n", ok ? "ok" : why.c_str());
        return ok ? 0 : 1;
    }
    std::uint32_t pid = 0;
    for (const auto& p : mmod::list_processes()) {
        if (_wcsicmp(p.name.c_str(), argv[1]) == 0 || std::to_wstring(p.pid) == argv[1]) pid = p.pid;
    }
    if (!pid) {
        std::printf("process not found\n");
        return 1;
    }
    mmod::Process process;
    try {
        process = mmod::Process::open(pid);
    } catch (const std::exception& e) {
        std::printf("can't open: %s\n", e.what());
        return 1;
    }
    const mmod::ModuleMap modules(process.modules());

    if (argc >= 3 && std::wstring(argv[2]) == L"godot") {
        // Godot (read-only): the version, the scene tree (argv[3] levels deep, default 3), and the
        // nodes of the classes a free camera, map or teleport would use.
        std::string version, why;
        std::printf("is godot: %s (%s)\n", mmod::godot::is_godot(process, modules, &version) ? "yes" : "no", version.c_str());
        const auto t = std::chrono::steady_clock::now();
        auto reader = mmod::godot::Reader::attach(process, modules, &why);
        if (!reader) return std::printf("attach: %s\n", why.c_str()), 1;
        std::printf("attached in %.0f ms: %s, %zu objects\n",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(),
                    reader->engine_name().c_str(), reader->object_count());
        const int depth = argc >= 4 ? _wtoi(argv[3]) : 3;
        std::map<std::string, int> classes;
        std::vector<std::pair<Address, int>> todo{{reader->root(), 0}};
        int shown = 0;
        while (!todo.empty()) {
            const auto [node, level] = todo.back();
            todo.pop_back();
            const std::string cls = reader->class_name(node);
            ++classes[cls];
            if (level <= depth && shown++ < 200) std::printf("%*s%s (%s)\n", level * 2, "", reader->node_name(node).c_str(), cls.c_str());
            const auto kids = reader->children(node);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) todo.push_back({*it, level + 1});
        }
        std::printf("classes in the tree:\n");
        for (const auto& [cls, n] : classes) {
            if (cls.find("Camera") != std::string::npos || cls.find("Body") != std::string::npos || cls == "Node3D" ||
                cls.find("Light") != std::string::npos || cls.find("Viewport") != std::string::npos || cls == "Window") {
                std::printf("  %s: %d\n", cls.c_str(), n);
            }
        }
        for (const Address cam : reader->find_nodes("camera", 10)) {
            std::printf("camera-named node: %s (%s)\n", reader->node_path(cam).c_str(), reader->class_name(cam).c_str());
        }
        return 0;
    }
    if (argc >= 5 && std::wstring(argv[2]) == L"godotpoke") {
        // Godot spike: the transform (12 floats) at address argv[3] moved up argv[4] units, written
        // again every frame for MMOD_PROBE_HOLD ms (default 3000), then put back as it was.
        const Address at = std::wcstoull(argv[3], nullptr, 16);
        std::array<float, 12> was{};
        if (process.read(at, was.data(), 48) != 48) return std::printf("can't read\n"), 1;
        auto moved = was;
        moved[10] += static_cast<float>(_wtof(argv[4]));
        const char* hold = std::getenv("MMOD_PROBE_HOLD");
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(hold ? std::atoi(hold) : 3000);
        int writes = 0, changedBack = 0;
        while (std::chrono::steady_clock::now() < until) {
            std::array<float, 12> now{};
            process.read(at, now.data(), 48);
            if (writes && now != moved) ++changedBack;
            process.write(at, moved.data(), 48);
            ++writes;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        process.write(at, was.data(), 48);
        std::printf("%d writes; the game changed it back %d times; put back\n", writes, changedBack);
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"godotcam") {
        // Godot spike (read-only): the transforms (basis + origin, 12 floats) inside node argv[3],
        // then every other place in the game's memory holding the first one.
        std::string why;
        auto reader = mmod::godot::Reader::attach(process, modules, &why);
        if (!reader) return std::printf("attach: %s\n", why.c_str()), 1;
        const std::string path(argv[3], argv[3] + std::wcslen(argv[3]));
        const Address node = reader->find_node(path);
        if (!node) return std::printf("no node %s\n", path.c_str()), 1;
        std::printf("%s at %llX (%s)\n", path.c_str(), static_cast<unsigned long long>(node), reader->class_name(node).c_str());
        std::vector<std::uint8_t> bytes(4096);
        bytes.resize(process.read(node, bytes.data(), bytes.size()));
        auto isTransform = [](const float* f) {
            for (int i = 0; i < 12; ++i) if (!std::isfinite(f[i]) || std::abs(f[i]) > 1e6) return false;
            for (int c = 0; c < 3; ++c) {  // basis columns about unit length (scale 1)
                const double len = std::sqrt(f[c] * f[c] + f[3 + c] * f[3 + c] + f[6 + c] * f[6 + c]);
                if (std::abs(len - 1) > 0.01) return false;
            }
            return true;
        };
        std::vector<std::pair<std::size_t, std::array<float, 12>>> found;
        for (std::size_t o = 0; o + 48 <= bytes.size(); o += 4) {
            std::array<float, 12> f;
            std::memcpy(f.data(), bytes.data() + o, 48);
            if (!isTransform(f.data())) continue;
            found.push_back({o, f});
            std::printf("  +%zu: basis %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f origin %.3f %.3f %.3f\n", o, f[0], f[1], f[2], f[3], f[4],
                        f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
        }
        if (found.empty()) return 0;
        const std::size_t pick = argc >= 5 ? static_cast<std::size_t>(_wtoi(argv[4])) : found.front().first;
        std::array<float, 12> want{};
        for (const auto& [o, f] : found) if (o == pick) want = f;
        std::printf("looking for +%zu's transform elsewhere:\n", pick);
        int hits = 0;
        std::vector<std::uint8_t> block;
        for (const auto& region : process.regions()) {
            if (!region.readable() || !region.writable() || region.size > (512u << 20)) continue;
            block.resize(region.size);
            block.resize(process.read(region.base, block.data(), block.size()));
            for (std::size_t o = 0; o + 48 <= block.size(); o += 4) {
                const float* f = reinterpret_cast<const float*>(block.data() + o);
                if (std::abs(f[9] - want[9]) > 1e-3f || std::abs(f[10] - want[10]) > 1e-3f || std::abs(f[11] - want[11]) > 1e-3f) continue;
                bool same = true;
                for (int i = 0; i < 9 && same; ++i) same = std::abs(f[i] - want[i]) < 1e-3f;
                if (!same) continue;
                const Address at = region.base + o;
                if (at >= node && at < node + 4096) continue;
                std::printf("  %llX (%s region)\n", static_cast<unsigned long long>(at), region.type == 0x1000000 ? "image" : "heap");
                if (++hits > 30) break;
            }
            if (hits > 30) break;
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"unload") {
        // MMOD's helper taken out of the game (its live view stopped first).
        std::string why;
        auto helper = mmod::HelperConnection::load(process, modules, mmod::default_helper_path(), &why);
        if (!helper) {
            std::printf("helper: %s\n", why.c_str());
            return 1;
        }
        std::printf("live status: %s\n", helper->request("live status", &why, std::chrono::seconds(5)).value_or(why).c_str());
        std::printf("live stop: %s\n", helper->request("live stop", &why, std::chrono::seconds(10)).value_or(why).c_str());
        std::printf("unload: %s\n", helper->unload(process, &why) ? "ok" : why.c_str());
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unityraw") {
        // Unity: one scene request as it is (argv[3], with | for tabs), e.g. "root|1234".
        std::string request = "mono scene ";
        for (const wchar_t* c = argv[3]; *c; ++c) request += *c == L'|' ? '\t' : static_cast<char>(*c);
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        std::printf("%s\n", client->helper().request(request, &why, std::chrono::seconds(10)).value_or(why).c_str());
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"unitycams") {
        // Unity: the cameras switched on, and the one the free camera would copy.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        std::printf("%s\n", client->helper().request("mono scene cameras", &why, std::chrono::seconds(10)).value_or(why).c_str());
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"unityfree") {
        // Unity: the free camera put in (argv[3] = "pause": the game's time stopped), flown up 3 m
        // and turned 45 degrees over a second, held there MMOD_PROBE_HOLD seconds (default 3),
        // then taken out.
        const bool pause = argc >= 4 && std::wstring(argv[3]) == L"pause";
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        const auto cam = client->free_camera_start(pause, &why);
        if (!cam) {
            std::printf("start: %s\n", why.c_str());
            return 1;
        }
        std::printf("on: object %d at %.2f,%.2f,%.2f rotation %.3f,%.3f,%.3f,%.3f time scale was %s\n", cam->object, cam->at[0],
                    cam->at[1], cam->at[2], cam->rotation[0], cam->rotation[1], cam->rotation[2], cam->rotation[3],
                    cam->time_scale.c_str());
        auto look = mmod::free_look::from_unity(cam->rotation);
        auto at = cam->at;
        int failed = 0;
        const auto t0 = std::chrono::steady_clock::now();
        const int steps = _wgetenv(L"MMOD_PROBE_STILL") ? 0 : 60;  // MMOD_PROBE_STILL: left where it starts
        for (int i = 0; i < steps; ++i) {
            look = mmod::free_look::turned(look, 7.5, 0);  // 0.75 degrees a step
            at = mmod::free_look::flown(at, look, 0, 0, 1, 3.0, 1.0 / 60);
            if (!client->free_camera_move(*cam, at, mmod::free_look::to_unity(look), &why)) ++failed;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("moved: %d steps in %.2f s, %d failed%s%s; now at %.2f,%.2f,%.2f yaw %.1f\n", steps, took, failed, failed ? ": " : "",
                    failed ? why.c_str() : "", at[0], at[1], at[2], look.yaw);
        const wchar_t* hold = _wgetenv(L"MMOD_PROBE_HOLD");
        std::this_thread::sleep_for(std::chrono::seconds(hold ? _wtoi(hold) : 3));
        std::printf("off: %s\n", client->free_camera_stop(*cam, &why) ? "ok" : why.c_str());
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unitydof") {
        // Unity (URP): the free camera with the game camera's settings and depth of field focused at
        // argv[3] metres, aperture argv[4] (f-number, default 1.4); a screenshot by the game to
        // MMOD_PROBE_SHOT; then off.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) return std::printf("connect: %s\n", why.c_str()), 1;
        if (const char* plain = std::getenv("MMOD_PROBE_SHOT0")) {  // the game's own view first
            client->call("UnityEngine.ScreenCapture:CaptureScreenshot(System.String,System.Int32)", {plain, "1"}, &why);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        auto cam = client->free_camera_start(false, &why);
        if (!cam) return std::printf("start: %s\n", why.c_str()), 1;
        const auto t = std::chrono::steady_clock::now();
        std::printf("match: %s\n", client->free_camera_match_pipeline(process, *cam, &why) ? cam->pipeline.c_str() : why.c_str());
        std::printf("volume layers: %08X\n", static_cast<unsigned>(cam->volume_mask));
        const bool dof = client->free_camera_depth_of_field(process, *cam, _wtof(argv[3]), argc >= 5 ? _wtof(argv[4]) : 1.4, &why);
        std::printf("depth of field: %s (%.0f ms)\n", dof ? cam->dof.c_str() : why.c_str(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        if (const char* shot = std::getenv("MMOD_PROBE_SHOT")) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const auto r = client->call("UnityEngine.ScreenCapture:CaptureScreenshot(System.String,System.Int32)", {shot, "1"}, &why);
            std::printf("screenshot: %s\n", r ? "asked" : why.c_str());
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        if (std::getenv("MMOD_PROBE_OFF")) {
            std::printf("dof off: %s\n", client->free_camera_depth_of_field(process, *cam, 0, 1.4, &why) ? "ok" : why.c_str());
        }
        std::printf("off: %s\n", client->free_camera_stop(*cam, &why) ? "ok" : why.c_str());
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"unitydiag") {
        // Read-only: a few top-level objects, one looked up by its ID, and direct calls whose errors
        // the scene requests don't show.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) return std::printf("connect: %s\n", why.c_str()), 1;
        if (auto list = client->assemblies(&why)) {
            for (const auto& a : *list) {
                if (a.name.find("UnityEngine") != std::string::npos || a.name.find("Assembly-CSharp") != std::string::npos) {
                    if (a.name == "UnityEngine.CoreModule" || a.name == "Assembly-CSharp") std::printf("assembly %llx %s [%s]\n", static_cast<unsigned long long>(a.image), a.name.c_str(), a.file.c_str());
                }
            }
        }
        auto roots = client->scene_roots(&why);
        if (!roots) return std::printf("roots: %s\n", why.c_str()), 1;
        for (std::size_t i = 0; i < roots->size() && i < 5; ++i) {
            const auto& n = (*roots)[i];
            std::printf("root %d %s pos=[%s] scale=[%s]\n", n.id, n.name.c_str(), n.position.c_str(), n.scale.c_str());
        }
        if (!roots->empty()) {
            const auto one = client->scene_object(roots->front().id, &why);
            std::printf("by id: %s\n", one ? one->name.c_str() : why.c_str());
        }
        const std::string firstName = roots->empty() ? "" : roots->front().name;
        const std::string firstId = roots->empty() ? "0" : std::to_string(roots->front().id);
        const std::vector<std::pair<const char*, std::vector<std::string>>> calls = {
            {"UnityEngine.Camera:get_main", {}},
            {"UnityEngine.GameObject:Find", {firstName}},
            {"UnityEngine.Object:FindObjectFromInstanceID", {firstId}},
            {"UnityEngine.Time:get_time", {}}};
        for (const auto& [m, arguments] : calls) {
            std::string obj;
            auto r = client->call(m, arguments, &why, &obj);
            std::printf("%s -> %s [%s]\n", m, r ? r->c_str() : why.c_str(), obj.c_str());
            if (r && !obj.empty()) {
                std::string t;
                auto r2 = client->call_on(process, obj,
                                          std::string(m).find("Camera") != std::string::npos ? "UnityEngine.Component:get_transform"
                                                                                             : "UnityEngine.GameObject:get_transform",
                                          {}, &why, &t);
                std::printf("  get_transform -> %s [%s]\n", r2 ? r2->c_str() : why.c_str(), t.c_str());
                if (r2 && !t.empty()) {
                    auto r3 = client->call_on(process, t, "UnityEngine.Transform:get_position", {}, &why);
                    std::printf("  get_position -> %s\n", r3 ? r3->c_str() : why.c_str());
                }
            }
        }
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unitycall") {
        // A call on a Unity object by name: argv[3] the object, argv[4] the method, then a second
        // method on what that returned (argv[5], optional).
        std::string why, obj;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) return std::printf("connect: %s\n", why.c_str()), 1;
        auto narrow = [](const wchar_t* w) { return std::string(w, w + std::wcslen(w)); };
        auto r = client->call_on(process, narrow(argv[3]), narrow(argv[4]), {}, &why, &obj);
        std::printf("%s -> %s %s\n", narrow(argv[4]).c_str(), r ? r->c_str() : why.c_str(), obj.c_str());
        if (r && argc >= 6 && !obj.empty()) {
            std::string obj2;
            auto r2 = client->call_on(process, obj, narrow(argv[5]), {}, &why, &obj2);
            std::printf("%s -> %s\n", narrow(argv[5]).c_str(), r2 ? r2->c_str() : why.c_str());
        }
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unityspawn") {
        // Unity spawning: the prefabs whose name has argv[3]; with argv[4] (an ID), a copy of it
        // 3 m where the camera looks, a screenshot by the game to MMOD_PROBE_SHOT, then out again.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) return std::printf("connect: %s\n", why.c_str()), 1;
        const std::string text(argv[3], argv[3] + std::wcslen(argv[3]));
        const auto t = std::chrono::steady_clock::now();
        const auto prefabs = client->scene_prefabs(text == "*" ? "" : text, 40, &why);
        if (!prefabs) return std::printf("prefabs: %s\n", why.c_str()), 1;
        std::printf("%zu prefab(s) in %.0f ms\n", prefabs->size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        for (const auto& p : *prefabs) std::printf("  %d %s (%d children)\n", p.id, p.name.c_str(), p.children);
        if (argc < 5) return 0;
        std::int32_t id = _wtoi(argv[4]);
        if (std::wstring(argv[4]).rfind(L"res:", 0) == 0) {  // a Resources path: loaded first
            const std::wstring w(argv[4] + 4);
            std::string path;
            for (const wchar_t ch : w) path += static_cast<char>(ch);
            const auto t2 = std::chrono::steady_clock::now();
            const auto loaded = client->scene_load(path, &why);
            if (!loaded) return std::printf("load: %s\n", why.c_str()), 1;
            std::printf("loaded %s (%d) in %.0f ms\n", loaded->name.c_str(), loaded->id,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count());
            id = loaded->id;
        }
        const auto copy = client->scene_spawn(id, argc >= 6 ? _wtof(argv[5]) : 3, &why);
        if (!copy) return std::printf("spawn: %s\n", why.c_str()), 1;
        std::printf("placed %s (%d) at %s, active %d\n", copy->name.c_str(), copy->id, copy->position.c_str(), copy->active);
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        if (const auto later = client->scene_object(copy->id, &why)) {
            std::printf("0.7 s later: active %d at %s, %d children\n", later->active, later->position.c_str(), later->children);
            if (const auto kids = client->scene_children(copy->id, &why)) {
                for (const auto& k : *kids) std::printf("  child %s active %d\n", k.name.c_str(), k.active);
            }
        } else {
            std::printf("0.7 s later: gone (%s)\n", why.c_str());
        }
        if (const char* shot = std::getenv("MMOD_PROBE_SHOT")) {
            client->call("UnityEngine.ScreenCapture:CaptureScreenshot(System.String,System.Int32)", {shot, "1"}, &why);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        std::printf("removed: %s\n", client->scene_destroy(copy->id, &why) ? "yes" : why.c_str());
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unityclasses") {
        // Unity: classes whose name has argv[3]; with argv[4] ("fields"), each one's fields too.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        const std::string text(argv[3], argv[3] + std::wcslen(argv[3]));
        for (const auto& [assembly, type] : client->search(text, 60)) {
            std::printf("%s  [%s]\n", type.full_name.c_str(), assembly.name.c_str());
            if (argc < 5) continue;
            const auto k = client->class_at(assembly.image, type.token, &why);
            if (!k) continue;
            for (const auto& f : k->fields) std::printf("    %s %s\n", f.type_name.c_str(), f.name.c_str());
        }
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unityphoto") {
        // Unity photo tools: the free camera with field of view argv[3], the sun at height argv[4]
        // and direction argv[5] (degrees; leave them out to keep the sun), a screenshot by the game
        // itself to MMOD_PROBE_SHOT (a .png path), then all put back.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        const auto cam = client->free_camera_start(false, &why);
        if (!cam) {
            std::printf("start: %s\n", why.c_str());
            return 1;
        }
        std::printf("camera %d fov was %.1f\n", cam->camera, cam->fov);
        if (!client->free_camera_fov(*cam, _wtof(argv[3]), &why)) std::printf("fov: %s\n", why.c_str());
        std::optional<std::array<double, 4>> sunWas;
        if (argc >= 6) {
            sunWas = client->sun_rotation(&why);
            if (!sunWas) std::printf("sun: %s\n", why.c_str());
            else {
                const auto was = mmod::free_look::from_unity(*sunWas);
                std::printf("sun was height %.1f direction %.1f\n", was.pitch, was.yaw);
                if (!client->set_sun_rotation(mmod::free_look::to_unity({_wtof(argv[5]), _wtof(argv[4])}), &why)) {
                    std::printf("sun set: %s\n", why.c_str());
                }
            }
        }
        for (int i = 0; sunWas && i < 4; ++i) {
            if (const auto now = client->sun_rotation(&why)) {
                const auto l = mmod::free_look::from_unity(*now);
                std::printf("sun after %d ms: height %.1f direction %.1f (%.3f,%.3f,%.3f,%.3f)\n", i * 250, l.pitch, l.yaw, (*now)[0],
                            (*now)[1], (*now)[2], (*now)[3]);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        if (const char* shot = std::getenv("MMOD_PROBE_SHOT")) {
            const auto r = client->call("UnityEngine.ScreenCapture:CaptureScreenshot(System.String,System.Int32)", {shot, "1"}, &why);
            std::printf("screenshot: %s\n", r ? "asked" : why.c_str());
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        }
        if (sunWas) std::printf("sun back: %s\n", client->set_sun_rotation(*sunWas, &why) ? "ok" : why.c_str());
        std::printf("off: %s\n", client->free_camera_stop(*cam, &why) ? "ok" : why.c_str());
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unitysteps") {
        // Unity: the map's Game view one step at a time (argv[3]: "player" or an instance ID),
        // stopping at the first step after which the game slows right down or stops drawing:
        // 1 the camera made (drawing on request only), 2 ten drawings, 3 three plain drawings,
        // 4 ten drawings with their pictures copied (argv[4] = 4 to go that far).
        const int last = argc >= 5 ? _wtoi(argv[4]) : 4;
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        const auto who = std::wstring(argv[3]) == L"player" ? client->scene_player(&why)
                                                             : client->scene_object(static_cast<std::int32_t>(_wtoi(argv[3])), &why);
        if (!who) {
            std::printf("object: %s\n", why.c_str());
            return 1;
        }
        std::printf("player: %d %s at %s\n", who->id, who->name.c_str(), who->position.c_str());
        double x = 0, y = 0, z = 0;
        std::sscanf(who->position.c_str(), "%lf,%lf,%lf", &x, &y, &z);
        auto& helper = client->helper();
        const int w = 801, h = 451;
        auto status = [&] { return helper.request("live status", &why, std::chrono::seconds(5)).value_or(why); };
        auto presents = [&]() -> double {
            const auto st = status();
            const auto p = st.find("presents=");
            return p == std::string::npos ? -1 : std::atof(st.c_str() + p + 9);
        };
        // The game's frames a second over 3 seconds; false (and the camera taken out) if it's stalling.
        std::optional<mmod::mono::Client::MapCamera> cam;
        double normal = 0;
        auto healthy = [&](const char* after) {
            const double p0 = presents();
            Sleep(3000);
            const double fps = (presents() - p0) / 3;
            const bool answers = client->scene_main_camera(&why).has_value();
            std::printf("after %-34s %5.0f frames a second, main thread %s | %s\n", after, fps, answers ? "answers" : why.c_str(),
                        status().c_str());
            if (normal == 0) normal = fps;
            if (fps >= normal / 3 && answers) return true;
            std::printf("STOPPED: the game slowed right down or stopped drawing\n");
            if (cam) client->map_camera_stop(*cam, &why);
            helper.request("live stop", &why, std::chrono::seconds(10));
            return false;
        };
        auto started = helper.request("live start " + std::to_string(w) + " " + std::to_string(h) + " watch", &why,
                                      std::chrono::seconds(10));
        std::printf("live start (watching only): %s\n", started.value_or(why).c_str());
        if (!started || started->rfind("ok ", 0) != 0 || !healthy("nothing")) return 1;
        char at[96];
        std::snprintf(at, sizeof at, "%.6g,%.6g,%.6g", x, y + 30, z);
        const double fov = 2 * std::atan(static_cast<double>(h) / w) * 180 / 3.14159265358979;
        cam = client->map_camera_start(w, h, at, fov, 5000, &why);
        if (!cam) {
            std::printf("camera: %s\n", why.c_str());
            helper.request("live stop", &why, std::chrono::seconds(10));
            return 1;
        }
        const bool onRequest = client->map_camera_draw(*cam, false, &why) && client->map_camera_enable(*cam, false, &why);
        std::printf("camera %d made, drawing on request: %s\n", cam->camera, onRequest ? "yes" : why.c_str());
        if (!onRequest) {
            client->map_camera_stop(*cam, &why);
            helper.request("live stop", &why, std::chrono::seconds(10));
            return 1;
        }
        if (!healthy("1: the camera made")) return 1;
        if (last >= 2) {
            for (int i = 0; i < 10; ++i) {
                if (!client->map_camera_draw(*cam, false, &why)) std::printf("draw: %s\n", why.c_str());
                Sleep(300);
            }
            if (!healthy("2: ten drawings")) return 1;
        }
        if (last >= 3) {
            for (int i = 0; i < 3; ++i) {
                if (!client->map_camera_draw(*cam, true, &why)) std::printf("draw: %s\n", why.c_str());
                Sleep(300);
            }
            if (!healthy("3: three plain drawings")) return 1;
        }
        if (last >= 4) {
            helper.request("live stop", &why, std::chrono::seconds(10));
            client->map_camera_stop(*cam, &why);
            cam.reset();
            started = helper.request("live start " + std::to_string(w) + " " + std::to_string(h), &why, std::chrono::seconds(10));
            std::printf("live start (copying): %s\n", started.value_or(why).c_str());
            if (!started || started->rfind("ok ", 0) != 0) return 1;
            cam = client->map_camera_start(w, h, at, fov, 5000, &why);
            if (!cam || !client->map_camera_draw(*cam, false, &why) || !client->map_camera_enable(*cam, false, &why)) {
                std::printf("camera: %s\n", why.c_str());
                if (cam) client->map_camera_stop(*cam, &why);
                helper.request("live stop", &why, std::chrono::seconds(10));
                return 1;
            }
            auto view = mmod::LiveView::open(started->substr(3), &why);
            mmod::LiveView::Frame frame;
            std::uint64_t seen = 0;
            int got = 0;
            const int pictures = argc >= 6 ? _wtoi(argv[5]) : 10;  // (argv[5]: how many)
            for (int i = 1; i <= pictures && view; ++i) {
                client->map_camera_draw(*cam, false, &why);
                helper.request("live want " + std::to_string(i), &why, std::chrono::seconds(5));
                for (int waits = 0; waits < 100 && !(view->latest(seen, &frame) && frame.drawing >= static_cast<std::uint32_t>(i)); ++waits) Sleep(3);
                if (frame.number > seen) {
                    seen = frame.number;
                    ++got;
                }
                Sleep(300);
            }
            std::printf("pictures: %d of %d (%dx%d) | %s\n", got, pictures, frame.width, frame.height, status().c_str());
            if (got) {
                char path[MAX_PATH];
                GetTempPathA(MAX_PATH, path);
                std::strcat(path, "mmod-probe-unity-steps.bmp");
                const int row = (w * 3 + 3) & ~3;
                std::vector<std::uint8_t> bmp(54 + static_cast<std::size_t>(row) * h, 0);
                const std::uint32_t fileSize = static_cast<std::uint32_t>(bmp.size()), offset = 54, header = 40;
                bmp[0] = 'B';
                bmp[1] = 'M';
                std::memcpy(&bmp[2], &fileSize, 4);
                std::memcpy(&bmp[10], &offset, 4);
                std::memcpy(&bmp[14], &header, 4);
                std::memcpy(&bmp[18], &w, 4);
                std::memcpy(&bmp[22], &h, 4);
                bmp[26] = 1;
                bmp[28] = 24;
                for (int yy = 0; yy < h && frame.rgba.size() >= static_cast<std::size_t>(w) * h * 4; ++yy) {
                    for (int xx = 0; xx < w; ++xx) {
                        const std::uint8_t* px = frame.rgba.data() + (static_cast<std::size_t>(yy) * w + xx) * 4;
                        std::uint8_t* d = &bmp[54 + static_cast<std::size_t>(h - 1 - yy) * row + xx * 3];
                        d[0] = px[2];
                        d[1] = px[1];
                        d[2] = px[0];
                    }
                }
                if (FILE* f = std::fopen(path, "wb")) {
                    std::fwrite(bmp.data(), 1, bmp.size(), f);
                    std::fclose(f);
                }
            }
            if (!healthy("4: ten drawings copied")) return 1;
        }
        std::printf("camera out: %s\n", client->map_camera_stop(*cam, &why) ? "ok" : why.c_str());
        std::printf("live stop: %s\n", helper.request("live stop", &why, std::chrono::seconds(10)).value_or(why).c_str());
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[2]) == L"unitycam") {
        // Unity: the map's camera above an object (argv[3]: its instance ID), its picture copied
        // live, the game's frame rate with and without it; one picture saved; then all taken out.
        std::string why;
        auto client = mmod::mono::Client::attach(process, modules, mmod::default_helper_path(), &why);
        if (!client) {
            std::printf("connect: %s\n", why.c_str());
            return 1;
        }
        // ("player": the object MMOD's map takes for the player.)
        const auto who = std::wstring(argv[3]) == L"player" ? client->scene_player(&why)
                                                             : client->scene_object(static_cast<std::int32_t>(_wtoi(argv[3])), &why);
        if (!who) {
            std::printf("object: %s\n", why.c_str());
            return 1;
        }
        double x = 0, y = 0, z = 0;
        std::sscanf(who->position.c_str(), "%lf,%lf,%lf", &x, &y, &z);
        if (const auto tagged = client->scene_tagged("Player", &why)) {
            for (const auto& n : *tagged) std::printf("tagged Player: %d at %s\n", n.id, n.position.c_str());
        } else {
            std::printf("tagged Player: %s\n", why.c_str());
        }
        if (const auto main = client->scene_main_camera(&why)) {
            std::printf("main camera: %d at %s\n", main->id, main->position.c_str());
        } else {
            std::printf("main camera: %s\n", why.c_str());
        }
        auto& helper = client->helper();
        auto presents = [&]() -> double {
            const auto st = helper.request("live status", &why, std::chrono::seconds(5));
            const auto at2 = st ? st->find("presents=") : std::string::npos;
            return at2 == std::string::npos ? 0 : std::atof(st->c_str() + at2 + 9);
        };
        const int w = 801, h = 451;
        const auto started = helper.request("live start " + std::to_string(w) + " " + std::to_string(h), &why, std::chrono::seconds(10));
        std::printf("live start: %s\n", started ? started->c_str() : why.c_str());
        if (!started || started->rfind("ok ", 0) != 0) return 1;
        const std::string name = started->substr(3);
        {
            const double p0 = presents();
            Sleep(3000);
            std::printf("game: %.0f frames a second without the camera\n", (presents() - p0) / 3);
        }
        char at[96];
        std::snprintf(at, sizeof at, "%.6g,%.6g,%.6g", x, y + 30, z);
        const double fov = 2 * std::atan(static_cast<double>(h) / w) * 180 / 3.14159265358979;  // 90 degrees across
        const auto cam = client->map_camera_start(w, h, at, fov, 3000, &why);
        if (!cam) {
            std::printf("camera: %s\n", why.c_str());
            helper.request("live stop", &why, std::chrono::seconds(10));
            return 1;
        }
        std::printf("camera %d, picture %d at %s (fov %.1f)\n", cam->object, cam->picture, at, fov);
        Sleep(500);
        std::printf("live status: %s\n", helper.request("live status", &why, std::chrono::seconds(5)).value_or(why).c_str());
        {
            const double p0 = presents();
            Sleep(3000);
            std::printf("game: %.0f frames a second with the camera\n", (presents() - p0) / 3);
        }
        // argv[4]: "render" (drawn with Camera.Render for each picture) or "pulse" (switched on
        // for each picture and off again once it came, drawn with the game's own frame).
        const bool pulse = argc >= 5 && std::wstring(argv[4]) == L"pulse";
        const bool onRequest = (argc >= 5 && std::wstring(argv[4]) == L"render") || pulse;
        if (onRequest) {
            std::printf("camera off: %s\n", client->map_camera_enable(*cam, false, &why) ? "ok" : why.c_str());
            const double p0 = presents();
            Sleep(3000);
            std::printf("game: %.0f frames a second with the camera off\n", (presents() - p0) / 3);
        }
        std::string openError;
        auto view = mmod::LiveView::open(name, &openError);
        mmod::LiveView::Frame frame;
        if (!view) {
            std::printf("live view: %s\n", openError.c_str());
        } else {
          std::uint64_t seen = 0;
          int drawing = 0;
          const char* names[] = {"here", "east", "north"};
          helper.request("live times", &why, std::chrono::seconds(5));  // (from here on)
          const double framesBefore = presents();
          const auto loopStart = std::chrono::steady_clock::now();
          for (int shot = 0; shot < 3; ++shot) {
            char where[96];
            std::snprintf(where, sizeof where, "%.6g,%.6g,%.6g", x + (shot == 1 ? 10 : 0), y + 30, z + (shot == 2 ? 10 : 0));
            client->scene_set(cam->object, "position", where, &why);
            const auto t = std::chrono::steady_clock::now();
            for (int i = 0; i < 6; ++i) {
                ++drawing;
                if (pulse) {
                    client->map_camera_enable(*cam, true, &why);
                } else if (onRequest && !client->map_camera_draw(*cam, shot == 2, &why)) {
                    std::printf("draw: %s\n", why.c_str());
                }
                helper.request("live want " + std::to_string(drawing), &why, std::chrono::seconds(5));
                for (int waits = 0; waits < 100 && !(view->latest(seen, &frame) && frame.drawing >= static_cast<std::uint32_t>(drawing)); ++waits) Sleep(3);
                if (pulse) client->map_camera_enable(*cam, false, &why);
                if (frame.number > seen) seen = frame.number;
            }
            bool lit = false;
            for (std::size_t k = 0; k + 3 < frame.rgba.size() && !lit; k += 4 * 97) lit = frame.rgba[k] || frame.rgba[k + 1] || frame.rgba[k + 2];
            std::printf("%s: picture %dx%d, %s, 6 pictures in %.0f ms\n", names[shot], frame.width, frame.height, lit ? "drawn" : "ALL BLACK",
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
            char path[MAX_PATH];
            GetTempPathA(MAX_PATH, path);
            std::strcat(path, (std::string("mmod-probe-unity-") + names[shot] + ".bmp").c_str());
            const int row = (w * 3 + 3) & ~3;
            std::vector<std::uint8_t> bmp(54 + static_cast<std::size_t>(row) * h, 0);
            const std::uint32_t fileSize = static_cast<std::uint32_t>(bmp.size()), offset = 54, header = 40;
            bmp[0] = 'B';
            bmp[1] = 'M';
            std::memcpy(&bmp[2], &fileSize, 4);
            std::memcpy(&bmp[10], &offset, 4);
            std::memcpy(&bmp[14], &header, 4);
            std::memcpy(&bmp[18], &w, 4);
            std::memcpy(&bmp[22], &h, 4);
            bmp[26] = 1;
            bmp[28] = 24;
            for (int yy = 0; yy < h && frame.rgba.size() >= static_cast<std::size_t>(w) * h * 4; ++yy) {
                for (int xx = 0; xx < w; ++xx) {
                    const std::uint8_t* px = frame.rgba.data() + (static_cast<std::size_t>(yy) * w + xx) * 4;
                    std::uint8_t* d = &bmp[54 + static_cast<std::size_t>(h - 1 - yy) * row + xx * 3];
                    d[0] = px[2];
                    d[1] = px[1];
                    d[2] = px[0];
                }
            }
            if (FILE* f = std::fopen(path, "wb")) {
                std::fwrite(bmp.data(), 1, bmp.size(), f);
                std::fclose(f);
            }
            std::printf("saved %s\n", path);
          }
          const double loopSecs = std::chrono::duration<double>(std::chrono::steady_clock::now() - loopStart).count();
          std::printf("game: %.0f frames a second while taking pictures\n", (presents() - framesBefore) / loopSecs);
          std::printf("frame times: %s\n", helper.request("live times", &why, std::chrono::seconds(5)).value_or(why).c_str());
        }
        view.reset();
        std::printf("stop camera: %s\n", client->map_camera_stop(*cam, &why) ? "ok" : why.c_str());
        const auto stopped = helper.request("live stop", &why, std::chrono::seconds(10));
        std::printf("live stop: %s\n", stopped ? stopped->c_str() : why.c_str());
        return 0;
    }

    const auto start = std::chrono::steady_clock::now();
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!reader) {
        std::printf("attach failed: %s\n", error.c_str());
        return 1;
    }
    const Address base = reader->main_module().base;
    std::printf("attached in %.2f s: names +0x%llX, objects +0x%llX (%d), GWorld +0x%llX, property extra 0x%zX\n",
                secs, static_cast<unsigned long long>(reader->name_pool() - base),
                static_cast<unsigned long long>(reader->object_array() - base), reader->object_count(),
                static_cast<unsigned long long>(reader->gworld() ? reader->gworld() - base : 0),
                reader->layout().property_extra);
    for (const Address slot : reader->gworld_candidates()) {
        const Address w = process.read<mmod::Address>(slot).value_or(0);
        std::printf("  GWorld candidate +0x%llX -> %s (%s)\n", static_cast<unsigned long long>(slot - base),
                    reader->object_name(w).c_str(), reader->class_name(w).c_str());
    }
    const Address world = reader->world();
    std::printf("world: %s (%s)\n", reader->object_name(world).c_str(), reader->class_name(world).c_str());

    std::vector<std::int64_t> offsets;
    const Address pawn = reader->player_pawn(&offsets);
    if (!pawn) {
        std::printf("no player pawn found\n");
    } else {
        std::printf("player pawn: %s (class %s)\n", reader->object_name(pawn).c_str(), reader->class_name(pawn).c_str());
        std::printf("  path: %ls+0x%llX", reader->main_module().name.c_str(),
                    static_cast<unsigned long long>(reader->gworld() - base));
        for (auto o : offsets) std::printf(" -> 0x%llX", static_cast<unsigned long long>(o));
        mmod::PointerPath path{reader->main_module().name, reader->gworld() - base, offsets};
        const auto resolved = mmod::resolve(process, modules, path);
        std::printf("\n  path resolves to the pawn: %s\n", resolved == pawn ? "yes" : "NO");

        std::printf("  class chain:");
        for (Address c = reader->class_of(pawn); c; c = reader->super_of(c)) std::printf(" %s", reader->object_name(c).c_str());
        std::printf("\n");
        int shown = 0;
        for (const auto& p : reader->properties(reader->class_of(pawn))) {
            if (p.offset < 0x670) continue;  // skip what ACharacter already has
            std::printf("    0x%04X %-36s %-22s %s\n", p.offset, p.name.c_str(), p.type.c_str(),
                        reader->format_value(pawn, p).substr(0, 60).c_str());
            if (++shown >= 80) break;
        }
    }
    if (argc >= 3 && pawn && std::wstring(argv[2]).rfind(L"map:", 0) == 0) {
        // Raw dump of a map field on a pawn component, e.g. map:PlayerInventory.MovementSpeeds
        std::string spec;
        for (wchar_t* c = argv[2] + 4; *c; ++c) spec += static_cast<char>(*c);
        const auto dot = spec.find('.');
        const auto component = reader->find_property(reader->class_of(pawn), spec.substr(0, dot));
        if (!component) return 1;
        const Address obj = process.read<Address>(pawn + component->offset).value_or(0);
        const auto p = reader->find_property(reader->class_of(obj), spec.substr(dot + 1));
        if (!p) return 1;
        auto dump = [&](const char* label, Address at, int bytes) {
            std::printf("%s at %llX:\n", label, static_cast<unsigned long long>(at));
            for (int row = 0; row < bytes; row += 16) {
                std::printf("  +%03X ", row);
                for (int i = 0; i < 16; ++i) std::printf(" %02X", process.read<std::uint8_t>(at + row + i).value_or(0));
                std::printf("\n");
            }
        };
        std::printf("%s: %s, offset 0x%X, size %d\n", p->name.c_str(), p->type.c_str(), p->offset, p->element_size);
        dump("FProperty", p->field, 0xB0);
        const Address key = process.read<Address>(p->field + reader->layout().property_extra).value_or(0);
        const Address value = process.read<Address>(p->field + reader->layout().property_extra + 8).value_or(0);
        if (key) std::printf("key prop: %s %s size %d\n", reader->read_property(key).name.c_str(), reader->read_property(key).type.c_str(), reader->read_property(key).element_size);
        if (value) std::printf("value prop: %s %s size %d\n", reader->read_property(value).name.c_str(), reader->read_property(value).type.c_str(), reader->read_property(value).element_size);
        dump("TMap", obj + p->offset, 0x50);
        const Address data = process.read<Address>(obj + p->offset).value_or(0);
        dump("elements", data, 0x100);
        return 0;
    }
    if (argc >= 3 && pawn && std::wstring(argv[2]).rfind(L"field:", 0) == 0) {
        // Dump the object a pawn field points to, e.g. field:BP_CharacterComponent
        std::string field;
        for (wchar_t* c = argv[2] + 6; *c; ++c) field += static_cast<char>(*c);
        const auto p = reader->find_property(reader->class_of(pawn), field);
        if (!p) return 1;
        const Address obj = process.read<Address>(pawn + p->offset).value_or(0);
        std::printf("%s -> %s (%s) at pawn+0x%X\n", field.c_str(), reader->object_name(obj).c_str(),
                    reader->class_name(obj).c_str(), p->offset);
        for (const auto& q : reader->properties(reader->class_of(obj))) {
            if (q.offset < 0xA0) continue;  // skip ActorComponent basics
            std::printf("    0x%04X %-40s %-20s %s\n", q.offset, q.name.c_str(), q.type.c_str(),
                        reader->format_value(obj, q).substr(0, 50).c_str());
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"arrays") {
        // Where an ArrayProperty keeps its element property: at the extra offset, or 8 after it
        // (behind EArrayPropertyFlags), for the player's arrays.
        const Address pawn = reader->player_pawn();
        int shown = 0;
        for (Address c = reader->class_of(pawn); c && shown < 12; c = reader->super_of(c)) {
            for (const auto& p : reader->own_properties(c)) {
                if (p.type != "ArrayProperty" || shown >= 12) continue;
                ++shown;
                const Address extra = p.field + reader->layout().property_extra;
                for (const int at : {0, 8}) {
                    const Address inner = process.read<Address>(extra + at).value_or(0);
                    const Address fc = inner ? process.read<Address>(inner + reader->layout().field_class).value_or(0) : 0;
                    const std::string type = fc ? reader->name(process.read<std::uint32_t>(fc).value_or(0), 0) : "";
                    std::printf("%-32s extra+%d: %llX %s\n", p.name.c_str(), at, static_cast<unsigned long long>(inner), type.c_str());
                }
            }
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"map") {
        // The overhead map's actors (read-only): how many, how far they spread, the player.
        const auto start = std::chrono::steady_clock::now();
        const auto actors = mmod::unreal::actor_positions(*reader, process);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
        std::map<std::string, int> classes;
        for (const auto& a : actors) {
            const double v[3] = {a.at.x, a.at.y, a.at.z};
            for (int i = 0; i < 3; ++i) {
                lo[i] = std::min(lo[i], v[i]);
                hi[i] = std::max(hi[i], v[i]);
            }
            ++classes[a.class_name];
        }
        std::printf("%zu actors in %.2f s; x %.0f..%.0f, y %.0f..%.0f, z %.0f..%.0f\n", actors.size(), secs, lo[0], hi[0],
                    lo[1], hi[1], lo[2], hi[2]);
        // Levels holding actors, and whether the map counted them as the world's.
        {
            const Address levelClass = reader->find_class("Level");
            std::map<Address, int> onMap;
            for (const auto& a : actors) ++onMap[reader->outer_of(a.actor)];
            int levels = 0;
            for (std::int32_t i = 0; i < reader->object_count(); ++i) {
                const Address o = reader->object_at(i);
                if (!o || reader->class_of(o) != levelClass) continue;
                ++levels;
                std::printf("  level %s in %s (outer %s): %d on the map\n", reader->object_name(o).c_str(),
                            reader->object_name(reader->outer_of(reader->outer_of(o))).c_str(),
                            reader->object_name(reader->outer_of(o)).c_str(), onMap[o]);
                if (levels >= 40) break;
            }
        }
        std::vector<std::pair<int, std::string>> top;
        for (const auto& [n, c] : classes) top.emplace_back(c, n);
        std::sort(top.rbegin(), top.rend());
        for (std::size_t i = 0; i < top.size() && i < 12; ++i) std::printf("  %5d %s\n", top[i].first, top[i].second.c_str());
        if (const auto p = mmod::unreal::fast_location(*reader, process, reader->player_pawn())) {
            std::printf("player at %.1f, %.1f, %.1f\n", p->x, p->y, p->z);
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"ground") {
        // The ground below the player (one engine line trace; nothing moves).
        std::string why;
        const auto pe = mmod::unreal::find_process_event(*reader, process, &why);
        const auto at = mmod::unreal::fast_location(*reader, process, reader->player_pawn());
        if (!pe || !at) {
            std::printf("no ProcessEvent or player: %s\n", why.c_str());
            return 1;
        }
        auto helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), mmod::default_helper_path(), &why);
        if (!helper) {
            std::printf("helper: %s\n", why.c_str());
            return 1;
        }
        std::printf("player at %.1f, %.1f, %.1f\n", at->x, at->y, at->z);
        auto ms = [](auto since) {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
        };
        {
            auto t = std::chrono::steady_clock::now();
            auto again = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), mmod::default_helper_path(), &why);
            std::printf("helper load again: %.1f ms\n", ms(t));
            t = std::chrono::steady_clock::now();
            (void)mmod::unreal::actor_location(*reader, process, *helper, *pe, reader->player_pawn(), &why);
            std::printf("actor_location: %.1f ms\n", ms(t));
            t = std::chrono::steady_clock::now();
            (void)reader->find_objects("KismetSystemLibrary", 5);
            std::printf("find KismetSystemLibrary: %.1f ms\n", ms(t));
        }
        auto t0 = std::chrono::steady_clock::now();
        const auto found = mmod::unreal::find_ground_trace(*reader, process, *pe, &why);
        std::printf("find_ground_trace: %.1f ms\n", ms(t0));
        if (!found) return 1;
        t0 = std::chrono::steady_clock::now();
        (void)mmod::unreal::set_actor_location(*reader, process, *helper, *pe, reader->player_pawn(), *at, &why);
        std::printf("set_actor_location (to where it is): %.1f ms\n", ms(t0));
        for (const double dx : {0.0, 500.0, 2000.0}) {
            const auto t = std::chrono::steady_clock::now();
            const auto z = mmod::unreal::ground_height(*reader, process, *helper, *pe, *found, at->x + dx, at->y, at->z + 5000, at->z - 20000, &why);
            std::printf("  (%.1f ms) ", ms(t));
            if (z) std::printf("ground at +%.0f: %.1f\n", dx, *z);
            else std::printf("ground at +%.0f: %s\n", dx, why.c_str());
        }
        if (const auto feet = mmod::unreal::ground_height(*reader, process, *helper, *pe, at->x, at->y, at->z + 150, at->z - 20000, &why)) {
            std::printf("floor from just above the player: %.1f\n", *feet);
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"stutter") {
            // The game's frame times: with no pictures, then with the live map's pictures at 30 a
            // second (as MMOD takes them), at two sizes; then with the camera drawing every frame.
            if (helper->unload(process, &why)) {
                Sleep(500);
                helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), mmod::default_helper_path(), &why);
                if (!helper) return 1;
            }
            auto times = [&](const char* what) {
                const auto t = helper->request("live times", &why, std::chrono::seconds(5));
                std::printf("%-44s %s\n", what, t ? t->c_str() : why.c_str());
            };
            for (const int w : {801, 401}) {
                const int h = w * 9 / 16 | 1;
                const auto started = helper->request("live start " + std::to_string(w) + " " + std::to_string(h), &why, std::chrono::seconds(10));
                if (!started || started->rfind("ok ", 0) != 0) return 1;
                auto cam = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {at->x, at->y, at->z + 3000}, w, h, &why);
                if (!cam) return 1;
                mmod::unreal::set_overhead_exposure(*reader, process, *cam, 3);
                auto view = mmod::LiveView::open(started->substr(3), &why);
                times("(reset)");
                Sleep(3000);
                times(("no pictures, camera " + std::to_string(w) + " wide").c_str());
                std::uint64_t seen = 0;
                std::uint32_t n = 0;
                const auto start = std::chrono::steady_clock::now();
                int got = 0;
                bool firstWindow = true;
                while (ms(start) < 9000) {
                    if (firstWindow && ms(start) >= 3000) {
                        times("30 a second, first 3 s");
                        firstWindow = false;
                    }
                    const auto t = std::chrono::steady_clock::now();
                    mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *cam, &why);
                    helper->request("live want " + std::to_string(++n), &why, std::chrono::seconds(5));
                    mmod::LiveView::Frame frame;
                    for (int k = 0; k < 100; ++k) {
                        if (view && view->latest(seen, &frame) && frame.drawing >= n) {
                            seen = frame.number;
                            ++got;
                            break;
                        }
                        Sleep(2);
                    }
                    const double used = ms(t);
                    if (used < 33) Sleep(static_cast<DWORD>(33 - used));
                }
                times(("30 a second, " + std::to_string(w) + " wide (" + std::to_string(got) + " got)").c_str());
                // Drawing alone (no copies), to tell the two apart.
                const auto start2 = std::chrono::steady_clock::now();
                while (ms(start2) < 3000) {
                    mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *cam, &why);
                    Sleep(33);
                }
                times(("drawing only, 30 a second, " + std::to_string(w) + " wide").c_str());
                mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *cam, &why);
                helper->request("live stop", &why, std::chrono::seconds(10));
                Sleep(500);
            }
            return 0;
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"live") {
            // The live view: the helper watches for a render target of an unusual size, the camera
            // draws into it, and its pictures come out of the graphics card into shared memory.
            const int w = 797, h = 449;
            // A fresh helper (the one in the game may be from an earlier build).
            if (helper->unload(process, &why)) {
                Sleep(500);
                helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), mmod::default_helper_path(), &why);
                if (!helper) {
                    std::printf("reload: %s\n", why.c_str());
                    return 1;
                }
            }
            // MMOD_PROBE_WATCH: the helper only watches (no copies), to see what the game does first.
            const auto started = helper->request("live start " + std::to_string(w) + " " + std::to_string(h) +
                                                     (std::getenv("MMOD_PROBE_WATCH") ? " watch" : ""),
                                                 &why, std::chrono::seconds(10));
            std::printf("live start: %s\n", started ? started->c_str() : why.c_str());
            if (!started || started->rfind("ok ", 0) != 0) return 1;
            auto cam = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {at->x, at->y, at->z + 3000}, w, h, &why);
            if (!cam) {
                std::printf("overhead: %s\n", why.c_str());
                helper->request("live stop", &why, std::chrono::seconds(10));
                return 1;
            }
            mmod::unreal::set_overhead_exposure(*reader, process, *cam, 3);
            if (std::getenv("MMOD_PROBE_RAW")) mmod::unreal::set_overhead_raw(*reader, process, *cam, true);  // (no lighting)
            const std::string name = started->substr(3);
            // As MMOD's map does it: draw, then wait for the picture to come out of the graphics card.
            std::string openError;
            // The game's frame rate (its frames, counted by the helper) with no pictures, then with them.
            auto presents = [&]() -> double {
                const auto st = helper->request("live status", &why, std::chrono::seconds(5));
                const auto at2 = st ? st->find("presents=") : std::string::npos;
                return at2 == std::string::npos ? 0 : std::atof(st->c_str() + at2 + 9);
            };
            {
                const double p0 = presents();
                Sleep(3000);
                std::printf("game: %.0f frames a second without pictures\n", (presents() - p0) / 3);
            }
            const double presentsBefore = presents();
            auto view = mmod::LiveView::open(name, &openError);
            if (!view) {
                std::printf("live view: %s\n", openError.c_str());
            } else {
                mmod::LiveView::Frame frame;
                std::uint64_t seen = 0;
                int got = 0, black = 0;
                const auto start = std::chrono::steady_clock::now();
                for (int i = 0; i < 60; ++i) {
                    const auto t = std::chrono::steady_clock::now();
                    mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *cam, &why);
                    helper->request("live want " + std::to_string(i + 1) + " " + (argc >= 5 ? std::to_string(_wtoi(argv[4])) : std::string("4")), &why, std::chrono::seconds(5));
                    int waits = 0;
                    while (waits < 100 && !(view->latest(seen, &frame) && frame.drawing >= static_cast<std::uint32_t>(i + 1))) {
                        Sleep(3);
                        ++waits;
                    }
                    if (frame.number > seen) {
                        seen = frame.number;
                        ++got;
                        bool lit = false;
                        for (std::size_t k = 0; k + 3 < frame.rgba.size() && !lit; k += 4 * 97) lit = frame.rgba[k] || frame.rgba[k + 1] || frame.rgba[k + 2];
                        black += lit ? 0 : 1;
                        std::printf("%c", lit ? '.' : 'B');
                    }
                    if (i % 15 == 0) std::printf("picture %d after %.1f ms\n", i, ms(t));
                }
                std::printf("%d pictures in %.0f ms (%dx%d), %d all black\n", got, ms(start), frame.width, frame.height, black);
                std::printf("game: %.0f frames a second with them\n", (presents() - presentsBefore) / (ms(start) / 1000));
                const auto st = helper->request("live status", &why, std::chrono::seconds(5));
                std::printf("status: %s\n", st ? st->c_str() : why.c_str());
                char path[MAX_PATH];
                GetTempPathA(MAX_PATH, path);
                std::strcat(path, "mmod-probe-live.bmp");
                const int row = (w * 3 + 3) & ~3;
                std::vector<std::uint8_t> bmp(54 + static_cast<std::size_t>(row) * h, 0);
                const std::uint32_t fileSize = static_cast<std::uint32_t>(bmp.size()), offset = 54, header = 40;
                bmp[0] = 'B';
                bmp[1] = 'M';
                std::memcpy(&bmp[2], &fileSize, 4);
                std::memcpy(&bmp[10], &offset, 4);
                std::memcpy(&bmp[14], &header, 4);
                std::memcpy(&bmp[18], &w, 4);
                std::memcpy(&bmp[22], &h, 4);
                bmp[26] = 1;
                bmp[28] = 24;
                for (int y = 0; y < h && !frame.rgba.empty(); ++y) {
                    for (int x = 0; x < w; ++x) {
                        const std::uint8_t* px = frame.rgba.data() + (static_cast<std::size_t>(y) * w + x) * 4;  // RGBA
                        std::uint8_t* d = &bmp[54 + static_cast<std::size_t>(h - 1 - y) * row + x * 3];
                        d[0] = px[2];
                        d[1] = px[1];
                        d[2] = px[0];
                    }
                }
                if (FILE* f = std::fopen(path, "wb")) {
                    std::fwrite(bmp.data(), 1, bmp.size(), f);
                    std::fclose(f);
                }
                std::printf("saved %s\n", path);
            }
            std::printf("stop camera: %s\n", mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *cam, &why) ? "ok" : why.c_str());
            const auto stopped = helper->request("live stop", &why, std::chrono::seconds(10));
            std::printf("live stop: %s\n", stopped ? stopped->c_str() : why.c_str());
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"overhead") {
            // The map's Game view: a camera 30 m above the player for a few seconds, what's under the
            // middle of its picture, then the player's own view back.
            auto cam = mmod::unreal::start_overhead(*reader, process, *helper, *pe, {at->x, at->y, at->z + 3000}, argc >= 5 ? _wtoi(argv[4]) : 960, (argc >= 5 ? _wtoi(argv[4]) : 960) * 9 / 16, &why);
            if (!cam) {
                std::printf("overhead: %s\n", why.c_str());
                return 1;
            }
            std::printf("camera %llX over the player\n", static_cast<unsigned long long>(cam->camera));
            if (const auto hit = mmod::unreal::pick_overhead(*reader, process, *helper, *pe, *found, *cam, 0.5, 0.5, 16.0 / 9, &why)) {
                std::printf("middle of the picture: %.1f, %.1f, %.1f\n", hit->x, hit->y, hit->z);
            } else {
                std::printf("pick: %s\n", why.c_str());
            }
            if (const auto hit = mmod::unreal::pick_overhead(*reader, process, *helper, *pe, *found, *cam, 0.75, 0.5, 16.0 / 9, &why)) {
                std::printf("three quarters across: %.1f, %.1f, %.1f\n", hit->x, hit->y, hit->z);
            }
            char folder[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, folder);
            mmod::unreal::set_overhead_exposure(*reader, process, *cam, 3);
            for (int i = 0; i < 6; ++i) {
                Sleep(150);
                if (i == 4) std::printf("raw: %s\n", mmod::unreal::set_overhead_raw(*reader, process, *cam, true) ? "set" : "no");
                auto t = std::chrono::steady_clock::now();
                const bool drawn = mmod::unreal::overhead_draw(*reader, process, *helper, *pe, *cam, &why);
                const double drawMs = ms(t);
                Sleep(60);  // a few frames: the GPU has drawn it
                t = std::chrono::steady_clock::now();
                const bool saved = mmod::unreal::overhead_save(*reader, process, *helper, *pe, *cam, folder,
                                                               "mmod-probe-overhead-" + std::to_string(i) + ".png", &why);
                std::printf("draw %s %.1f ms, save %s %.1f ms\n", drawn ? "ok" : why.c_str(), drawMs, saved ? "ok" : why.c_str(), ms(t));
            }
            std::printf("stop: %s\n", mmod::unreal::stop_overhead(*reader, process, *helper, *pe, *cam, &why) ? "ok" : why.c_str());
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"up") {
            // Fly, hold "up" for a second (as Space does in MMOD), then walk and go back.
            const Address pawn = reader->player_pawn();
            if (!mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {true, true}, &why)) {
                std::printf("fly: %s\n", why.c_str());
                return 1;
            }
            for (int i = 0; i < 66; ++i) {
                mmod::unreal::push_vertical(*reader, process, pawn, 1.0, &why);
                Sleep(15);
            }
            if (const auto now = mmod::unreal::fast_location(*reader, process, pawn)) {
                std::printf("after 1 s of up: %.1f, %.1f, %.1f (%+.1f)\n", now->x, now->y, now->z, now->z - at->z);
            }
            mmod::unreal::push_vertical(*reader, process, pawn, 0.0, &why);
            mmod::unreal::set_move_state(*reader, process, *helper, *pe, pawn, {false, true}, &why);
            mmod::unreal::set_actor_location(*reader, process, *helper, *pe, pawn, *at, &why);
            Sleep(500);
            if (const auto now = mmod::unreal::fast_location(*reader, process, pawn)) {
                std::printf("back at %.1f, %.1f, %.1f\n", now->x, now->y, now->z);
            }
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"freecam") {
            // The free camera: on, up 4 m over 2 s (as holding Space does), hold for a screenshot, off.
            const Address pawn = reader->player_pawn();
            auto cam = mmod::unreal::start_free_camera(*reader, process, *helper, *pe, &why);
            if (!cam) {
                std::printf("free camera: %s\n", why.c_str());
                return 1;
            }
            std::printf("camera %llx, controller %llx, movement %llx (mode was %d) at %.1f, %.1f, %.1f\n",
                        static_cast<unsigned long long>(cam->camera), static_cast<unsigned long long>(cam->controller),
                        static_cast<unsigned long long>(cam->movement), cam->movement_mode, cam->at.x, cam->at.y, cam->at.z);
            const auto start = cam->at;
            double worst = 0;
            for (int i = 0; i < 125; ++i) {
                const auto rot = mmod::unreal::view_rotation(*reader, process, *cam);
                const auto t = std::chrono::steady_clock::now();
                const mmod::unreal::Position to{start.x, start.y, start.z + 400.0 * (i + 1) / 125};
                if (!mmod::unreal::move_free_camera(*reader, process, *helper, *pe, *cam, to, rot ? *rot : mmod::unreal::Position{}, &why)) {
                    std::printf("move: %s\n", why.c_str());
                    break;
                }
                worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
                Sleep(16);
            }
            std::printf("moved up 4 m; slowest move %.1f ms\n", worst);
            if (const auto now = mmod::unreal::fast_location(*reader, process, pawn)) {
                std::printf("player at %.1f, %.1f, %.1f (moved %.1f)\n", now->x, now->y, now->z,
                            std::hypot(now->x - start.x, now->y - start.y, now->z - start.z));
            }
            std::fflush(stdout);
            Sleep(argc >= 5 ? _wtoi(argv[4]) : 4000);  // look at the game now
            if (!mmod::unreal::stop_free_camera(*reader, process, *helper, *pe, *cam, &why)) {
                std::printf("stop: %s\n", why.c_str());
                return 1;
            }
            Sleep(300);
            std::printf("stopped\n");
        }
        if (argc >= 5 && std::wstring(argv[3]) == L"where") {
            // Where the actors of class argv[4] are, and how far from the player.
            std::string cls(argv[4], argv[4] + std::wcslen(argv[4]));
            for (const auto& o : reader->instances_of(cls, 20)) {
                const auto p = mmod::unreal::actor_location(*reader, process, *helper, *pe, o.address, &why);
                if (!p) continue;
                std::printf("  %s at %.0f, %.0f, %.0f (%.0f cm from the player)\n", o.name.c_str(), p->x, p->y, p->z,
                            std::hypot(p->x - at->x, p->y - at->y));
            }
            return 0;
        }
        if (argc >= 5 && std::wstring(argv[3]) == L"registry") {
            // Every Blueprint class from the asset registry matching argv[4]; with argv[5] (a path),
            // that class loaded and one placed, held, removed.
            std::string filter(argv[4], argv[4] + std::wcslen(argv[4]));
            const auto t = std::chrono::steady_clock::now();
            const auto all = mmod::unreal::registry_classes(*reader, process, *helper, *pe, &why);
            std::printf("%zu Blueprint classes in %.0f ms%s%s\n", all.size(),
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(), all.empty() ? ": " : "",
                        all.empty() ? why.c_str() : "");
            int shown = 0;
            for (const auto& c : all) {
                if (c.find(filter) != std::string::npos && shown++ < 25) std::printf("  %s (%s)\n", c.c_str(),
                    reader->find_class(c.substr(c.rfind('.') + 1)) ? "loaded" : "not loaded");
            }
            if (argc >= 6) {
                std::string path(argv[5], argv[5] + std::wcslen(argv[5]));
                const auto cls = mmod::unreal::load_class(*reader, process, *helper, *pe, path, &why);
                if (!cls) {
                    std::printf("load: %s\n", why.c_str());
                    return 1;
                }
                std::printf("loaded %s\n", reader->object_name(*cls).c_str());
                const auto front = mmod::unreal::in_front_of_player(*reader, process, *helper, *pe, 300, &why);
                const auto actor = front ? mmod::unreal::spawn_actor_class(*reader, process, *helper, *pe, *cls, front->first, front->second, &why)
                                         : std::nullopt;
                if (!actor) {
                    std::printf("spawn: %s\n", why.c_str());
                    return 1;
                }
                std::printf("placed %s\n", reader->object_name(*actor).c_str());
                std::fflush(stdout);
                if (const char* shot = std::getenv("MMOD_PROBE_SHOT")) {
                    Sleep(1500);
                    const std::string command = std::string("HighResShot ") + shot;
                    std::printf("%s: %s\n", command.c_str(),
                                mmod::unreal::run_console_command(*reader, process, *helper, *pe, command, &why) ? "ran" : why.c_str());
                    std::fflush(stdout);
                }
                const char* hold = std::getenv("MMOD_PROBE_HOLD");
                Sleep(hold ? std::atoi(hold) : 1000);
                std::printf("removed: %s\n", mmod::unreal::remove_actor(*reader, process, *helper, *pe, *actor, &why) ? "yes" : why.c_str());
            }
            return 0;
        }
        if (argc >= 5 && std::wstring(argv[3]) == L"spawn") {
            // Spawning: the loaded classes matching argv[4]; with argv[5], one placed 3 m in front,
            // held for MMOD_PROBE_HOLD ms, then taken out.
            std::string filter(argv[4], argv[4] + std::wcslen(argv[4]));
            const auto t = std::chrono::steady_clock::now();
            const auto classes = mmod::unreal::spawnable_classes(*reader, filter, 30);
            std::printf("%zu class(es) in %.0f ms:", classes.size(),
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
            for (const auto& c : classes) std::printf(" %s", c.c_str());
            std::printf("\n");
            if (argc >= 6) {
                std::string name(argv[5], argv[5] + std::wcslen(argv[5]));
                const auto front = mmod::unreal::in_front_of_player(*reader, process, *helper, *pe, 300, &why);
                const auto actor = front ? mmod::unreal::spawn_actor(*reader, process, *helper, *pe, name, front->first, front->second, &why)
                                         : std::nullopt;
                if (!actor) {
                    std::printf("spawn: %s\n", why.c_str());
                    return 1;
                }
                const auto at = mmod::unreal::fast_location(*reader, process, *actor);
                if (const auto me = mmod::unreal::fast_location(*reader, process, reader->player_pawn())) {
                    std::printf("player at %.0f, %.0f, %.0f\n", me->x, me->y, me->z);
                }
                if (const auto rootField = reader->find_property(reader->class_of(*actor), "RootComponent")) {
                    const auto root = process.read<Address>(*actor + rootField->offset).value_or(0);
                    std::printf("root component %s (%s)\n", root ? reader->object_name(root).c_str() : "none",
                                root ? reader->class_name(root).c_str() : "-");
                }
                for (const auto& p : reader->properties(reader->class_of(*actor))) {
                    if (!p.is_object()) continue;
                    const auto o = process.read<Address>(*actor + p.offset).value_or(0);
                    if (!o || !reader->is_object(o) || !reader->class_name(o).ends_with("Component")) continue;
                    std::string mesh;
                    if (const auto m = reader->find_property(reader->class_of(o), "StaticMesh")) {
                        const auto sm = process.read<Address>(o + m->offset).value_or(0);
                        mesh = sm ? reader->object_name(sm) : "(none)";
                    }
                    std::string visible;
                    if (const auto v = reader->find_property(reader->class_of(o), "bVisible")) visible = " " + reader->format_value(o, *v);
                    if (const auto h = reader->find_property(reader->class_of(o), "bHiddenInGame")) visible += " hidden=" + reader->format_value(o, *h);
                    std::printf("  %s: %s %s%s\n", p.name.c_str(), reader->class_name(o).c_str(), mesh.c_str(), visible.c_str());
                }
                std::printf("placed %s (%s) at %.0f, %.0f, %.0f (asked %.0f, %.0f, %.0f)\n", reader->object_name(*actor).c_str(),
                            reader->class_name(*actor).c_str(), at ? at->x : 0, at ? at->y : 0, at ? at->z : 0, front->first.x,
                            front->first.y, front->first.z);
                std::fflush(stdout);
                const char* hold = std::getenv("MMOD_PROBE_HOLD");
                Sleep(hold ? std::atoi(hold) : 1000);
                std::printf("removed: %s\n", mmod::unreal::remove_actor(*reader, process, *helper, *pe, *actor, &why) ? "yes" : why.c_str());
            }
            return 0;
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"photo") {
            // Photo tools: the free camera with a narrow view and depth of field, the sun low in the
            // east; held for a screenshot (MMOD_PROBE_HOLD ms), then all put back.
            auto cam = mmod::unreal::start_free_camera(*reader, process, *helper, *pe, &why);
            if (!cam) {
                std::printf("free camera: %s\n", why.c_str());
                return 1;
            }
            const auto rot = mmod::unreal::view_rotation(*reader, process, *cam);
            mmod::unreal::move_free_camera(*reader, process, *helper, *pe, *cam, {cam->at.x, cam->at.y, cam->at.z + 150},
                                           rot ? *rot : mmod::unreal::Position{}, &why);
            const auto fov = mmod::unreal::free_camera_fov(*reader, process, *cam);
            std::printf("camera fov %.1f\n", fov ? *fov : -1.0);
            const double newFov = argc >= 5 ? _wtof(argv[4]) : 60;
            const double focus = argc >= 6 ? _wtof(argv[5]) : 300;
            if (!mmod::unreal::set_free_camera_lens(*reader, process, *cam, newFov, focus, 1.4, &why)) std::printf("lens: %s\n", why.c_str());
            std::printf("fov now %.1f\n", mmod::unreal::free_camera_fov(*reader, process, *cam).value_or(-1));
            const auto suns = mmod::unreal::find_suns(*reader, process, *helper, *pe, &why);
            std::printf("%zu sun(s)%s%s\n", suns.size(), suns.empty() ? ": " : "", suns.empty() ? why.c_str() : "");
            for (const auto& sun : suns) std::printf("  %s at pitch %.1f yaw %.1f\n", reader->object_name(sun.actor).c_str(), sun.rotation.x, sun.rotation.y);
            const char* height = std::getenv("MMOD_PROBE_SUN");
            if (!suns.empty() && height && !mmod::unreal::set_suns(*reader, process, *helper, *pe, suns, std::atof(height), 90, &why)) {
                std::printf("sun: %s\n", why.c_str());
            }
            if (height && !suns.empty()) {
                Sleep(500);
                std::printf("suns held after 0.5 s: %d of %zu\n",
                            mmod::unreal::suns_held(*reader, process, *helper, *pe, suns, std::atof(height), 90), suns.size());
            }
            if (height) {
                for (const auto& sun : mmod::unreal::find_suns(*reader, process, *helper, *pe, &why)) {
                    std::printf("  now %s at pitch %.1f yaw %.1f\n", reader->object_name(sun.actor).c_str(), sun.rotation.x, sun.rotation.y);
                }
            }
            std::fflush(stdout);
            if (const char* shot = std::getenv("MMOD_PROBE_SHOT")) {
                // The game's own screenshot (saved in its Saved\Screenshots folder), so its window
                // needn't be brought to the front.
                Sleep(1500);
                const std::string command = std::string("HighResShot ") + shot;
                std::printf("%s: %s\n", command.c_str(),
                            mmod::unreal::run_console_command(*reader, process, *helper, *pe, command, &why) ? "ran" : why.c_str());
                std::fflush(stdout);
            }
            const char* hold = std::getenv("MMOD_PROBE_HOLD");
            Sleep(hold ? std::atoi(hold) : 4000);
            if (!suns.empty() && !mmod::unreal::restore_suns(*reader, process, *helper, *pe, suns, &why)) std::printf("sun back: %s\n", why.c_str());
            if (!mmod::unreal::stop_free_camera(*reader, process, *helper, *pe, *cam, &why)) std::printf("stop: %s\n", why.c_str());
            std::printf("all back\n");
            return 0;
        }
        if (argc >= 4 && std::wstring(argv[3]) == L"go") {
            // As the map's double-click does: onto the ground 20 m east, look, then back where we were.
            const auto z = mmod::unreal::ground_height(*reader, process, *helper, *pe, at->x + 2000, at->y, at->z + 5000, at->z - 20000, &why);
            if (!z) return 1;
            const mmod::unreal::Position to{at->x + 2000, at->y, *z + 120};
            if (!mmod::unreal::set_actor_location(*reader, process, *helper, *pe, reader->player_pawn(), to, &why)) {
                std::printf("go: %s\n", why.c_str());
                return 1;
            }
            for (int i = 0; i < 6; ++i) {
                Sleep(500);
                if (const auto now = mmod::unreal::fast_location(*reader, process, reader->player_pawn())) {
                    std::printf("  after %.1f s: %.1f, %.1f, %.1f\n", (i + 1) * 0.5, now->x, now->y, now->z);
                }
            }
            if (!mmod::unreal::set_actor_location(*reader, process, *helper, *pe, reader->player_pawn(), *at, &why)) {
                std::printf("back: %s\n", why.c_str());
                return 1;
            }
            Sleep(500);
            if (const auto now = mmod::unreal::fast_location(*reader, process, reader->player_pawn())) {
                std::printf("back at %.1f, %.1f, %.1f\n", now->x, now->y, now->z);
            }
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"fn:", 0) == 0) {
        // One function's parameters with their FProperty flags, e.g. fn:LineTraceSingle
        std::string name;
        for (wchar_t* c = argv[2] + 3; *c; ++c) name += static_cast<char>(*c);
        for (const auto& o : reader->find_objects(name, 20)) {
            if (o.name != name || o.class_name != "Function") continue;
            std::printf("%s.%s:\n", reader->object_name(reader->outer_of(o.address)).c_str(), name.c_str());
            for (const auto& p : reader->own_properties(o.address)) {
                const auto flags = process.read<std::uint64_t>(p.field + reader->layout().property_array_dim + 8).value_or(0);
                std::printf("    0x%02X %-24s %-16s size %-4d flags %llX\n", p.offset, p.name.c_str(), p.type.c_str(),
                            p.element_size, static_cast<unsigned long long>(flags));
            }
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"funcs") {
        // The player pawn's class chain and each class's functions (UStruct::Children, a UField
        // list: Next at 0x28), with their parameters and FProperty flags (0x38).
        const Address pawn = reader->player_pawn();
        const std::size_t children = reader->layout().struct_properties - 8;
        int shown = 0;
        for (Address c = reader->class_of(pawn); c && shown < 60; c = reader->super_of(c)) {
            std::printf("class %s:\n", reader->object_name(c).c_str());
            for (Address f = process.read<Address>(c + children).value_or(0); f && shown < 60;
                 f = process.read<Address>(f + 0x28).value_or(0)) {
                std::printf("  %s (%s) flags %X:", reader->object_name(f).c_str(), reader->class_name(f).c_str(),
                            process.read<std::uint32_t>(f + 0xB0).value_or(0));
                for (const auto& p : reader->own_properties(f)) {
                    const auto flags = process.read<std::uint64_t>(p.field + reader->layout().property_array_dim + 8).value_or(0);
                    std::printf(" %s:%s@%X[%llX]", p.name.c_str(), p.type.c_str(), p.offset, static_cast<unsigned long long>(flags));
                }
                std::printf("\n");
                ++shown;
            }
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"plan") {
        // What MMOD's console would call, worked out read-only.
        std::string why;
        const auto pe = mmod::unreal::find_process_event(*reader, process, &why);
        if (!pe) {
            std::printf("ProcessEvent: %s\n", why.c_str());
            return 1;
        }
        std::printf("ProcessEvent: slot %d (0x%X), code %llX, FunctionFlags at 0x%X\n", pe->slot, pe->slot * 8,
                    static_cast<unsigned long long>(pe->code), pe->flags_offset);
        for (const char* fn : {"ExecuteConsoleCommand", "SpawnObject"}) {
            for (const auto& o : reader->find_objects(fn, 20)) {
                if (o.name != fn || o.class_name != "Function") continue;
                std::printf("%s.%s: flags %X, parms %d, size 0x%X, return 0x%X\n",
                            reader->object_name(reader->outer_of(o.address)).c_str(), fn,
                            process.read<std::uint32_t>(o.address + pe->flags_offset).value_or(0),
                            process.read<std::uint8_t>(o.address + pe->flags_offset + 4).value_or(0),
                            process.read<std::uint16_t>(o.address + pe->flags_offset + 6).value_or(0),
                            process.read<std::uint16_t>(o.address + pe->flags_offset + 8).value_or(0));
                for (const auto& p : reader->own_properties(o.address)) {
                    std::printf("    0x%02X %-22s %-16s size %d\n", p.offset, p.name.c_str(), p.type.c_str(), p.element_size);
                }
            }
        }
        const auto state = mmod::unreal::console_state(*reader, process);
        std::printf("engine %llX, viewport %llX, console %llX, keys:", static_cast<unsigned long long>(state.engine),
                    static_cast<unsigned long long>(state.viewport), static_cast<unsigned long long>(state.console));
        for (const auto& k : state.keys) std::printf(" %s", k.c_str());
        std::printf("\n");
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]) == L"pe") {
        // ProcessEvent candidates in UObject's vtable: functions that test a UFunction's flags for
        // FUNC_Native (0x400) and FUNC_HasOutParms (0x400000), the way ProcessEvent does.
        Address cdo = 0;
        for (const auto& o : reader->find_objects("Default__Object", 20, true)) {
            if (o.name == "Default__Object") cdo = o.address;
        }
        if (!cdo) {
            std::printf("no Default__Object\n");
            return 1;
        }
        const Address vtable = process.read<Address>(cdo).value_or(0);
        std::printf("Default__Object at %llX, vtable %llX\n", static_cast<unsigned long long>(cdo),
                    static_cast<unsigned long long>(vtable));
        for (int i = 0; i < 0x120; ++i) {
            const Address fn = process.read<Address>(vtable + i * 8).value_or(0);
            if (!fn) break;
            const auto code = mmod::disassemble(process, fn, 160);
            // Every flag test on memory in the function's first instructions (up to its first ret).
            std::string tests;
            int count = 0;
            for (const auto& ins : code) {
                if (ins.text.rfind("ret", 0) == 0) break;
                if (ins.text.rfind("test ", 0) != 0 || ins.text.find("ptr [") == std::string::npos) continue;
                tests += ins.text + " ; ";
                ++count;
            }
            if (count >= 2) std::printf("  [%d] 0x%X: %llX  %s\n", i, i * 8, static_cast<unsigned long long>(fn), tests.c_str());
            if (i == 0x11F) std::printf("(scanned %d entries)\n", i + 1);
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"find:", 0) == 0) {
        // Objects whose name has this text, with their class and outers, e.g. find:Fog
        std::string text;
        for (wchar_t* c = argv[2] + 5; *c; ++c) text += static_cast<char>(*c);
        for (const auto& o : reader->find_objects(text, 60)) {
            std::printf("%-50s %-36s in %s / %s\n", o.name.c_str(), o.class_name.c_str(),
                        reader->object_name(reader->outer_of(o.address)).c_str(),
                        reader->class_name(reader->outer_of(reader->outer_of(o.address))).c_str());
        }
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"name:", 0) == 0) {
        // The FName with this index, e.g. name:0xDDD
        const auto index = static_cast<std::uint32_t>(std::wcstoul(argv[2] + 5, nullptr, 0));
        std::printf("name 0x%X = %s\n", index, reader->name(index).c_str());
        return 0;
    }
    if (argc >= 3 && std::wstring(argv[2]).rfind(L"obj:", 0) == 0) {
        // Every field of one object (Default__ objects too), e.g. obj:Default__InputSettings
        // [filter]: obj:Default__InputSettings/Console
        std::string spec;
        for (wchar_t* c = argv[2] + 4; *c; ++c) spec += static_cast<char>(*c);
        const auto slash = spec.find('/');
        const std::string name = spec.substr(0, slash);
        const std::string filter = slash == std::string::npos ? std::string() : spec.substr(slash + 1);
        for (const auto& o : reader->find_objects(name, 5, true)) {
            if (o.name != name) continue;
            std::printf("%s (%s) at %llX\n", reader->path_name(o.address).c_str(), o.class_name.c_str(),
                        static_cast<unsigned long long>(o.address));
            for (const auto& q : reader->properties(reader->class_of(o.address))) {
                if (!filter.empty() && q.name.find(filter) == std::string::npos) continue;
                std::printf("    0x%04X %-40s %-20s %s\n", q.offset, q.name.c_str(), q.type.c_str(),
                            reader->format_value(o.address, q).substr(0, 80).c_str());
            }
        }
        return 0;
    }
    if (argc >= 3) {
        std::string wanted;
        for (wchar_t* c = argv[2]; *c; ++c) wanted += static_cast<char>(*c);
        // "class:Name" lists instances of a class; anything else searches object names.
        if (wanted.rfind("class:", 0) == 0) {
            const std::string cls = wanted.substr(6);
            for (std::int32_t i = 0; i < reader->object_count(); ++i) {
                const Address obj = reader->object_at(i);
                if (obj && reader->class_name(obj) == cls) {
                    std::printf("  [%d] %s\n", i, reader->path_name(obj).c_str());
                }
            }
        } else {
            for (const auto& o : reader->find_objects(wanted, 30)) {
                std::printf("  [%d] %s (%s)\n", o.index, reader->path_name(o.address).c_str(), o.class_name.c_str());
            }
        }
    }
    return 0;
}
