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

    // Found beforehand (under the runtime's lock), for Unity objects by name; null outside Unity.
    void* unityObject = nullptr;  // the class UnityEngine.Object
    void* findAll = nullptr;      // UnityEngine.Resources:FindObjectsOfTypeAll(System.Type)
    void* getName = nullptr;      // UnityEngine.Object:get_name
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

}  // namespace call
