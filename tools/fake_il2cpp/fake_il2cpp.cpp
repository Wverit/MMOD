// A tiny stand-in for a Unity IL2CPP game's runtime (GameAssembly.dll), for MMOD's tests: it
// exports the il2cpp_* functions MMOD's helper calls, answering from the same small made-up game
// as tools/fake_mono (Game.PlayerStats, Game.Inventory, Game.GameManager, an enum and a nested
// class), laid out the way IL2CPP lays it out: an object starts with its class, then its monitor,
// then its fields; a MethodInfo starts with the method's compiled code.
// MMOD-TestTarget.exe loads it when started with --il2cpp. Game.GameManager also has static methods
// MMOD can call (il2cpp_runtime_invoke): ThreadId(), AddGold(int), Heal(PlayerStats, float),
// Greet(string), Fail(); System.Object.ToString gives their results as text.

#include <windows.h>
#include <d3d11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define EXPORT extern "C" __declspec(dllexport)

namespace {

using U32 = std::uint32_t;
struct Class;
struct Image;

struct Type {
    int code = 0;
    const char* name = "";
    Class* klass = nullptr;
};

struct Field {
    const char* name;
    Type* type;
    std::size_t offset;
    int flags;
};

struct Method {
    void* code;  // first, like IL2CPP's MethodInfo::methodPointer
    const char* name;
    Class* klass;   // followed by a pointer, like in MethodInfo (so it never looks like an object)
    Type* returns;
    std::vector<Type*> params;
    U32 flags;
    std::vector<const char*> names = {};
    // Methods MMOD may call: what runs (self, params as IL2CPP passes them; *exception to throw).
    void* (*invoke)(void* self, void** params, void** exception) = nullptr;
};

struct Class {
    const char* ns;
    const char* name;
    Image* image;
    U32 token;
    Class* parent;
    Class* outer;
    std::int32_t size;
    bool value_type;
    Type* enum_base;
    std::vector<Field> fields;
    std::vector<Method> methods;
    Type type{};
    alignas(8) unsigned char statics[64]{};
    bool has_statics = false;
    int flags = 0x100001;
};

struct Image {
    const char* name;
    const char* file;
    std::vector<Class*> classes;
};

struct Assembly {
    Image* image;
};

struct StringObject {
    void* klass;
    void* monitor;
    std::int32_t length;
    wchar_t chars[128];
};
struct BoxObject {  // a boxed int32, what IL2CPP returns for a method returning int
    void* klass;
    void* monitor;
    std::int32_t value;
};
struct FloatBox {  // a boxed float (Time.timeScale)
    void* klass;
    void* monitor;
    float value;
};
struct InventoryObject {
    void* klass;
    void* monitor;
    std::int32_t coins;
    std::int32_t items;
};
struct PlayerObject {
    void* klass;
    void* monitor;
    float health;
    std::int32_t gold;
    double speed;
    StringObject* name;
    InventoryObject* inventory;
    std::uint8_t alive;
};
struct ManagerObject {
    void* klass;
    void* monitor;
    PlayerObject* player;
    std::int32_t level;
};
// An obfuscated class (names in Malayalam letters, as some obfuscators make them).
struct ObfObject {
    void* vtable;
    void* sync;
    float value;        // 0x10
    std::int32_t prop;  // 0x14: a property's backing field
    ObfObject* self;    // 0x18
};
// A tiny Unity scene (UnityEngine.GameObject / Transform and the methods MMOD's scene view calls).
struct TransformObject;
struct HealthComponentObject;
struct GameObjectObject {
    void* klass;
    void* monitor;
    std::int32_t id;
    const wchar_t* name;
    std::uint8_t active;
    TransformObject* transform;
    HealthComponentObject* health = nullptr;  // a component of the game's own (the Player has one)
    std::int32_t scene = 7;                    // its scene's handle; 0: in none (a prefab)
};
struct HealthComponentObject {  // Game.PlayerHealth : UnityEngine.Component
    void* klass;
    void* monitor;
    void* cached;  // m_CachedPtr
    float health;
};
struct TransformObject {
    void* klass;
    void* monitor;
    GameObjectObject* owner;
    TransformObject* parent;
    std::vector<TransformObject*>* children;
    float position[3];
    float scale[3];
    float rotation[4] = {0, 0, 0, 1};  // (x, y, z, w)
};
// The map's camera (UnityEngine.Camera : Behaviour : Component) and its picture (RenderTexture):
// a real Direct3D 11 texture (see the drawing thread below).
struct RenderTextureObject;
struct CameraObject {
    void* klass;
    void* monitor;
    GameObjectObject* owner;  // where tOwner (Component.get_gameObject) finds it
    std::int32_t id;
    std::uint8_t enabled;
    std::int32_t renders;
    RenderTextureObject* target;
    float depth = 0;
    float fov = 60;
};
// The scene's sun (RenderSettings.sun): a Light component on the "Light" object.
struct LightObject {
    void* klass;
    void* monitor;
    GameObjectObject* owner;
};
struct RenderTextureObject {
    void* klass;
    void* monitor;
    std::int32_t id;
    std::int32_t width;
    std::int32_t height;
    ID3D11Texture2D* texture;
};
struct ArrayObject {  // {class, monitor, bounds, length, items...}
    void* klass;
    void* monitor;
    void* bounds;
    std::uintptr_t length;
    void* items[16];
};
struct Vector3Box {
    void* klass;
    void* monitor;
    float v[3];
};
struct QuaternionBox {
    void* klass;
    void* monitor;
    float v[4];
};
#define OBF_NS "\xE0\xB4\xA0\xE0\xB4\xA1"
#define OBF_CLASS "\xE0\xB4\xA2\xE0\xB4\xA3"
#define OBF_VALUE "\xE0\xB4\xA4"
#define OBF_INSTANCE "\xE0\xB4\xA5"
#define OBF_METHOD "\xE0\xB4\xA6"
#define OBF_PROP "\xE0\xB4\xA7"
struct ManagerStatics {
    ManagerObject* instance;
    std::int32_t difficulty;
};
// Objects' layouts: offsets and sizes follow the build (the 32-bit one, for 32-bit games' tests,
// has 4-byte pointers and an 8-byte object header).
constexpr std::uint32_t kHeader = 2 * sizeof(void*);
#define O(type, field) static_cast<std::uint32_t>(offsetof(type, field))

__declspec(noinline) void take_damage(PlayerObject* self, float amount) {
    self->health = self->health - amount;
}
__declspec(noinline) float get_health(PlayerObject* self) {
    return self->health;
}
__declspec(noinline) float obf_value(ObfObject* self) {
    return self->value * 2.0f;  // unlike get_health, so no linker merges the two
}
volatile float g_seen = 0;
__declspec(noinline) void manager_update(ManagerObject* self) {
    take_damage(self->player, 0.0f);
    g_seen = get_health(self->player);  // a call to code shared by two methods (see get_Weight)
}

// Methods MMOD can call (see "Calls" below).
void* callThreadId(void*, void**, void**);
void* callAddGold(void*, void** params, void**);
void* callHeal(void*, void** params, void** exception);
void* callGreet(void*, void** params, void**);
void* callPlayer(void*, void**, void**);
void* callFail(void*, void**, void** exception);
// A struct with methods (Game.Vec2 {float x, y}): called with its data, not a box. GameManager.spawn
// is one, a static field.
__declspec(noinline) void vec2_scale(float* v, float factor) {
    v[0] *= factor;
    v[1] *= factor;
}
void* callVec2Scale(void* self, void** params, void**) {
    vec2_scale(static_cast<float*>(self), *static_cast<float*>(params[0]));
    return nullptr;
}
void* callVec2Sum(void* self, void**, void**);
void* callToString(void* self, void**, void**);
void* callInt32ToString(void* self, void**, void**);
void* callSingleToString(void* self, void**, void**);
void* callVector3ToString(void* self, void**, void**);
void* timeScale(void*, void**, void**);
void* setTimeScale(void*, void** params, void**);
void* gravity(void*, void**, void**);
void* setGravity(void*, void** params, void**);
void* cursorLock(void*, void**, void**);
void* setCursorLock(void*, void** params, void**);
void* cursorVisible(void*, void**, void**);
void* setCursorVisible(void*, void** params, void**);
void* callTakeDamage(void* self, void** params, void**);
void* sceneCount(void*, void**, void**);
void* sceneAt(void*, void** params, void**);
void* sceneName(void* self, void**, void**);
void* sceneRoots(void* self, void**, void**);
void* objectFromId(void*, void** params, void**);
void* objectId(void* self, void**, void**);
void* objectName(void* self, void**, void**);
void* goTransform(void* self, void**, void**);
void* goActive(void* self, void**, void**);
void* goSetActive(void* self, void** params, void**);
void* tChildCount(void* self, void**, void**);
void* tChild(void* self, void** params, void** exception);
void* tOwner(void* self, void**, void**);
void* tPosition(void* self, void**, void**);
void* tSetPosition(void* self, void** params, void**);
void* tScale(void* self, void**, void**);
void* tSetScale(void* self, void** params, void**);
void* goComponents(void* self, void** params, void**);
void* goCtor(void* self, void** params, void**);
void* goAddComponent(void* self, void** params, void** exception);
void* goWithTag(void*, void** params, void**);
void* rtCtor(void* self, void** params, void**);
void* camSetTarget(void* self, void** params, void**);
void* camRender(void* self, void**, void**);
void* camSetEnabled(void* self, void** params, void**);
void* nothingCall(void*, void**, void**);
// The free camera: the main camera (its own object, not in the scene's list), rotations and depth.
void* cameraMain(void*, void**, void**);
void* tRotation(void* self, void**, void**);
void* tSetRotation(void* self, void** params, void**);
void* camDepth(void* self, void**, void**);
void* camFov(void* self, void**, void**);
void* camSetFov(void* self, void** params, void**);
void* renderSun(void*, void**, void**);
void* camSetDepth(void* self, void** params, void**);
void* objectDestroy(void*, void** params, void**);
void* tRoot(void* self, void**, void**);
void* physicsRaycast(void*, void** params, void**);
// Spawning: every loaded GameObject, an object's scene, its hide flags, and copies.
void* findAllObjects(void*, void** params, void**);
void* goScene(void* self, void**, void**);
void* objectHideFlags(void*, void**, void**);
void* objectInstantiate(void*, void** params, void**);
void* resourcesLoad(void*, void** params, void**);

struct World {
    Image corlib{"mscorlib.dll", "mscorlib.dll"};
    Image game{"Assembly-CSharp.dll", "Assembly-CSharp.dll"};
    Image unity{"UnityEngine.CoreModule.dll", "UnityEngine.CoreModule.dll"};
    std::vector<Assembly> assemblies{{&corlib}, {&game}, {&unity}};
    std::vector<void*> assemblyList;
    Class object{"System", "Object", &corlib, 0x02000002, nullptr, nullptr, kHeader, false, nullptr, {}, {}};
    Class string{"System", "String", &corlib, 0x02000003, &object, nullptr, kHeader + 4, false, nullptr, {}, {}};
    Class player{"Game", "PlayerStats", &game, 0x02000002, &object, nullptr, sizeof(PlayerObject), false, nullptr, {}, {}};
    Class inventory{"Game", "Inventory", &game, 0x02000003, &object, nullptr, sizeof(InventoryObject), false, nullptr, {}, {}};
    Class manager{"Game", "GameManager", &game, 0x02000004, &object, nullptr, sizeof(ManagerObject), false, nullptr, {}, {}};
    Class difficulty{"Game", "Difficulty", &game, 0x02000005, nullptr, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class settings{"", "Settings", &game, 0x02000006, &object, &manager, kHeader + 8, false, nullptr, {}, {}};
    Class obf{OBF_NS, OBF_CLASS, &game, 0x02000007, &object, nullptr, sizeof(ObfObject), false, nullptr, {}, {}};
    Class int32_box{"System", "Int32", &corlib, 0x02000004, &object, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class vec2{"Game", "Vec2", &game, 0x02000008, nullptr, nullptr, kHeader + 8, true, nullptr, {}, {}};
    Class uobject{"UnityEngine", "Object", &unity, 0x02000002, &object, nullptr, kHeader + 8, false, nullptr, {}, {}};
    Class gameObject{"UnityEngine", "GameObject", &unity, 0x02000003, &uobject, nullptr, sizeof(GameObjectObject), false, nullptr, {}, {}};
    Class component{"UnityEngine", "Component", &unity, 0x02000004, &uobject, nullptr, kHeader + 8, false, nullptr, {}, {}};
    Class transform{"UnityEngine", "Transform", &unity, 0x02000005, &component, nullptr, sizeof(TransformObject), false, nullptr, {}, {}};
    Class vector3{"UnityEngine", "Vector3", &unity, 0x02000006, nullptr, nullptr, kHeader + 12, true, nullptr, {}, {}};
    Class sceneStruct{"UnityEngine.SceneManagement", "Scene", &unity, 0x02000007, nullptr, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class sceneManager{"UnityEngine.SceneManagement", "SceneManager", &unity, 0x02000008, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class array{"System", "Array", &corlib, 0x02000005, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class healthComponent{"Game", "PlayerHealth", &game, 0x02000009, &component, nullptr, sizeof(HealthComponentObject), false, nullptr, {}, {}};
    Class behaviour{"UnityEngine", "Behaviour", &unity, 0x02000009, &component, nullptr, kHeader + 8, false, nullptr, {}, {}};
    Class camera{"UnityEngine", "Camera", &unity, 0x0200000A, &behaviour, nullptr, sizeof(CameraObject), false, nullptr, {}, {}};
    Class renderTexture{"UnityEngine", "RenderTexture", &unity, 0x0200000B, &uobject, nullptr, sizeof(RenderTextureObject), false, nullptr, {}, {}};
    Class physics{"UnityEngine", "Physics", &unity, 0x0200000C, &object, nullptr, kHeader, false, nullptr, {}, {}};
    // The game's speed and gravity (what the cheat library's Unity cheats change).
    Class time{"UnityEngine", "Time", &unity, 0x0200000D, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class light{"UnityEngine", "Light", &unity, 0x0200000E, &behaviour, nullptr, sizeof(LightObject), false, nullptr, {}, {}};
    Class renderSettings{"UnityEngine", "RenderSettings", &unity, 0x0200000F, &uobject, nullptr, kHeader, false, nullptr, {}, {}};
    Class single_box{"System", "Single", &corlib, 0x02000006, &object, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class resources{"UnityEngine", "Resources", &unity, 0x02000010, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class systemType{"System", "Type", &corlib, 0x02000007, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class quaternion{"UnityEngine", "Quaternion", &unity, 0x02000011, nullptr, nullptr, kHeader + 16, true, nullptr, {}, {}};
    // The mouse pointer: held in the window and hidden, as in most first-person games.
    Class cursor{"UnityEngine", "Cursor", &unity, 0x02000012, &object, nullptr, kHeader, false, nullptr, {}, {}};
    std::int32_t cursor_lock = 1;  // CursorLockMode.Locked
    std::int32_t cursor_visible = 0;
    std::vector<GameObjectObject*> assets;  // loaded but in no scene: the prefab Crate and its Lid
    float time_scale = 1.0f;
    float gravity_now[3] = {0.0f, -9.81f, 0.0f};
    std::vector<CameraObject*> cameras;
    std::vector<RenderTextureObject*> textures;
    std::int32_t nextId = -5000;
    std::vector<GameObjectObject*> sceneObjects;  // every object in the fake scene
    std::vector<TransformObject*> sceneRootList;
    Type single{0x0C, "System.Single"};
    Type int32{0x08, "System.Int32"};
    Type float64{0x0D, "System.Double"};
    Type boolean{0x02, "System.Boolean"};
    Type nothing{0x01, "System.Void"};
    PlayerObject* the_player = nullptr;
    PlayerObject* spare_player = nullptr;
    PlayerObject* stray = nullptr;
    ManagerObject* the_manager = nullptr;
    ObfObject* the_obf = nullptr;

    World() {
        for (Class* c : {&object, &string, &player, &inventory, &manager, &difficulty, &settings, &obf, &int32_box, &vec2,
                         &uobject, &gameObject, &component, &transform, &vector3, &sceneStruct, &sceneManager, &array,
                         &healthComponent, &behaviour, &camera, &renderTexture, &physics, &time, &single_box, &light,
                         &renderSettings, &resources, &quaternion, &systemType, &cursor}) {
            c->type = {c->value_type ? 0x11 : 0x12, nullptr, c};
        }
        object.type.name = "System.Object";
        string.type = {0x0E, "System.String", &string};
        player.type.name = "Game.PlayerStats";
        inventory.type.name = "Game.Inventory";
        manager.type.name = "Game.GameManager";
        difficulty.type.name = "Game.Difficulty";
        settings.type.name = "Game.GameManager.Settings";
        obf.type.name = OBF_NS "." OBF_CLASS;
        difficulty.enum_base = &int32;
        difficulty.flags = 0x101;
        settings.flags = 0x100002;
        corlib.classes = {&object, &string, &int32_box, &array, &single_box};
        unity.classes = {&uobject, &gameObject, &component, &transform, &vector3, &sceneStruct, &sceneManager,
                         &behaviour, &camera, &renderTexture, &physics, &time, &light, &renderSettings, &resources, &quaternion,
                         &cursor};
        cursor.type.name = "UnityEngine.Cursor";
        resources.type.name = "UnityEngine.Resources";
        quaternion.type.name = "UnityEngine.Quaternion";
        systemType.type.name = "System.Type";
        quaternion.flags = 0x109;
        quaternion.fields = {{"x", &single, kHeader, 0x06}, {"y", &single, kHeader + 4, 0x06}, {"z", &single, kHeader + 8, 0x06},
                             {"w", &single, kHeader + 12, 0x06}};
        time.type.name = "UnityEngine.Time";
        light.type.name = "UnityEngine.Light";
        renderSettings.type.name = "UnityEngine.RenderSettings";
        single_box.type = {0x0C, "System.Single", &single_box};
        behaviour.type.name = "UnityEngine.Behaviour";
        camera.type.name = "UnityEngine.Camera";
        renderTexture.type.name = "UnityEngine.RenderTexture";
        physics.type.name = "UnityEngine.Physics";
        uobject.type.name = "UnityEngine.Object";
        gameObject.type.name = "UnityEngine.GameObject";
        component.type.name = "UnityEngine.Component";
        transform.type.name = "UnityEngine.Transform";
        vector3.type.name = "UnityEngine.Vector3";
        sceneStruct.type.name = "UnityEngine.SceneManagement.Scene";
        sceneManager.type.name = "UnityEngine.SceneManagement.SceneManager";
        array.type.name = "UnityEngine.GameObject[]";
        vector3.flags = sceneStruct.flags = 0x109;
        healthComponent.type.name = "Game.PlayerHealth";
        healthComponent.fields = {{"m_CachedPtr", &int32, O(HealthComponentObject, cached), 0x01},
                                  {"health", &single, O(HealthComponentObject, health), 0x06}};
        game.classes.push_back(&healthComponent);
        vector3.fields = {{"x", &single, kHeader, 0x06}, {"y", &single, kHeader + 4, 0x06}, {"z", &single, kHeader + 8, 0x06}};
        sceneStruct.fields = {{"m_Handle", &int32, kHeader, 0x01}};
        {
            // Unity's own methods (what MMOD's scene view calls). 0x96: public static; 0x86: public.
            auto m = [](Class& c, const char* n, Type* returns, std::vector<Type*> params, std::uint32_t flags, auto* fn) {
                c.methods.push_back({reinterpret_cast<void*>(fn), n, &c, returns, std::move(params), flags, {}, fn});
            };
            m(sceneManager, "get_sceneCount", &int32, {}, 0x96, &sceneCount);
            m(sceneManager, "GetSceneAt", &sceneStruct.type, {&int32}, 0x96, &sceneAt);
            m(sceneStruct, "get_name", &string.type, {}, 0x86, &sceneName);
            m(sceneStruct, "GetRootGameObjects", &array.type, {}, 0x86, &sceneRoots);
            m(uobject, "FindObjectFromInstanceID", &uobject.type, {&int32}, 0x96, &objectFromId);
            m(uobject, "GetInstanceID", &int32, {}, 0x86, &objectId);
            m(uobject, "get_name", &string.type, {}, 0x86, &objectName);
            m(gameObject, "get_transform", &transform.type, {}, 0x86, &goTransform);
            m(gameObject, "get_activeSelf", &boolean, {}, 0x86, &goActive);
            m(gameObject, "SetActive", &nothing, {&boolean}, 0x86, &goSetActive);
            m(component, "get_gameObject", &gameObject.type, {}, 0x86, &tOwner);
            m(transform, "get_childCount", &int32, {}, 0x86, &tChildCount);
            m(transform, "GetChild", &transform.type, {&int32}, 0x86, &tChild);
            m(transform, "get_position", &vector3.type, {}, 0x86, &tPosition);
            m(transform, "set_position", &nothing, {&vector3.type}, 0x86, &tSetPosition);
            m(transform, "get_localScale", &vector3.type, {}, 0x86, &tScale);
            m(transform, "set_localScale", &nothing, {&vector3.type}, 0x86, &tSetScale);
            m(gameObject, "GetComponentsInternal", &array.type,
              {&object.type, &boolean, &boolean, &boolean, &boolean, &object.type}, 0x81, &goComponents);
            // The map's camera: making objects, a camera drawing into a picture, physics and tags.
            m(gameObject, ".ctor", &nothing, {&string.type}, 0x1886, &goCtor);
            m(gameObject, "AddComponent", &component.type, {&object.type}, 0x86, &goAddComponent);
            m(gameObject, "FindGameObjectsWithTag", &array.type, {&string.type}, 0x96, &goWithTag);
            m(renderTexture, ".ctor", &nothing, {&int32, &int32, &int32}, 0x1886, &rtCtor);
            m(camera, "set_targetTexture", &nothing, {&renderTexture.type}, 0x886, &camSetTarget);
            m(camera, "set_fieldOfView", &nothing, {&single}, 0x886, &camSetFov);
            m(camera, "get_fieldOfView", &single, {}, 0x886, &camFov);
            m(renderSettings, "get_sun", &light.type, {}, 0x896, &renderSun);
            m(camera, "set_nearClipPlane", &nothing, {&single}, 0x886, &nothingCall);
            m(camera, "set_farClipPlane", &nothing, {&single}, 0x886, &nothingCall);
            m(camera, "Render", &nothing, {}, 0x86, &camRender);
            m(behaviour, "set_enabled", &nothing, {&boolean}, 0x886, &camSetEnabled);
            m(transform, "set_rotation", &nothing, {&vector3.type}, 0x886, &tSetRotation);
            m(transform, "get_rotation", &vector3.type, {}, 0x886, &tRotation);
            m(camera, "get_main", &camera.type, {}, 0x896, &cameraMain);
            m(camera, "CopyFrom", &nothing, {&camera.type}, 0x86, &nothingCall);
            m(camera, "get_depth", &single, {}, 0x886, &camDepth);
            m(camera, "set_depth", &nothing, {&single}, 0x886, &camSetDepth);
            m(transform, "get_root", &transform.type, {}, 0x886, &tRoot);
            m(uobject, "Destroy", &nothing, {&uobject.type}, 0x96, &objectDestroy);
            m(time, "get_timeScale", &single, {}, 0x896, &timeScale);
            m(time, "set_timeScale", &nothing, {&single}, 0x896, &setTimeScale);
            m(cursor, "get_lockState", &int32, {}, 0x896, &cursorLock);
            m(cursor, "set_lockState", &nothing, {&int32}, 0x896, &setCursorLock);
            m(cursor, "get_visible", &boolean, {}, 0x896, &cursorVisible);
            m(cursor, "set_visible", &nothing, {&boolean}, 0x896, &setCursorVisible);
            m(physics, "get_gravity", &vector3.type, {}, 0x896, &gravity);
            m(physics, "set_gravity", &nothing, {&vector3.type}, 0x896, &setGravity);
            m(physics, "Raycast", &boolean, {&vector3.type, &vector3.type, &object.type, &single, &int32, &int32}, 0x96, &physicsRaycast);
            m(resources, "FindObjectsOfTypeAll", &array.type, {&object.type}, 0x96, &findAllObjects);
            m(resources, "Load", &uobject.type, {&string.type, &systemType.type}, 0x96, &resourcesLoad);
            m(gameObject, "get_scene", &sceneStruct.type, {}, 0x886, &goScene);
            m(uobject, "get_hideFlags", &int32, {}, 0x886, &objectHideFlags);
            m(uobject, "Instantiate", &uobject.type, {&uobject.type, &vector3.type, &quaternion.type}, 0x96, &objectInstantiate);
        }
        // The scene: Player (with a Hat), Light, and Secret (switched off).
        auto add = [&](std::int32_t id, const wchar_t* n, bool active, TransformObject* parent, float x, float y, float z) {
            auto* go = new GameObjectObject{&gameObject, nullptr, id, n, static_cast<std::uint8_t>(active ? 1 : 0), nullptr};
            auto* t = new TransformObject{&transform, nullptr, go, parent, new std::vector<TransformObject*>, {x, y, z}, {1, 1, 1}};
            go->transform = t;
            if (parent) parent->children->push_back(t);
            else sceneRootList.push_back(t);
            sceneObjects.push_back(go);
            return t;
        };
        TransformObject* hero = add(-1001, L"Player", true, nullptr, 1.5f, 0.0f, -2.0f);
        hero->owner->health = new HealthComponentObject{&healthComponent, nullptr, nullptr, 75.0f};
        add(-1002, L"Hat", true, hero, 1.5f, 1.8f, -2.0f);
        add(-1003, L"Light", true, nullptr, 0.0f, 10.0f, 0.0f);
        add(-1004, L"Secret", false, nullptr, 5.0f, 0.0f, 5.0f);
        {
            // A prefab (kept switched off, as some are) with a part.
            auto* crate = new GameObjectObject{&gameObject, nullptr, -2001, L"Crate", 0, nullptr, nullptr, 0};
            crate->transform = new TransformObject{&transform, nullptr, crate, nullptr, new std::vector<TransformObject*>, {0, 0, 0}, {1, 1, 1}};
            auto* lid = new GameObjectObject{&gameObject, nullptr, -2002, L"Lid", 1, nullptr, nullptr, 0};
            lid->transform = new TransformObject{&transform, nullptr, lid, crate->transform, new std::vector<TransformObject*>, {0, 1, 0}, {1, 1, 1}};
            crate->transform->children->push_back(lid->transform);
            assets = {crate, lid};
        }
        game.classes = {&player, &inventory, &manager, &difficulty, &settings, &obf, &vec2};
        vec2.type.name = "Game.Vec2";
        vec2.flags = 0x109;  // public sealed sequential
        vec2.fields = {{"x", &single, kHeader, 0x06}, {"y", &single, kHeader + 4, 0x06}};
        vec2.methods = {{reinterpret_cast<void*>(&vec2_scale), "Scale", &vec2, &nothing, {&single}, 0x86, {"factor"}, &callVec2Scale},
                        {reinterpret_cast<void*>(&callVec2Sum), "Sum", &vec2, &int32, {}, 0x86, {}, &callVec2Sum}};
        for (auto& a : assemblies) assemblyList.push_back(&a);

        player.fields = {{"health", &single, O(PlayerObject, health), 0x01}, {"gold", &int32, O(PlayerObject, gold), 0x06},
                         {"speed", &float64, O(PlayerObject, speed), 0x01}, {"name", &string.type, O(PlayerObject, name), 0x06},
                         {"inventory", &inventory.type, O(PlayerObject, inventory), 0x06}, {"alive", &boolean, O(PlayerObject, alive), 0x06},
                         {"count", &int32, 0x00, 0x16}};
        player.methods = {{reinterpret_cast<void*>(&take_damage), "TakeDamage", &player, &nothing, {&single}, 0x86, {"amount"},
                           &callTakeDamage},
                          {reinterpret_cast<void*>(&get_health), "get_Health", &player, &single, {}, 0x886}};
        inventory.fields = {{"coins", &int32, O(InventoryObject, coins), 0x06}, {"items", &int32, O(InventoryObject, items), 0x06}};
        // The same machine code as PlayerStats.get_Health (a float at +0x10): IL2CPP games' linker
        // merges identical methods like this, so one piece of code belongs to both.
        inventory.methods = {{reinterpret_cast<void*>(&get_health), "get_Weight", &inventory, &single, {}, 0x886}};
        manager.fields = {{"instance", &manager.type, 0x00, 0x16}, {"difficulty", &difficulty.type, O(ManagerStatics, difficulty), 0x16},
                          {"MaxPlayers", &int32, 0x00, 0x56}, {"player", &player.type, O(ManagerObject, player), 0x06},
                          {"level", &int32, O(ManagerObject, level), 0x06},
                          {"ghost", &obf.type, 0x10, 0x16},  // a real name for the obfuscated class: a clue
                          {"spawn", &vec2.type, 0x20, 0x16}};  // a struct, in the static data itself
        manager.methods = {{reinterpret_cast<void*>(&manager_update), "Update", &manager, &nothing, {}, 0x81}};
        // Static methods to call (flags 0x96: public static). Their "code" is the function that runs.
        auto callable = [&](const char* n, Type* returns, std::vector<Type*> params, auto* fn, std::vector<const char*> names) {
            manager.methods.push_back({reinterpret_cast<void*>(fn), n, &manager, returns, std::move(params), 0x96, std::move(names), fn});
        };
        callable("ThreadId", &int32, {}, &callThreadId, {});
        callable("AddGold", &nothing, {&int32}, &callAddGold, {"amount"});
        callable("Heal", &nothing, {&player.type, &single}, &callHeal, {"player", "amount"});
        callable("Greet", &string.type, {&string.type}, &callGreet, {"name"});
        callable("Fail", &nothing, {}, &callFail, {});
        callable("Player", &player.type, {}, &callPlayer, {});
        object.methods = {{reinterpret_cast<void*>(&callToString), "ToString", &object, &string.type, {}, 0x1C6, {}, &callToString}};
        // A struct's own override: like IL2CPP's, it's called with the struct's data (unboxed), not the box.
        int32_box.methods = {{reinterpret_cast<void*>(&callInt32ToString), "ToString", &int32_box, &string.type, {}, 0x1C6, {}, &callInt32ToString}};
        single_box.methods = {{reinterpret_cast<void*>(&callSingleToString), "ToString", &single_box, &string.type, {}, 0x1C6, {}, &callSingleToString}};
        vector3.methods.push_back({reinterpret_cast<void*>(&callVector3ToString), "ToString", &vector3, &string.type, {}, 0x1C6, {}, &callVector3ToString});
        difficulty.fields = {{"value__", &int32, kHeader, 0x606}};
        settings.fields = {{"volume", &single, kHeader, 0x06}};
        obf.fields = {{OBF_INSTANCE, &obf.type, 0x00, 0x16}, {OBF_VALUE, &single, O(ObfObject, value), 0x06},
                      {"<" OBF_PROP ">k__BackingField", &int32, O(ObfObject, prop), 0x01}, {"self", &obf.type, O(ObfObject, self), 0x06}};
        obf.methods = {{reinterpret_cast<void*>(&obf_value), OBF_METHOD, &obf, &single, {&single}, 0x86, {OBF_VALUE}}};
        player.has_statics = manager.has_statics = obf.has_statics = true;

        auto* name = new StringObject{&string, nullptr, 5, {}};
        wcscpy_s(name->chars, L"Gnome");
        auto* bag = new InventoryObject{&inventory, nullptr, 42, 3};
        the_player = new PlayerObject{&player, nullptr, 100.0f, 250, 1.5, name, bag, 1};
        spare_player = new PlayerObject{&player, nullptr, 50.0f, 7, 1.0, name, bag, 1};
        the_manager = new ManagerObject{&manager, nullptr, the_player, 3};
        stray = new PlayerObject{&player, nullptr, 0.0f, 0, 0.0, reinterpret_cast<StringObject*>(0x123458), nullptr, 7};
        auto* statics = reinterpret_cast<ManagerStatics*>(manager.statics);
        statics->instance = the_manager;
        statics->difficulty = 2;
        *reinterpret_cast<std::int32_t*>(player.statics) = 2;
        the_obf = new ObfObject{&obf, nullptr, 77.0f, 5, nullptr};
        the_obf->self = the_obf;
        *reinterpret_cast<ObfObject**>(obf.statics) = the_obf;
        *reinterpret_cast<ObfObject**>(manager.statics + 0x10) = the_obf;
        reinterpret_cast<float*>(manager.statics + 0x20)[0] = 3.0f;  // spawn = (3, 4)
        reinterpret_cast<float*>(manager.statics + 0x20)[1] = 4.0f;
    }
};

World& world() {
    static World* w = new World;
    return *w;
}

char* copy(const char* s) {
    const std::size_t n = std::strlen(s) + 1;
    char* out = static_cast<char*>(std::malloc(n));
    std::memcpy(out, s, n);
    return out;
}

// ---- Calls (il2cpp_runtime_invoke) ---------------------------------------------------------------

StringObject* newString(const std::wstring& text) {
    auto* s = new StringObject{&world().string, nullptr, 0, {}};
    wcsncpy_s(s->chars, text.c_str(), _TRUNCATE);
    s->length = static_cast<std::int32_t>(std::wcslen(s->chars));
    return s;
}
// ---- The fake Unity scene's methods ----
Vector3Box* vector(const float* v) { return new Vector3Box{&world().vector3, nullptr, {v[0], v[1], v[2]}}; }
GameObjectObject* byId(std::int32_t id) {
    for (auto* go : world().sceneObjects) {
        if (go->id == id) return go;
    }
    for (auto* go : world().assets) {
        if (go->id == id) return go;
    }
    return nullptr;
}
void* sceneCount(void*, void**, void**) { return new BoxObject{&world().int32_box, nullptr, 1}; }
void* sceneAt(void*, void** params, void**) {
    return new BoxObject{&world().sceneStruct, nullptr, 7 + *static_cast<std::int32_t*>(params[0])};  // a Scene: its handle
}
void* sceneName(void* self, void**, void**) {
    return newString(*static_cast<std::int32_t*>(self) == 7 ? L"FakeLevel" : L"?");
}
void* sceneRoots(void*, void**, void**) {
    auto* a = new ArrayObject{&world().array, nullptr, nullptr, 0, {}};
    for (auto* t : world().sceneRootList) a->items[a->length++] = t->owner;
    return a;
}
void* objectFromId(void*, void** params, void**) {
    const std::int32_t id = *static_cast<std::int32_t*>(params[0]);
    if (void* go = byId(id)) return go;
    for (auto* c : world().cameras) {
        if (c->id == id) return c;
    }
    for (auto* t : world().textures) {
        if (t->id == id) return t;
    }
    return nullptr;
}
void* objectId(void* self, void**, void**) {
    void* klass = *static_cast<void**>(self);
    std::int32_t id = static_cast<GameObjectObject*>(self)->id;
    if (klass == &world().camera) id = static_cast<CameraObject*>(self)->id;
    if (klass == &world().renderTexture) id = static_cast<RenderTextureObject*>(self)->id;
    return new BoxObject{&world().int32_box, nullptr, id};
}
void* objectName(void* self, void**, void**) { return newString(static_cast<GameObjectObject*>(self)->name); }
void* goTransform(void* self, void**, void**) { return static_cast<GameObjectObject*>(self)->transform; }
void* goActive(void* self, void**, void**) {
    return new BoxObject{&world().int32_box, nullptr, static_cast<GameObjectObject*>(self)->active};
}
void* goSetActive(void* self, void** params, void**) {
    static_cast<GameObjectObject*>(self)->active = *static_cast<std::uint8_t*>(params[0]);
    return nullptr;
}
void* tChildCount(void* self, void**, void**) {
    return new BoxObject{&world().int32_box, nullptr, static_cast<std::int32_t>(static_cast<TransformObject*>(self)->children->size())};
}
void* tChild(void* self, void** params, void** exception) {
    auto* t = static_cast<TransformObject*>(self);
    const auto i = *static_cast<std::int32_t*>(params[0]);
    if (i < 0 || i >= static_cast<std::int32_t>(t->children->size())) {
        *exception = newString(L"UnityException: Transform child out of bounds");
        return nullptr;
    }
    return (*t->children)[static_cast<std::size_t>(i)];
}
void* tOwner(void* self, void**, void**) { return static_cast<TransformObject*>(self)->owner; }
void* tPosition(void* self, void**, void**) { return vector(static_cast<TransformObject*>(self)->position); }
void* tSetPosition(void* self, void** params, void**) {
    std::memcpy(static_cast<TransformObject*>(self)->position, params[0], 12);
    return nullptr;
}
void* tScale(void* self, void**, void**) { return vector(static_cast<TransformObject*>(self)->scale); }
void* goComponents(void* self, void**, void**) {
    auto* go = static_cast<GameObjectObject*>(self);
    auto* a = new ArrayObject{&world().array, nullptr, nullptr, 0, {}};
    a->items[a->length++] = go->transform;
    if (go->health) a->items[a->length++] = go->health;
    return a;
}
// ---- The map's camera ----
// --il2cpp also draws with Direct3D 11 (WARP: no graphics card needed), on a thread of its own that
// presents a frame every 16 ms, as a game's rendering thread does; Camera.Render fills the camera's
// picture: its first half of rows one colour, the rest another (to see which way up it comes).
ID3D11Device* g_device = nullptr;
std::atomic<ID3D11Texture2D*> g_drawTarget{nullptr};
std::atomic<bool> g_drawWanted{false};

void* goCtor(void* self, void** params, void**) {
    auto& w = world();
    auto* go = static_cast<GameObjectObject*>(self);
    const auto* name = static_cast<StringObject*>(params[0]);
    go->id = w.nextId--;
    go->name = _wcsdup(name ? name->chars : L"GameObject");
    go->active = 1;
    go->transform = new TransformObject{&w.transform, nullptr, go, nullptr, new std::vector<TransformObject*>, {0, 0, 0}, {1, 1, 1}};
    w.sceneObjects.push_back(go);
    w.sceneRootList.push_back(go->transform);
    return nullptr;
}
void* goAddComponent(void* self, void** params, void** exception) {
    auto& w = world();
    if (static_cast<Type*>(params[0])->klass != &w.camera) {
        *exception = newString(L"System.ArgumentException: the fake game only adds cameras");
        return nullptr;
    }
    auto* c = new CameraObject{&w.camera, nullptr, static_cast<GameObjectObject*>(self), w.nextId--, 1, 0, nullptr};
    w.cameras.push_back(c);
    return c;
}
void* goWithTag(void*, void** params, void** exception) {
    const auto* tag = static_cast<StringObject*>(params[0]);
    if (!tag || std::wcscmp(tag->chars, L"Player") != 0) {
        *exception = newString(L"UnityException: Tag is not defined.");
        return nullptr;
    }
    auto* a = new ArrayObject{&world().array, nullptr, nullptr, 0, {}};
    if (auto* player = byId(-1001)) a->items[a->length++] = player;
    return a;
}
void* rtCtor(void* self, void** params, void**) {
    auto& w = world();
    auto* t = static_cast<RenderTextureObject*>(self);
    t->id = w.nextId--;
    t->width = *static_cast<std::int32_t*>(params[0]);
    t->height = *static_cast<std::int32_t*>(params[1]);
    if (g_device) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(t->width);
        desc.Height = static_cast<UINT>(t->height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;  // as Unity makes them
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        g_device->CreateTexture2D(&desc, nullptr, &t->texture);
    }
    w.textures.push_back(t);
    return nullptr;
}
void* camSetTarget(void* self, void** params, void**) {
    static_cast<CameraObject*>(self)->target = static_cast<RenderTextureObject*>(params[0]);
    return nullptr;
}
void* camRender(void* self, void**, void**) {
    auto* c = static_cast<CameraObject*>(self);
    ++c->renders;
    if (c->target && c->target->texture) {
        g_drawTarget = c->target->texture;
        g_drawWanted = true;
    }
    return nullptr;
}
void* camSetEnabled(void* self, void** params, void**) {
    static_cast<CameraObject*>(self)->enabled = *static_cast<std::uint8_t*>(params[0]);
    return nullptr;
}
void* nothingCall(void*, void**, void**) { return nullptr; }
void* cameraMain(void*, void**, void**) {
    auto& w = world();
    static CameraObject* main = [&] {
        auto* go = new GameObjectObject{&w.gameObject, nullptr, -4001, L"Main Camera", 1, nullptr};
        go->transform = new TransformObject{&w.transform, nullptr, go, nullptr, new std::vector<TransformObject*>, {0, 2, -5}, {1, 1, 1}};
        return new CameraObject{&w.camera, nullptr, go, -4002, 1, 0, nullptr, -1.0f};
    }();
    return main;
}
void* tRotation(void* self, void**, void**) {
    const float* q = static_cast<TransformObject*>(self)->rotation;
    return new QuaternionBox{&world().vector3, nullptr, {q[0], q[1], q[2], q[3]}};
}
void* tSetRotation(void* self, void** params, void**) {
    std::memcpy(static_cast<TransformObject*>(self)->rotation, params[0], 16);
    return nullptr;
}
void* camDepth(void* self, void**, void**) { return new FloatBox{&world().single_box, nullptr, static_cast<CameraObject*>(self)->depth}; }
void* camFov(void* self, void**, void**) { return new FloatBox{&world().single_box, nullptr, static_cast<CameraObject*>(self)->fov}; }
void* camSetFov(void* self, void** params, void**) {
    static_cast<CameraObject*>(self)->fov = *static_cast<float*>(params[0]);
    return nullptr;
}
void* renderSun(void*, void**, void**) {
    static LightObject* sun = new LightObject{&world().light, nullptr, static_cast<GameObjectObject*>(byId(-1003))};
    return sun;
}
void* camSetDepth(void* self, void** params, void**) {
    static_cast<CameraObject*>(self)->depth = *static_cast<float*>(params[0]);
    return nullptr;
}
void* objectDestroy(void*, void** params, void**) {
    auto& w = world();
    void* object = params[0];
    if (!object) return nullptr;
    void* klass = *static_cast<void**>(object);
    if (klass == &w.gameObject) {
        auto* go = static_cast<GameObjectObject*>(object);
        std::erase(w.sceneObjects, go);
        std::erase(w.sceneRootList, go->transform);
        std::erase_if(w.cameras, [go](CameraObject* c) { return c->owner == go; });
    } else if (klass == &w.renderTexture) {
        auto* t = static_cast<RenderTextureObject*>(object);
        std::erase(w.textures, t);
        if (g_drawTarget.load() == t->texture) g_drawTarget = nullptr;
    }
    return nullptr;
}
void* tRoot(void* self, void**, void**) {
    auto* t = static_cast<TransformObject*>(self);
    while (t->parent) t = t->parent;
    return t;
}
// The fake world's floor: y = 0 for 50 m around the middle.
void* physicsRaycast(void*, void** params, void**) {
    const auto* from = static_cast<const float*>(params[0]);
    const auto* dir = static_cast<const float*>(params[1]);
    auto* hit = static_cast<float*>(params[2]);
    const float most = *static_cast<float*>(params[3]);
    bool met = false;
    if (dir[1] < 0 && from[1] >= 0) {
        const float t = -from[1] / dir[1];
        const float x = from[0] + dir[0] * t, z = from[2] + dir[2] * t;
        if (t <= most && std::abs(x) <= 50 && std::abs(z) <= 50) {
            hit[0] = x;
            hit[1] = 0;
            hit[2] = z;
            met = true;
        }
    }
    return new BoxObject{&world().int32_box, nullptr, met ? 1 : 0};
}

void* findAllObjects(void*, void**, void**) {
    auto* a = new ArrayObject{&world().array, nullptr, nullptr, 0, {}};
    for (auto* list : {&world().sceneObjects, &world().assets}) {
        for (auto* go : *list) {
            if (a->length < 16) a->items[a->length++] = go;
        }
    }
    return a;
}
// Resources.Load(path, type): the prefab Crate is at "props/crate"; nothing else is.
void* resourcesLoad(void*, void** params, void**) {
    const auto* path = static_cast<StringObject*>(params[0]);
    return path && std::wcscmp(path->chars, L"props/crate") == 0 ? byId(-2001) : nullptr;
}
void* goScene(void* self, void**, void**) {
    return new BoxObject{&world().sceneStruct, nullptr, static_cast<GameObjectObject*>(self)->scene};
}
void* objectHideFlags(void*, void**, void**) { return new BoxObject{&world().int32_box, nullptr, 0}; }
// Object.Instantiate(original, position, rotation): a copy at the top of the scene, "(Clone)" added.
void* objectInstantiate(void*, void** params, void** exception) {
    auto& w = world();
    auto* original = static_cast<GameObjectObject*>(params[0]);
    if (!original || original->klass != &w.gameObject) {
        *exception = newString(L"ArgumentException: The Object you want to instantiate is null.");
        return nullptr;
    }
    const std::wstring name = std::wstring(original->name) + L"(Clone)";
    auto* go = new GameObjectObject{&w.gameObject, nullptr, w.nextId--, _wcsdup(name.c_str()), original->active, nullptr};
    go->transform = new TransformObject{&w.transform, nullptr, go, nullptr, new std::vector<TransformObject*>, {0, 0, 0}, {1, 1, 1}};
    std::memcpy(go->transform->position, params[1], 12);
    std::memcpy(go->transform->rotation, params[2], 16);
    w.sceneObjects.push_back(go);
    w.sceneRootList.push_back(go->transform);
    return go;
}

void* tSetScale(void* self, void** params, void**) {
    std::memcpy(static_cast<TransformObject*>(self)->scale, params[0], 12);
    return nullptr;
}

void* callVec2Sum(void* self, void**, void**) {
    const auto* v = static_cast<const float*>(self);
    return new BoxObject{&world().int32_box, nullptr, static_cast<std::int32_t>(v[0] + v[1])};
}
void* callThreadId(void*, void**, void**) {
    return new BoxObject{&world().int32_box, nullptr, static_cast<std::int32_t>(GetCurrentThreadId())};
}
void* callAddGold(void*, void** params, void**) {
    world().the_player->gold += *static_cast<std::int32_t*>(params[0]);
    return nullptr;
}
void* callHeal(void*, void** params, void** exception) {
    auto* player = static_cast<PlayerObject*>(params[0]);
    if (!player) {
        *exception = newString(L"System.NullReferenceException: no player");
        return nullptr;
    }
    player->health += *static_cast<float*>(params[1]);
    return nullptr;
}
void* callGreet(void*, void** params, void**) {
    auto* name = static_cast<StringObject*>(params[0]);
    return newString(std::wstring(L"Hello ") + (name ? name->chars : L"nobody"));
}
void* callPlayer(void*, void**, void**) {
    return world().the_player;
}
void* callFail(void*, void**, void** exception) {
    *exception = newString(L"System.InvalidOperationException: nope\n  at Game.GameManager.Fail ()");
    return nullptr;
}
void* callTakeDamage(void* self, void** params, void**) {
    take_damage(static_cast<PlayerObject*>(self), *static_cast<float*>(params[0]));
    return nullptr;
}
void* callToString(void* self, void**, void**) {
    void* klass = *static_cast<void**>(self);
    if (klass == &world().string) return self;
    return newString(L"Game object");
}

void* callInt32ToString(void* self, void**, void**) {
    return newString(std::to_wstring(*static_cast<std::int32_t*>(self)));
}
// As .NET writes them: "0.5", and a Vector3 as Unity does, "(0.00, -9.81, 0.00)".
void* callSingleToString(void* self, void**, void**) {
    wchar_t text[64];
    swprintf(text, 64, L"%g", *static_cast<float*>(self));
    return newString(text);
}
void* callVector3ToString(void* self, void**, void**) {
    const auto* v = static_cast<const float*>(self);
    wchar_t text[96];
    swprintf(text, 96, L"(%.2f, %.2f, %.2f)", v[0], v[1], v[2]);
    return newString(text);
}
void* cursorLock(void*, void**, void**) { return new BoxObject{&world().int32_box, nullptr, world().cursor_lock}; }
void* setCursorLock(void*, void** params, void**) {
    world().cursor_lock = *static_cast<std::int32_t*>(params[0]);
    return nullptr;
}
void* cursorVisible(void*, void**, void**) { return new BoxObject{&world().int32_box, nullptr, world().cursor_visible}; }
void* setCursorVisible(void*, void** params, void**) {
    world().cursor_visible = *static_cast<std::uint8_t*>(params[0]);
    return nullptr;
}
void* timeScale(void*, void**, void**) { return new FloatBox{&world().single_box, nullptr, world().time_scale}; }
void* setTimeScale(void*, void** params, void**) {
    world().time_scale = *static_cast<float*>(params[0]);
    return nullptr;
}
void* gravity(void*, void**, void**) { return vector(world().gravity_now); }
void* setGravity(void*, void** params, void**) {
    std::memcpy(world().gravity_now, params[0], 12);
    return nullptr;
}

int g_domain = 0;
LONG g_attached = 0;

template <class T>
T* next(std::vector<T>& list, void** iter) {
    auto index = reinterpret_cast<std::uintptr_t>(*iter);
    if (index >= list.size()) return nullptr;
    *iter = reinterpret_cast<void*>(index + 1);
    return &list[index];
}

}  // namespace

// ---- For the test target -------------------------------------------------------------------------

EXPORT void* fake_il2cpp_player() { return world().the_player; }
EXPORT void* fake_il2cpp_manager() { return world().the_manager; }
EXPORT void fake_il2cpp_frame() {
    reinterpret_cast<void (*)(ManagerObject*)>(world().manager.methods[0].code)(world().the_manager);
}
EXPORT LONG fake_il2cpp_attached_threads() { return g_attached; }

// ---- The IL2CPP API ------------------------------------------------------------------------------

EXPORT void* il2cpp_domain_get() { return &g_domain; }
EXPORT void* il2cpp_thread_attach(void*) {
    InterlockedIncrement(&g_attached);
    return new int(1);
}
EXPORT void il2cpp_thread_detach(void* thread) {
    InterlockedDecrement(&g_attached);
    delete static_cast<int*>(thread);
}
EXPORT void** il2cpp_domain_get_assemblies(void*, std::size_t* count) {
    *count = world().assemblyList.size();
    return world().assemblyList.data();
}
EXPORT void* il2cpp_assembly_get_image(void* assembly) { return static_cast<Assembly*>(assembly)->image; }
EXPORT const char* il2cpp_image_get_name(void* image) { return static_cast<Image*>(image)->name; }
EXPORT const char* il2cpp_image_get_filename(void* image) { return static_cast<Image*>(image)->file; }
EXPORT std::size_t il2cpp_image_get_class_count(void* image) { return static_cast<Image*>(image)->classes.size(); }
EXPORT void* il2cpp_image_get_class(void* image, std::size_t index) {
    auto& list = static_cast<Image*>(image)->classes;
    return index < list.size() ? list[index] : nullptr;
}
EXPORT void* il2cpp_class_from_name(void* image, const char* ns, const char* name) {
    for (Class* c : static_cast<Image*>(image)->classes) {
        if (!c->outer && std::strcmp(c->name, name) == 0 && std::strcmp(c->ns, ns) == 0) return c;
    }
    return nullptr;  // (nested classes aren't found by name, like in IL2CPP)
}
EXPORT const char* il2cpp_class_get_name(void* klass) { return static_cast<Class*>(klass)->name; }
EXPORT const char* il2cpp_class_get_namespace(void* klass) { return static_cast<Class*>(klass)->ns; }
EXPORT void* il2cpp_class_get_parent(void* klass) { return static_cast<Class*>(klass)->parent; }
EXPORT void* il2cpp_class_get_image(void* klass) { return static_cast<Class*>(klass)->image; }
EXPORT void* il2cpp_class_get_declaring_type(void* klass) { return static_cast<Class*>(klass)->outer; }
EXPORT U32 il2cpp_class_get_type_token(void* klass) { return static_cast<Class*>(klass)->token; }
EXPORT int il2cpp_class_get_flags(void* klass) { return static_cast<Class*>(klass)->flags; }
EXPORT std::int32_t il2cpp_class_instance_size(void* klass) { return static_cast<Class*>(klass)->size; }
EXPORT bool il2cpp_class_is_valuetype(void* klass) { return static_cast<Class*>(klass)->value_type; }
EXPORT bool il2cpp_class_is_enum(void* klass) { return static_cast<Class*>(klass)->enum_base != nullptr; }
EXPORT bool il2cpp_class_is_generic(void*) { return false; }
EXPORT void* il2cpp_class_enum_basetype(void* klass) { return static_cast<Class*>(klass)->enum_base; }
EXPORT void* il2cpp_class_get_fields(void* klass, void** iter) { return next(static_cast<Class*>(klass)->fields, iter); }
EXPORT void* il2cpp_class_get_methods(void* klass, void** iter) { return next(static_cast<Class*>(klass)->methods, iter); }
EXPORT void* il2cpp_class_get_static_field_data(void* klass) {
    auto* c = static_cast<Class*>(klass);
    return c->has_statics ? c->statics : nullptr;
}
EXPORT void* il2cpp_class_from_type(void* type) { return static_cast<Type*>(type)->klass; }
EXPORT const char* il2cpp_field_get_name(void* field) { return static_cast<Field*>(field)->name; }
EXPORT void* il2cpp_field_get_type(void* field) { return static_cast<Field*>(field)->type; }
EXPORT std::size_t il2cpp_field_get_offset(void* field) { return static_cast<Field*>(field)->offset; }
EXPORT int il2cpp_field_get_flags(void* field) { return static_cast<Field*>(field)->flags; }
EXPORT char* il2cpp_type_get_name(void* type) { return copy(static_cast<Type*>(type)->name); }
EXPORT int il2cpp_type_get_type(void* type) { return static_cast<Type*>(type)->code; }
EXPORT const char* il2cpp_method_get_name(void* method) { return static_cast<Method*>(method)->name; }
EXPORT U32 il2cpp_method_get_param_count(void* method) { return static_cast<U32>(static_cast<Method*>(method)->params.size()); }
EXPORT void* il2cpp_method_get_param(void* method, U32 index) {
    auto& params = static_cast<Method*>(method)->params;
    return index < params.size() ? params[index] : nullptr;
}
EXPORT void* il2cpp_method_get_return_type(void* method) { return static_cast<Method*>(method)->returns; }
EXPORT const char* il2cpp_method_get_param_name(void* method, U32 index) {
    auto& names = static_cast<Method*>(method)->names;
    return index < names.size() ? names[index] : nullptr;
}
EXPORT U32 il2cpp_method_get_flags(void* method, U32* implementation) {
    if (implementation) *implementation = 0;
    return static_cast<Method*>(method)->flags;
}
EXPORT void* il2cpp_method_get_class(void* method) { return static_cast<Method*>(method)->klass; }
EXPORT void il2cpp_free(void* p) { std::free(p); }

EXPORT void* il2cpp_runtime_invoke(void* method, void* self, void** params, void** exception) {
    auto* m = static_cast<Method*>(method);
    void* ignored = nullptr;
    void** exc = exception ? exception : &ignored;
    *exc = nullptr;
    if (!m->invoke) {
        *exc = newString(L"System.NotImplementedException: not in the fake game");
        return nullptr;
    }
    return m->invoke(self, params, exc);
}
EXPORT void* il2cpp_object_get_virtual_method(void* object, void* method) {
    auto& w = world();
    if (*static_cast<void**>(object) == &w.int32_box && method == &w.object.methods[0]) return &w.int32_box.methods[0];
    if (*static_cast<void**>(object) == &w.single_box && method == &w.object.methods[0]) return &w.single_box.methods[0];
    if (*static_cast<void**>(object) == &w.vector3 && method == &w.object.methods[0]) return &w.vector3.methods.back();
    return method;
}
EXPORT void* il2cpp_string_new(const char* text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), n);
    wide.resize(wide.size() ? wide.size() - 1 : 0);
    return newString(wide);
}
EXPORT bool il2cpp_class_is_subclass_of(void* klass, void* parent, bool) {
    for (auto* c = static_cast<Class*>(klass); c; c = c->parent) {
        if (c == parent) return true;
    }
    return false;
}
EXPORT void* il2cpp_class_get_type(void* klass) { return &static_cast<Class*>(klass)->type; }
EXPORT void* il2cpp_type_get_object(void* type) { return type; }
EXPORT std::uint32_t il2cpp_array_length(void* array) {
    return static_cast<std::uint32_t>(*reinterpret_cast<std::uintptr_t*>(static_cast<char*>(array) + 3 * sizeof(void*)));
}
EXPORT void* il2cpp_object_get_class(void* object) { return *static_cast<void**>(object); }

EXPORT void* il2cpp_object_new(void* klass) {
    auto* object = static_cast<void**>(std::calloc(1, static_cast<std::size_t>(std::max(static_cast<Class*>(klass)->size, 64))));
    object[0] = klass;
    return object;
}

// Started by the test target with --il2cpp: the fake game's drawing (see g_device).
EXPORT void fake_il2cpp_start_d3d11() {
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CreateThread(nullptr, 0, [](void* readyEvent) -> DWORD {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"MMODFakeUnityD3D";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, -32000, -32000, 16,
                                      16, nullptr, nullptr, wc.hInstance, nullptr);
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 1;
        sd.BufferDesc.Width = 16;
        sd.BufferDesc.Height = 16;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = window;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        IDXGISwapChain* chain = nullptr;
        ID3D11DeviceContext* context = nullptr;
        const HRESULT made = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                                           &sd, &chain, &g_device, nullptr, &context);
        SetEvent(static_cast<HANDLE>(readyEvent));
        if (FAILED(made)) return 1;
        std::vector<std::uint32_t> pixels;
        for (;;) {
            if (g_drawWanted.exchange(false)) {
                if (ID3D11Texture2D* target = g_drawTarget.load()) {
                    D3D11_TEXTURE2D_DESC desc{};
                    target->GetDesc(&desc);
                    // Stored upside down, as Unity's are on Direct3D: the first rows are the south.
                    pixels.assign(static_cast<std::size_t>(desc.Width) * desc.Height, 0);
                    for (UINT y = 0; y < desc.Height; ++y) {
                        const std::uint32_t colour = y < desc.Height / 2 ? 0xFF2040C0u : 0xFF60A020u;  // ABGR: south red, north green
                        std::fill_n(pixels.begin() + static_cast<std::ptrdiff_t>(y) * desc.Width, desc.Width, colour);
                    }
                    context->UpdateSubresource(target, 0, nullptr, pixels.data(), desc.Width * 4, 0);
                }
            }
            chain->Present(0, 0);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            Sleep(16);
        }
    }, ready, 0, nullptr);
    WaitForSingleObject(ready, 10000);
    CloseHandle(ready);
}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) {
    return TRUE;
}
