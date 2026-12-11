#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// Calling one of the game's C# methods, the same way for Mono and IL2CPP: the arguments (written as
// text) are turned into what the method takes, it's called, and what it returned (or the exception
// it threw) comes back as text. Each runtime supplies its own functions through Runtime. run() is
// called on the game's main thread (see main_thread.hpp).
//
// Arguments, one per parameter, by the parameter's type:
//   numbers and bool    "5", "-1.5", "0x1F", "true"
//   enums               their number
//   string              the text ("null" for none)
//   structs of numbers  their fields in order, "1,2.5,3" (e.g. a Vector3)
//   objects             "null"; "object:<hex address>" (an object of that type); or, for Unity
//                       objects (assets and things in the scene), the name of one of that type
//                       ("Rope": the first one Unity lists with exactly that name)
namespace call {

constexpr int kMaxArguments = 16;

// A parameter: its type code (an enum's underlying number type for enums), class and name.
struct Param {
    int code = 0;
    void* klass = nullptr;
    std::string type;
};

class Runtime {
public:
    virtual ~Runtime() = default;
    virtual std::vector<Param> params(void* method) = 0;
    virtual bool returnsVoid(void* method) = 0;
    // The runtime's invoke: `self` is null for static methods; *exception is set if it threw.
    virtual void* invoke(void* method, void* self, void** params, void** exception) = 0;
    virtual void* newString(const std::string& text) = 0;
    // object.ToString(); *threw if it threw.
    virtual std::string toText(void* object, bool* threw) = 0;
    // A System.String's text.
    virtual std::string stringText(void* string) = 0;
    virtual void* classOf(void* object) = 0;
    virtual bool isSubclass(void* klass, void* parent) = 0;
    virtual std::string className(void* klass) = 0;
    virtual bool isValueType(void* klass) = 0;
    // A struct's instance fields, in order: type code and offset in the struct's value (without
    // an object header). False if it has none MMOD can fill.
    virtual bool structFields(void* klass, std::vector<std::pair<int, std::size_t>>* fields) = 0;
    // Unity objects by name: System.Type for a class, and the result of FindObjectsOfTypeAll.
    virtual void* typeObject(void* klass) = 0;
    virtual std::size_t arrayLength(void* array) = 0;
    virtual void* arrayItem(void* array, std::size_t index) = 0;
    // The method `object` actually runs for `method` (its override, for virtual methods).
    virtual void* virtualMethod(void* object, void* method) = 0;
    // A boxed struct's (or number's) data.
    virtual void* unbox(void* boxed) = 0;
    // A new object of a class (its constructor not run yet).
    virtual void* newObject(void* klass) = 0;
    // A class by namespace and name (nested classes as "Outer/Inner"), or null.
    virtual void* classByName(const std::string& ns, const std::string& name) = 0;
    // System.Type: a parameter of this type takes a class name ("UnityEngine.Light").
    void* systemType = nullptr;

    // Found beforehand (under the runtime's lock), for Unity objects by name; null outside Unity.
    void* unityObject = nullptr;  // the class UnityEngine.Object
    void* findAll = nullptr;      // UnityEngine.Resources:FindObjectsOfTypeAll(System.Type)
    void* getName = nullptr;      // UnityEngine.Object:get_name
    // When several objects have the name: the one active in the scene is picked (may be null).
    void* gameObjectClass = nullptr;   // the class UnityEngine.GameObject
    void* componentClass = nullptr;    // the class UnityEngine.Component
    void* activeInHierarchy = nullptr; // GameObject:get_activeInHierarchy()
    void* gameObjectOf = nullptr;      // Component:get_gameObject()
};

// Converts the arguments, calls `method` and returns the reply: "ok" (void), "ok <what it
// returned>", or "error <why>". `self` is "" for a static method; for others, the object of class
// `klass` to call it on: "object:<hex address>", or a Unity object's name. For a struct's method
// (`klass` a struct): "struct:<hex address>", the struct where it is in memory (a field: the
// method changes it there), or its fields as numbers ("3,4": a copy).
std::string run(Runtime& runtime, void* method, void* klass, const std::string& self,
                const std::vector<std::string>& arguments);

// An object written as "object:<hex address>" that really is an object of `klass` (or a subclass),
// or null with *error.
void* objectAt(Runtime& runtime, const std::string& text, void* klass, std::string* error);

// The class and method parts of "Namespace.Class:Method(parameters)": {"Namespace", "Class"} with
// nested classes as "Outer/Inner", the method's name, and its "(parameters)" ("" if not given).
struct MethodText {
    std::string ns;
    std::string klass;  // Mono's and IL2CPP's form for nested classes: "Outer/Inner"
    std::string method;
    std::string parameters;
};
bool parse_method(const std::string& text, MethodText* out, std::string* error);

// ---- The Unity scene view ----------------------------------------------------------------------
//
// Unity's own methods for walking the loaded scenes, found beforehand by each runtime (under its
// lock). Objects are named by their instance ID (GameObject.GetInstanceID), found again with
// Object.FindObjectFromInstanceID on every request, so nothing is held between requests.
struct SceneMethods {
    void* gameObject = nullptr;   // the class UnityEngine.GameObject
    void* sceneCount = nullptr;   // SceneManager:get_sceneCount()
    void* sceneAt = nullptr;      // SceneManager:GetSceneAt(int)
    void* sceneName = nullptr;    // Scene:get_name()
    void* sceneRoots = nullptr;   // Scene:GetRootGameObjects()
    void* fromId = nullptr;       // Object:FindObjectFromInstanceID(int)
    void* instanceId = nullptr;   // Object:GetInstanceID()
    void* transform = nullptr;    // GameObject:get_transform()
    void* childCount = nullptr;   // Transform:get_childCount()
    void* child = nullptr;        // Transform:GetChild(int)
    void* ownerObject = nullptr;  // Component:get_gameObject()
    void* activeSelf = nullptr;   // GameObject:get_activeSelf()
    void* setActive = nullptr;    // GameObject:SetActive(bool)
    void* position = nullptr;     // Transform:get_position()
    void* setPosition = nullptr;  // Transform:set_position(Vector3)
    void* scale = nullptr;        // Transform:get_localScale()     (optional)
    void* setScale = nullptr;     // Transform:set_localScale(Vector3) (optional)
    void* component = nullptr;    // the class UnityEngine.Component
    void* components = nullptr;   // GameObject:GetComponentsInternal(Type, bool, bool, bool, bool, object) (optional)
    // The map's camera and finding the player (all optional: a game may have left any out).
    void* newGameObject = nullptr;     // GameObject:.ctor(string)
    void* addComponent = nullptr;      // GameObject:AddComponent(Type)
    void* camera = nullptr;            // the class UnityEngine.Camera
    void* renderTexture = nullptr;     // the class UnityEngine.RenderTexture
    void* newRenderTexture = nullptr;  // RenderTexture:.ctor(int, int, int)
    void* setTargetTexture = nullptr;  // Camera:set_targetTexture
    void* setFieldOfView = nullptr;    // Camera:set_fieldOfView
    void* setNearClip = nullptr;       // Camera:set_nearClipPlane
    void* setFarClip = nullptr;        // Camera:set_farClipPlane
    void* setRotation = nullptr;       // Transform:set_rotation(Quaternion)
    void* destroy = nullptr;           // Object:Destroy(Object)
    void* withTag = nullptr;           // GameObject:FindGameObjectsWithTag(string)
    void* mainCamera = nullptr;        // Camera:get_main
    void* render = nullptr;            // Camera:Render()
    void* copyFrom = nullptr;          // Camera:CopyFrom(Camera)
    void* root = nullptr;              // Transform:get_root
    // The plain map (camdraw ... raw): fog, the sun and the ambient light, changed for one drawing.
    void* getFog = nullptr;            // RenderSettings:get_fog
    void* setFog = nullptr;            // RenderSettings:set_fog
    void* getSun = nullptr;            // RenderSettings:get_sun
    void* lightIntensity = nullptr;    // Light:get_intensity
    void* setLightIntensity = nullptr; // Light:set_intensity
    void* lightShadows = nullptr;      // Light:get_shadows
    void* setLightShadows = nullptr;   // Light:set_shadows
    void* lightColour = nullptr;       // Light:get_color
    void* setLightColour = nullptr;    // Light:set_color
    void* ambientLight = nullptr;      // RenderSettings:get_ambientLight
    void* setAmbientLight = nullptr;   // RenderSettings:set_ambientLight
    void* raycast = nullptr;           // Physics:Raycast(Vector3, Vector3, out RaycastHit, float, int, QueryTriggerInteraction)
    void* setEnabled = nullptr;        // Behaviour:set_enabled(bool)
    // The free camera (all optional).
    void* rotation = nullptr;          // Transform:get_rotation
    void* depth = nullptr;             // Camera:get_depth
    void* setDepth = nullptr;          // Camera:set_depth
    void* timeScale = nullptr;         // Time:get_timeScale
    void* setTimeScale = nullptr;      // Time:set_timeScale
    void* allCameras = nullptr;        // Camera:get_allCameras (the ones switched on)
    void* targetTexture = nullptr;     // Camera:get_targetTexture
    void* cullingMask = nullptr;       // Camera:get_cullingMask
    void* fieldOfView = nullptr;       // Camera:get_fieldOfView
    // Spawning copies (all optional).
    void* instantiate = nullptr;       // Object:Instantiate(Object, Vector3, Quaternion)
    void* findAllObjects = nullptr;    // Resources:FindObjectsOfTypeAll(Type)
    void* objectScene = nullptr;       // GameObject:get_scene (a Scene: its handle, 0 for none)
    void* hideFlags = nullptr;         // Object:get_hideFlags
    void* resourcesLoad = nullptr;     // Resources:Load(string, Type)
    std::string missing;          // a needed one the game doesn't have ("" if all are there)
};

// Runs a scene request on the game's main thread. Requests (tab-separated) and replies:
//   roots                  -> "ok\n" + per scene "S\t<scene name>\n", then its top-level objects
//   children <id>          -> "ok\n" + the object's children
//   get <id>               -> "ok\n" + the object
//   set <id> active <0|1>  -> "ok <old value>"
//   set <id> position|scale <x,y,z> -> "ok <old x,y,z>"
//   components <id>        -> "ok\n" + "C\t<address hex>\t<Namespace.Class>" per component
//   prefabs <text> <most>  -> "ok\n" + the loaded objects in no scene (prefabs) whose name has <text>
//   spawn <id> <metres>    -> "ok\n" + a copy of the object, put where the camera looks (on the floor)
//   destroy <id>           -> "ok" (the object taken out)
//   load <path>            -> "ok\n" + the prefab at that Resources path, loaded (Resources.Load)
//   walk <levels> <most> <ms> -> "ok\n" + the shown objects, the top first ("+\t1" if cut short)
//   camera <w> <h> <x,y,z> <vertical fov> <far> -> "ok <object id> <picture id> <camera id>": the map's camera,
//                             looking straight down (north up), drawing into a w x h picture
//   uncamera <object id> <picture id> -> "ok": both taken out again
//   tagged <tag>           -> "ok\n" + the objects with that tag;  maincamera -> "ok\n" + its object
//   camdraw <camera id> [raw] -> "ok": one picture now (raw: the plain map, no fog or shadows, lit evenly);  camenable <camera id> <0|1> -> "ok"
//   root <id>              -> "ok\n" + the object at the top of the one asked about
//   ray <x,y,z> <dx,dy,dz> <max> -> "ok <x,y,z>" where it first meets something solid, or "ok none"
//   cameras                -> "ok\n" + per camera switched on "K\t<object id>\t<name>\t<depth>\t<on screen 0/1>\t<main 0/1>\t<culling mask>\t<picked 0/1>"
//   freecam on [pause]     -> "ok <object id> <x,y,z> <x,y,z,w rotation> <time scale before, or ->": a camera of
//                             MMOD's where the screen's camera is (the one `cameras` picks), set up as it and
//                             drawn over it (pause: time stopped)
//   freecam move <object id> <x,y,z> <x,y,z,w> -> "ok";  freecam off <object id> <time scale or -> -> "ok"
// An object is "N\t<id>\t<name>\t<active 0/1>\t<children>\t<x,y,z position>\t<x,y,z scale or ->".
// Long lists stop at kMaxSceneNodes ("+\t<how many more>" says so).
constexpr int kMaxSceneNodes = 3000;
std::string scene(Runtime& runtime, const SceneMethods& methods, const std::vector<std::string>& request);

}  // namespace call
