// Unity (Mono) inside the game. The helper calls the game's own Mono runtime (its exported
// embedding API, the same functions Unity itself uses), so nothing depends on Mono's private
// memory layout. Requests (the text after "mono "), replies "ok ..." or "error ...":
//
//   info                 -> "ok <runtime DLL> <root domain>"
//   assemblies           -> "ok" + lines "<image>\t<name>\t<file>"
//   types <image>        -> "ok" + lines "<token>\t<namespace>\t<name>\t<enclosing token or 0>\t<flags>"
//                           (read from the metadata tables: no class is loaded)
//   class <image> <token> | find <namespace> <name> [<image>] | describe <class>
//                        -> "ok" + a class (see describe() below)
//   jit <method>         -> "ok <native code address>" (compiles the method if it hasn't run yet)
//   method-at <address>  -> "ok <method>\t<class>\t<namespace>\t<method name>\t<code start>\t<code size>"
//   object-class <object>-> "ok" + the class of the object at that address
//   call <method>\t<argument>...
//                        -> "ok <what it returned>" ("ok" for void): runs a static C# method on the
//                           game's main thread (see call() below for the method and argument text)
//
// Numbers are hex. Classes, images and methods are only accepted if the helper handed them out
// (or, for object-class, if Mono confirms the object's class), so a wrong number from MMOD can't
// crash the game. This file is compiled with /EHa, so a crash inside a Mono call is caught too.

#include "mono.hpp"

#include <windows.h>

#include "main_thread.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace mono {
namespace {

using U32 = std::uint32_t;

// The Mono embedding API, looked up in the game's Mono DLL.
struct Api {
    HMODULE module = nullptr;
    std::string module_name;
    void* (*get_root_domain)() = nullptr;
    void* (*thread_attach)(void*) = nullptr;
    void (*thread_detach)(void*) = nullptr;
    void (*assembly_foreach)(void (*)(void*, void*), void*) = nullptr;
    void* (*assembly_get_image)(void*) = nullptr;
    const char* (*image_get_name)(void*) = nullptr;
    const char* (*image_get_filename)(void*) = nullptr;
    const void* (*image_get_table_info)(void*, int) = nullptr;
    int (*table_info_get_rows)(const void*) = nullptr;
    void (*metadata_decode_row)(const void*, int, U32*, int) = nullptr;
    const char* (*metadata_string_heap)(void*, U32) = nullptr;
    void* (*class_get)(void*, U32) = nullptr;
    void* (*class_from_name)(void*, const char*, const char*) = nullptr;
    const char* (*class_get_name)(void*) = nullptr;
    const char* (*class_get_namespace)(void*) = nullptr;
    void* (*class_get_parent)(void*) = nullptr;
    void* (*class_get_image)(void*) = nullptr;
    void* (*class_get_nesting_type)(void*) = nullptr;
    U32 (*class_get_type_token)(void*) = nullptr;
    std::int32_t (*class_instance_size)(void*) = nullptr;
    int (*class_is_valuetype)(void*) = nullptr;
    int (*class_is_enum)(void*) = nullptr;
    void* (*class_enum_basetype)(void*) = nullptr;
    void* (*class_get_fields)(void*, void**) = nullptr;
    void* (*class_get_methods)(void*, void**) = nullptr;
    void* (*class_vtable)(void*, void*) = nullptr;
    void* (*vtable_get_static_field_data)(void*) = nullptr;
    const char* (*field_get_name)(void*) = nullptr;
    void* (*field_get_type)(void*) = nullptr;
    U32 (*field_get_offset)(void*) = nullptr;
    U32 (*field_get_flags)(void*) = nullptr;
    char* (*type_get_name)(void*) = nullptr;
    int (*type_get_type)(void*) = nullptr;
    void* (*class_from_mono_type)(void*) = nullptr;
    const char* (*method_get_name)(void*) = nullptr;
    void* (*method_signature)(void*) = nullptr;
    char* (*signature_get_desc)(void*, int) = nullptr;
    U32 (*signature_get_param_count)(void*) = nullptr;
    void* (*signature_get_return_type)(void*) = nullptr;
    U32 (*method_get_flags)(void*, U32*) = nullptr;
    void (*method_get_param_names)(void*, const char**) = nullptr;
    void* (*method_get_class)(void*) = nullptr;
    void* (*compile_method)(void*) = nullptr;
    void* (*jit_info_table_find)(void*, void*) = nullptr;
    void* (*jit_info_get_method)(void*) = nullptr;
    void* (*jit_info_get_code_start)(void*) = nullptr;
    int (*jit_info_get_code_size)(void*) = nullptr;
    void* (*object_get_class)(void*) = nullptr;
    void (*free)(void*) = nullptr;
    // Calling C# methods (call).
    void* (*runtime_invoke)(void*, void*, void**, void**) = nullptr;
    void* (*signature_get_params)(void*, void**) = nullptr;
    void* (*string_new)(void*, const char*) = nullptr;
    void* (*object_to_string)(void*, void**) = nullptr;
    char* (*string_to_utf8)(void*) = nullptr;
    void* (*type_get_object)(void*, void*) = nullptr;
    std::uintptr_t (*array_length)(void*) = nullptr;
    char* (*array_addr_with_size)(void*, int, std::uintptr_t) = nullptr;
    void* (*object_unbox)(void*) = nullptr;
    int (*class_is_subclass_of)(void*, void*, int) = nullptr;
    void* (*class_get_type)(void*) = nullptr;
};

constexpr int kTableTypeDef = 0x02;
constexpr int kTableNestedClass = 0x29;
constexpr int kTypeDefColumns = 6;  // flags, name, namespace, extends, field list, method list
constexpr U32 kTokenTypeDef = 0x02000000;
constexpr U32 kFieldStatic = 0x10;
constexpr U32 kFieldLiteral = 0x40;
constexpr U32 kMethodStatic = 0x10;
constexpr U32 kMethodAbstract = 0x400;
constexpr int kTypeValueType = 0x11;
constexpr int kTypeGenericInstance = 0x15;

std::mutex g_lock;
Api g_api;
bool g_looked = false;
std::unordered_set<std::uintptr_t> g_images;
std::unordered_set<std::uintptr_t> g_classes;
std::unordered_set<std::uintptr_t> g_methods;
std::unordered_set<std::uintptr_t> g_inflated;  // generic classes with their types filled in (List<int>)
thread_local void* t_thread = nullptr;  // this pipe thread's MonoThread, once attached

template <class F>
void look(HMODULE m, F& fn, const char* name) {
    fn = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

// Finds the game's Mono runtime (Unity ships it as mono-2.0-bdwgc.dll; older games as mono.dll).
const char* load(std::string* error) {
    if (!g_looked) {
        g_looked = true;
        for (const char* name : {"mono-2.0-bdwgc.dll", "mono-2.0-sgen.dll", "mono-2.0.dll", "mono.dll"}) {
            if (HMODULE m = GetModuleHandleA(name)) {
                g_api.module = m;
                g_api.module_name = name;
                break;
            }
        }
        if (HMODULE m = g_api.module) {
            look(m, g_api.get_root_domain, "mono_get_root_domain");
            look(m, g_api.thread_attach, "mono_thread_attach");
            look(m, g_api.thread_detach, "mono_thread_detach");
            look(m, g_api.assembly_foreach, "mono_assembly_foreach");
            look(m, g_api.assembly_get_image, "mono_assembly_get_image");
            look(m, g_api.image_get_name, "mono_image_get_name");
            look(m, g_api.image_get_filename, "mono_image_get_filename");
            look(m, g_api.image_get_table_info, "mono_image_get_table_info");
            look(m, g_api.table_info_get_rows, "mono_table_info_get_rows");
            look(m, g_api.metadata_decode_row, "mono_metadata_decode_row");
            look(m, g_api.metadata_string_heap, "mono_metadata_string_heap");
            look(m, g_api.class_get, "mono_class_get");
            look(m, g_api.class_from_name, "mono_class_from_name");
            look(m, g_api.class_get_name, "mono_class_get_name");
            look(m, g_api.class_get_namespace, "mono_class_get_namespace");
            look(m, g_api.class_get_parent, "mono_class_get_parent");
            look(m, g_api.class_get_image, "mono_class_get_image");
            look(m, g_api.class_get_nesting_type, "mono_class_get_nesting_type");
            look(m, g_api.class_get_type_token, "mono_class_get_type_token");
            look(m, g_api.class_instance_size, "mono_class_instance_size");
            look(m, g_api.class_is_valuetype, "mono_class_is_valuetype");
            look(m, g_api.class_is_enum, "mono_class_is_enum");
            look(m, g_api.class_enum_basetype, "mono_class_enum_basetype");
            look(m, g_api.class_get_fields, "mono_class_get_fields");
            look(m, g_api.class_get_methods, "mono_class_get_methods");
            look(m, g_api.class_vtable, "mono_class_vtable");
            look(m, g_api.vtable_get_static_field_data, "mono_vtable_get_static_field_data");
            look(m, g_api.field_get_name, "mono_field_get_name");
            look(m, g_api.field_get_type, "mono_field_get_type");
            look(m, g_api.field_get_offset, "mono_field_get_offset");
            look(m, g_api.field_get_flags, "mono_field_get_flags");
            look(m, g_api.type_get_name, "mono_type_get_name");
            look(m, g_api.type_get_type, "mono_type_get_type");
            look(m, g_api.class_from_mono_type, "mono_class_from_mono_type");
            look(m, g_api.method_get_name, "mono_method_get_name");
            look(m, g_api.method_signature, "mono_method_signature");
            look(m, g_api.signature_get_desc, "mono_signature_get_desc");
            look(m, g_api.signature_get_param_count, "mono_signature_get_param_count");
            look(m, g_api.signature_get_return_type, "mono_signature_get_return_type");
            look(m, g_api.method_get_flags, "mono_method_get_flags");
            look(m, g_api.method_get_param_names, "mono_method_get_param_names");
            look(m, g_api.method_get_class, "mono_method_get_class");
            look(m, g_api.compile_method, "mono_compile_method");
            look(m, g_api.jit_info_table_find, "mono_jit_info_table_find");
            look(m, g_api.jit_info_get_method, "mono_jit_info_get_method");
            look(m, g_api.jit_info_get_code_start, "mono_jit_info_get_code_start");
            look(m, g_api.jit_info_get_code_size, "mono_jit_info_get_code_size");
            look(m, g_api.object_get_class, "mono_object_get_class");
            look(m, g_api.free, "mono_free");
            look(m, g_api.runtime_invoke, "mono_runtime_invoke");
            look(m, g_api.signature_get_params, "mono_signature_get_params");
            look(m, g_api.string_new, "mono_string_new");
            look(m, g_api.object_to_string, "mono_object_to_string");
            look(m, g_api.string_to_utf8, "mono_string_to_utf8");
            look(m, g_api.type_get_object, "mono_type_get_object");
            look(m, g_api.array_length, "mono_array_length");
            look(m, g_api.array_addr_with_size, "mono_array_addr_with_size");
            look(m, g_api.object_unbox, "mono_object_unbox");
            look(m, g_api.class_is_subclass_of, "mono_class_is_subclass_of");
            look(m, g_api.class_get_type, "mono_class_get_type");
        }
    }
    if (!g_api.module) {
        *error = GetModuleHandleA("GameAssembly.dll") ? "this is an IL2CPP Unity game; MMOD doesn't read those yet"
                                                       : "there's no Mono runtime in this game";
        return nullptr;
    }
    const void* required[] = {g_api.get_root_domain, g_api.thread_attach, g_api.thread_detach, g_api.assembly_foreach,
                              g_api.assembly_get_image, g_api.image_get_name, g_api.image_get_table_info,
                              g_api.table_info_get_rows, g_api.metadata_decode_row, g_api.metadata_string_heap,
                              g_api.class_get, g_api.class_get_name, g_api.class_get_namespace, g_api.class_get_parent,
                              g_api.class_get_fields, g_api.class_get_methods, g_api.field_get_name, g_api.field_get_type,
                              g_api.field_get_offset, g_api.field_get_flags, g_api.type_get_name, g_api.type_get_type,
                              g_api.method_get_name, g_api.free};
    for (const void* f : required) {
        if (!f) {
            *error = g_api.module_name + " is missing functions MMOD needs";
            return nullptr;
        }
    }
    if (!g_api.get_root_domain()) {
        *error = "Mono hasn't started in this game yet";
        return nullptr;
    }
    if (!t_thread) t_thread = g_api.thread_attach(g_api.get_root_domain());
    return g_api.module_name.c_str();
}

std::string hex(std::uint64_t v) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(v));
    return text;
}
std::string hex(const void* p) {
    return hex(reinterpret_cast<std::uintptr_t>(p));
}
// Names never contain tabs or line breaks in practice; make sure.
std::string clean(const char* text) {
    std::string s = text ? text : "";
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}
std::string owned(char* text) {
    std::string s = clean(text);
    if (text) g_api.free(text);
    return s;
}
bool parse(const std::string& text, std::uintptr_t* value) {
    if (text.empty()) return false;
    char* end = nullptr;
    *value = static_cast<std::uintptr_t>(std::strtoull(text.c_str(), &end, 16));
    return end && *end == '\0';
}
std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto tab = text.find('\t', at);
        parts.push_back(text.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos) break;
        at = tab + 1;
    }
    return parts;
}

struct Images {
    std::vector<void*> list;
};
void collectImage(void* assembly, void* user) {
    if (void* image = g_api.assembly_get_image(assembly)) static_cast<Images*>(user)->list.push_back(image);
}
std::vector<void*> images() {
    Images all;
    g_api.assembly_foreach(&collectImage, &all);
    for (void* i : all.list) g_images.insert(reinterpret_cast<std::uintptr_t>(i));
    return all.list;
}

std::string typeName(void* type) {
    return type ? owned(g_api.type_get_name(type)) : "?";
}

// The type code to read a field by: an enum's underlying number type for enums.
int typeCode(void* type, void** klassOut) {
    int code = g_api.type_get_type(type);
    void* klass = g_api.class_from_mono_type ? g_api.class_from_mono_type(type) : nullptr;
    if (code == kTypeGenericInstance && klass) g_inflated.insert(reinterpret_cast<std::uintptr_t>(klass));
    if (code == kTypeValueType && klass && g_api.class_is_enum && g_api.class_is_enum(klass) && g_api.class_enum_basetype) {
        if (void* base = g_api.class_enum_basetype(klass)) code = g_api.type_get_type(base);
    }
    *klassOut = klass;
    return code;
}

// A class, as lines:
//   C\t<class>\t<image>\t<token>\t<namespace>\t<name>\t<enclosing class>\t<parent>\t<instance size>\t<value type>\t<vtable>\t<static data>\t<assembly>
//   F\t<name>\t<type name>\t<type code>\t<offset, FFFFFFFF if thread-static>\t<flags>\t<field's class>
//   M\t<method>\t<name>\t<signature>\t<flags>\t<parameters>\t<return type>\t<parameter names>
// Fields and methods are the class's own (MMOD asks for the parent separately).
std::string describe(void* klass) {
    g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
    void* image = g_api.class_get_image ? g_api.class_get_image(klass) : nullptr;
    if (image) g_images.insert(reinterpret_cast<std::uintptr_t>(image));
    void* parent = g_api.class_get_parent(klass);
    if (parent) g_classes.insert(reinterpret_cast<std::uintptr_t>(parent));
    void* outer = g_api.class_get_nesting_type ? g_api.class_get_nesting_type(klass) : nullptr;
    if (outer) g_classes.insert(reinterpret_cast<std::uintptr_t>(outer));
    const std::string name = clean(g_api.class_get_name(klass));
    // No vtable (and so no static data) for an open generic class (List`1 itself): it can't exist
    // as such. Filled-in ones (List<int>, met as a field's type) are real classes.
    void* vtable = nullptr;
    void* statics = nullptr;
    const bool open = name.find('`') != std::string::npos && !g_inflated.count(reinterpret_cast<std::uintptr_t>(klass));
    if (g_api.class_vtable && !open) {
        vtable = g_api.class_vtable(g_api.get_root_domain(), klass);
        if (vtable && g_api.vtable_get_static_field_data) statics = g_api.vtable_get_static_field_data(vtable);
    }
    std::string out = "ok\nC\t" + hex(klass) + "\t" + hex(image) + "\t" +
                      hex(g_api.class_get_type_token ? g_api.class_get_type_token(klass) : 0) + "\t" +
                      clean(g_api.class_get_namespace(klass)) + "\t" + name + "\t" + hex(outer) + "\t" + hex(parent) +
                      "\t" + hex(static_cast<U32>(g_api.class_instance_size ? g_api.class_instance_size(klass) : 0)) +
                      "\t" + (g_api.class_is_valuetype && g_api.class_is_valuetype(klass) ? "1" : "0") + "\t" +
                      hex(vtable) + "\t" + hex(statics) + "\t" + clean(image ? g_api.image_get_name(image) : "") + "\n";
    void* iter = nullptr;
    while (void* field = g_api.class_get_fields(klass, &iter)) {
        void* type = g_api.field_get_type(field);
        void* fieldClass = nullptr;
        const int code = type ? typeCode(type, &fieldClass) : 0;
        if (fieldClass) g_classes.insert(reinterpret_cast<std::uintptr_t>(fieldClass));
        out += "F\t" + clean(g_api.field_get_name(field)) + "\t" + typeName(type) + "\t" + hex(static_cast<U32>(code)) +
               "\t" + hex(g_api.field_get_offset(field)) + "\t" + hex(g_api.field_get_flags(field)) + "\t" +
               hex(fieldClass) + "\n";
    }
    iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        void* signature = g_api.method_signature ? g_api.method_signature(method) : nullptr;
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        const U32 count = signature && g_api.signature_get_param_count ? g_api.signature_get_param_count(signature) : 0;
        std::string names;
        if (g_api.method_get_param_names && count > 0 && count < 256) {
            std::vector<const char*> list(count, nullptr);
            g_api.method_get_param_names(method, list.data());
            for (U32 i = 0; i < count; ++i) names += (i ? "," : "") + clean(list[i]);
        }
        out += "M\t" + hex(method) + "\t" + clean(g_api.method_get_name(method)) + "\t" +
               (signature && g_api.signature_get_desc ? owned(g_api.signature_get_desc(signature, 0)) : "") + "\t" +
               hex(flags) + "\t" + hex(count) + "\t" +
               (signature && g_api.signature_get_return_type ? typeName(g_api.signature_get_return_type(signature)) : "") +
               "\t" + names + "\n";
    }
    return out;
}

std::string assemblies() {
    std::string out = "ok\n";
    for (void* image : images()) {
        out += hex(image) + "\t" + clean(g_api.image_get_name(image)) + "\t" +
               clean(g_api.image_get_filename ? g_api.image_get_filename(image) : "") + "\n";
    }
    return out;
}

std::string types(void* image) {
    const void* table = g_api.image_get_table_info(image, kTableTypeDef);
    if (!table) return "error that assembly has no type table";
    const int rows = g_api.table_info_get_rows(table);
    std::vector<U32> enclosing(static_cast<std::size_t>(rows) + 1, 0);
    if (const void* nested = g_api.image_get_table_info(image, kTableNestedClass)) {
        const int n = g_api.table_info_get_rows(nested);
        for (int i = 0; i < n; ++i) {
            U32 cols[2] = {};
            g_api.metadata_decode_row(nested, i, cols, 2);
            if (cols[0] >= 1 && cols[0] <= static_cast<U32>(rows)) enclosing[cols[0]] = cols[1];
        }
    }
    std::string out = "ok\n";
    for (int i = 1; i < rows; ++i) {  // row 0 is <Module>
        U32 cols[kTypeDefColumns] = {};
        g_api.metadata_decode_row(table, i, cols, kTypeDefColumns);
        const U32 row = static_cast<U32>(i) + 1;
        out += hex(kTokenTypeDef | row) + "\t" + clean(g_api.metadata_string_heap(image, cols[2])) + "\t" +
               clean(g_api.metadata_string_heap(image, cols[1])) + "\t" +
               hex(enclosing[row] ? (kTokenTypeDef | enclosing[row]) : 0) + "\t" + hex(cols[0]) + "\n";
    }
    return out;
}

bool knownImage(std::uintptr_t image) {
    if (g_images.count(image)) return true;
    images();
    return g_images.count(image) != 0;
}


// ---- call: running a static C# method on the game's main thread ------------------------------
//
// The method: "Namespace.Class:Method" or, to pick one of several with that name, with the
// parameter list MMOD shows ("Namespace.Class:Method(Item,single)"); nested classes as
// "Outer+Inner". Arguments, one per parameter, by the parameter's type:
//   numbers and bool    "5", "-1.5", "0x1F", "true"
//   enums               their number
//   string              the text ("null" for none)
//   structs of numbers  their fields in order, "1,2.5,3" (e.g. a Vector3)
//   objects             "null"; "object:<hex address>" (an object of that type); or, for Unity
//                       objects (assets and things in the scene), the name of one of that type
//                       ("Rope": the first one Unity lists with exactly that name)

constexpr int kTypeVoid = 0x01, kTypeBool = 0x02, kTypeChar = 0x03, kTypeI1 = 0x04, kTypeU1 = 0x05, kTypeI2 = 0x06,
              kTypeU2 = 0x07, kTypeI4 = 0x08, kTypeU4 = 0x09, kTypeI8 = 0x0A, kTypeU8 = 0x0B, kTypeR4 = 0x0C,
              kTypeR8 = 0x0D, kTypeString = 0x0E, kTypeClass = 0x12, kTypeObject = 0x1C;
constexpr int kMaxArguments = 16;

struct Call {
    void* method = nullptr;
    std::vector<std::string> arguments;
    // Found beforehand (under the lock), for finding Unity objects by name; null outside Unity.
    void* unityObject = nullptr;  // the class UnityEngine.Object
    void* findAll = nullptr;      // UnityEngine.Resources:FindObjectsOfTypeAll(System.Type)
    void* getName = nullptr;      // UnityEngine.Object:get_name
    std::string reply;            // what the main thread found
};

// typeCode() without remembering anything (the main thread can't touch the shared sets).
int plainTypeCode(void* type, void** klassOut) {
    int code = g_api.type_get_type(type);
    void* klass = g_api.class_from_mono_type(type);
    if (code == kTypeValueType && klass && g_api.class_is_enum && g_api.class_is_enum(klass) && g_api.class_enum_basetype) {
        if (void* base = g_api.class_enum_basetype(klass)) code = g_api.type_get_type(base);
    }
    *klassOut = klass;
    return code;
}

// Mono's text for an object (ToString()), or "" if it threw.
std::string text(void* object) {
    if (!object) return "null";
    void* exception = nullptr;
    void* string = g_api.object_to_string(object, &exception);
    if (exception || !string) return "";
    return owned(g_api.string_to_utf8(string));
}

// The first line of an exception's text: "System.NullReferenceException: Object reference ...".
std::string exceptionText(void* exception) {
    void* inner = nullptr;
    void* string = exception ? g_api.object_to_string(exception, &inner) : nullptr;
    if (inner || !string) return "an exception";
    char* raw = g_api.string_to_utf8(string);
    std::string t = raw ? raw : "";
    if (raw) g_api.free(raw);
    if (const auto end = t.find_first_of("\r\n"); end != std::string::npos) t.resize(end);  // before the stack trace
    t = clean(t.c_str());
    return t.empty() ? "an exception" : t;
}

void* findClass(const std::string& full) {
    std::string ns;
    std::string name = full;
    const auto plus = full.find('+');
    const std::string outer = full.substr(0, plus);
    if (const auto dot = outer.rfind('.'); dot != std::string::npos) {
        ns = full.substr(0, dot);
        name = full.substr(dot + 1);
    }
    for (char& c : name) {
        if (c == '+') c = '/';  // Mono's name for nested classes
    }
    for (void* image : images()) {
        if (void* klass = g_api.class_from_name(image, ns.c_str(), name.c_str())) return klass;
    }
    return nullptr;
}

// A method by "Namespace.Class:Method[(parameters)]".
void* findMethod(const std::string& text, std::size_t arguments, std::string* error) {
    const auto colon = text.find(':');
    if (colon == std::string::npos) {
        *error = "write the method as Class:Method (with its namespace, e.g. Game.Shop:Buy)";
        return nullptr;
    }
    void* klass = findClass(text.substr(0, colon));
    if (!klass) {
        *error = "no class " + text.substr(0, colon);
        return nullptr;
    }
    std::string name = text.substr(colon + 1);
    std::string parameters;
    if (const auto open = name.find('('); open != std::string::npos) {
        parameters = name.substr(open);
        name.resize(open);
    }
    std::vector<void*> found;
    std::string seen;
    void* iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        if (clean(g_api.method_get_name(method)) != name) continue;
        void* signature = g_api.method_signature(method);
        const std::string desc = "(" + (signature ? owned(g_api.signature_get_desc(signature, 0)) : std::string()) + ")";
        seen += (seen.empty() ? "" : ", ") + name + desc;
        if (!parameters.empty() ? desc == parameters
                                : signature && g_api.signature_get_param_count(signature) == arguments) {
            found.push_back(method);
        }
    }
    if (found.size() == 1) return found.front();
    if (seen.empty()) {
        *error = "no method " + name + " in " + text.substr(0, colon);
    } else if (found.empty()) {
        *error = "no " + name + " takes " + (parameters.empty() ? std::to_string(arguments) + " argument(s)" : parameters) +
                 " (there's " + seen + ")";
    } else {
        *error = "there are several: " + seen + "; add the parameters, e.g. " + name + "(" + "...)";
    }
    return nullptr;
}

bool readNumber(const std::string& t, int code, void* out) {
    if (t.empty()) return false;
    char* end = nullptr;
    if (code == kTypeR4 || code == kTypeR8) {
        const double v = std::strtod(t.c_str(), &end);
        if (*end) return false;
        if (code == kTypeR4) *static_cast<float*>(out) = static_cast<float>(v);
        else *static_cast<double*>(out) = v;
        return true;
    }
    if (code == kTypeBool) {
        if (t == "true" || t == "1") *static_cast<std::uint8_t*>(out) = 1;
        else if (t == "false" || t == "0") *static_cast<std::uint8_t*>(out) = 0;
        else return false;
        return true;
    }
    const bool negative = t[0] == '-';
    const std::uint64_t v = negative ? static_cast<std::uint64_t>(std::strtoll(t.c_str(), &end, 0))
                                     : std::strtoull(t.c_str(), &end, 0);
    if (*end) return false;
    switch (code) {
    case kTypeI1: case kTypeU1: *static_cast<std::uint8_t*>(out) = static_cast<std::uint8_t>(v); return true;
    case kTypeI2: case kTypeU2: case kTypeChar: *static_cast<std::uint16_t*>(out) = static_cast<std::uint16_t>(v); return true;
    case kTypeI4: case kTypeU4: *static_cast<std::uint32_t*>(out) = static_cast<std::uint32_t>(v); return true;
    case kTypeI8: case kTypeU8: *static_cast<std::uint64_t*>(out) = v; return true;
    }
    return false;
}

std::size_t numberSize(int code) {
    switch (code) {
    case kTypeBool: case kTypeI1: case kTypeU1: return 1;
    case kTypeChar: case kTypeI2: case kTypeU2: return 2;
    case kTypeI4: case kTypeU4: case kTypeR4: return 4;
    case kTypeI8: case kTypeU8: case kTypeR8: return 8;
    }
    return 0;
}

// A Unity object of class `klass` named `name` (Resources.FindObjectsOfTypeAll + Object.name).
// On the main thread. Null with *error if there's none (or this isn't a Unity game).
void* unityObject(const Call& call, void* klass, const std::string& name, std::string* error) {
    if (!call.unityObject || !call.findAll || !call.getName || !g_api.class_is_subclass_of(klass, call.unityObject, 0)) {
        *error = "objects can only be found by name in Unity games (for Unity objects); use object:<address>";
        return nullptr;
    }
    void* findAll = call.findAll;
    void* getName = call.getName;
    void* type = g_api.type_get_object(g_api.get_root_domain(), g_api.class_get_type(klass));
    void* params[1] = {type};
    void* exception = nullptr;
    void* list = g_api.runtime_invoke(findAll, nullptr, params, &exception);  // on this stack: the GC sees it
    if (exception || !list) {
        *error = "Unity couldn't list them: " + (exception ? exceptionText(exception) : std::string("nothing came back"));
        return nullptr;
    }
    const std::uintptr_t count = g_api.array_length(list);
    std::vector<std::string> names;  // to say what there is if it isn't found
    for (std::uintptr_t i = 0; i < count; ++i) {
        void* object = *reinterpret_cast<void**>(g_api.array_addr_with_size(list, sizeof(void*), i));
        if (!object) continue;
        exception = nullptr;
        void* objectName = g_api.runtime_invoke(getName, object, nullptr, &exception);
        if (exception || !objectName) continue;
        std::string n = owned(g_api.string_to_utf8(objectName));
        if (n == name) return object;
        if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(std::move(n));
    }
    std::sort(names.begin(), names.end());
    // The names with what was typed in them first (the one meant is probably among them).
    auto lower = [](std::string t) {
        for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    const std::string wanted = lower(name);
    std::stable_partition(names.begin(), names.end(),
                          [&](const std::string& n) { return !wanted.empty() && lower(n).find(wanted) != std::string::npos; });
    std::string some;
    for (std::size_t i = 0; i < names.size() && i < 60; ++i) some += (i ? ", " : "") + names[i];
    if (names.size() > 60) some += ", ...";
    *error = "no " + clean(g_api.class_get_name(klass)) + " named \"" + name + "\"" +
             (names.empty() ? std::string(" (none are loaded)") : " (there's " + some + ")");
    return nullptr;
}

// Runs on the game's main thread: converts the arguments, calls, and writes the reply.
void callOnMainThread(void* context) {
    auto* call = static_cast<Call*>(context);
    // Everything Mono hands out lives on this stack while the call runs, where its garbage
    // collector looks for it.
    alignas(16) std::uint8_t values[kMaxArguments][64] = {};
    void* params[kMaxArguments] = {};
    void* signature = g_api.method_signature(call->method);
    void* iter = nullptr;
    std::size_t i = 0;
    while (void* type = g_api.signature_get_params(signature, &iter)) {
        if (i >= call->arguments.size() || i >= kMaxArguments) {
            call->reply = "error the method needs more arguments";
            return;
        }
        const std::string& arg = call->arguments[i];
        void* klass = nullptr;
        const int code = plainTypeCode(type, &klass);
        const std::string typeText = typeName(type);
        auto bad = [&](const std::string& why) {
            call->reply = "error argument " + std::to_string(i + 1) + " (" + typeText + "): " + why;
        };
        if (numberSize(code)) {
            if (!readNumber(arg, code, values[i])) return bad("\"" + arg + "\" isn't a " + typeText);
            params[i] = values[i];
        } else if (code == kTypeString) {
            params[i] = arg == "null" ? nullptr : g_api.string_new(g_api.get_root_domain(), arg.c_str());
        } else if (code == kTypeValueType && klass) {
            // A struct of numbers: "x,y,z" into its instance fields, in order.
            std::size_t at = 0;
            std::size_t offset = 0;
            void* fieldIter = nullptr;
            bool any = false;
            while (void* field = g_api.class_get_fields(klass, &fieldIter)) {
                if (g_api.field_get_flags(field) & kFieldStatic) continue;
                void* fieldClass = nullptr;
                const int fieldCode = plainTypeCode(g_api.field_get_type(field), &fieldClass);
                const std::size_t size = numberSize(fieldCode);
                offset = g_api.field_get_offset(field) - 2 * sizeof(void*);  // offsets count the object header
                if (!size || offset + size > sizeof(values[i])) return bad("only structs made of numbers can be given");
                const auto comma = arg.find(',', at);
                const std::string part = arg.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
                if (!readNumber(part, fieldCode, values[i] + offset)) return bad("\"" + arg + "\": give its fields as numbers, e.g. 1,2,3");
                at = comma == std::string::npos ? arg.size() + 1 : comma + 1;
                any = true;
            }
            if (!any || at <= arg.size()) return bad("\"" + arg + "\" has the wrong number of fields");
            params[i] = values[i];
        } else if (code == kTypeClass || code == kTypeObject) {
            void* object = nullptr;
            if (arg == "null") {
                object = nullptr;
            } else if (arg.rfind("object:", 0) == 0) {
                std::uintptr_t address = 0;
                MEMORY_BASIC_INFORMATION mbi{};
                if (!parse(arg.substr(7), &address) || !VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) ||
                    mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                    return bad("there's no object at " + arg.substr(7));
                }
                object = reinterpret_cast<void*>(address);
                void* actual = g_api.object_get_class(object);
                if (!actual || !klass || !g_api.class_is_subclass_of(actual, klass, 1)) return bad("that object isn't a " + typeText);
            } else {
                std::string why;
                object = klass ? unityObject(*call, klass, arg, &why) : nullptr;
                if (!object) return bad(why.empty() ? "can't find \"" + arg + "\"" : why);
            }
            *reinterpret_cast<void**>(values[i]) = object;  // kept on this stack
            params[i] = object;
        } else {
            return bad("MMOD can't pass a " + typeText + " yet");
        }
        ++i;
    }
    if (i != call->arguments.size()) {
        call->reply = "error the method takes " + std::to_string(i) + " argument(s), not " + std::to_string(call->arguments.size());
        return;
    }
    void* exception = nullptr;
    void* result = g_api.runtime_invoke(call->method, nullptr, params, &exception);
    if (exception) {
        call->reply = "error the game's code threw " + exceptionText(exception);
        return;
    }
    void* returns = g_api.signature_get_return_type(signature);
    if (!returns || g_api.type_get_type(returns) == kTypeVoid) {
        call->reply = "ok";
        return;
    }
    call->reply = "ok " + text(result);
}

// "call <method>\t<argument>...": checked and found here (under the lock), run on the main thread.
std::string prepare(const std::vector<std::string>& args, Call* c) {
    if (args.empty() || args[0].empty()) return "error call needs a method";
    const void* needed[] = {g_api.runtime_invoke, g_api.signature_get_params, g_api.string_new, g_api.object_to_string,
                            g_api.string_to_utf8, g_api.type_get_object, g_api.array_length, g_api.array_addr_with_size,
                            g_api.class_is_subclass_of, g_api.class_get_type, g_api.class_from_name,
                            g_api.method_signature, g_api.signature_get_desc, g_api.signature_get_param_count,
                            g_api.signature_get_return_type, g_api.method_get_flags, g_api.object_get_class,
                            g_api.class_from_mono_type};
    for (const void* f : needed) {
        if (!f) return "error " + g_api.module_name + " can't call methods";
    }
    c->arguments.assign(args.begin() + 1, args.end());
    if (c->arguments.size() > kMaxArguments) return "error too many arguments";
    std::string error;
    c->method = findMethod(args[0], c->arguments.size(), &error);
    if (!c->method) return "error " + error;
    U32 implementation = 0;
    if (!(g_api.method_get_flags(c->method, &implementation) & kMethodStatic)) {
        return "error only static methods can be called (" + args[0] + " needs an object)";
    }
    c->unityObject = findClass("UnityEngine.Object");
    if (c->unityObject) {
        std::string why;
        c->findAll = findMethod("UnityEngine.Resources:FindObjectsOfTypeAll", 1, &why);
        c->getName = findMethod("UnityEngine.Object:get_name", 0, &why);
    }
    return "";  // found: the caller runs it on the main thread (without holding the lock)
}

std::string answerLocked(const std::string& request) {
    std::string error;
    const char* runtime = load(&error);
    if (!runtime) return "error " + error;
    const auto space = request.find(' ');
    const std::string command = request.substr(0, space);
    const std::vector<std::string> args = space == std::string::npos ? std::vector<std::string>{} : split(request.substr(space + 1));

    if (command == "info") return "ok " + g_api.module_name + " " + hex(g_api.get_root_domain());
    if (command == "assemblies") return assemblies();
    std::uintptr_t a = 0;
    std::uintptr_t b = 0;
    if (command == "types") {
        if (args.size() != 1 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        return types(reinterpret_cast<void*>(a));
    }
    if (command == "class") {
        if (args.size() != 2 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        if (!parse(args[1], &b) || (b >> 24) != 0x02) return "error that isn't a type token";
        const void* table = g_api.image_get_table_info(reinterpret_cast<void*>(a), kTableTypeDef);
        const U32 row = static_cast<U32>(b & 0xFFFFFF);
        if (!table || row < 2 || row > static_cast<U32>(g_api.table_info_get_rows(table))) return "error no such type";
        void* klass = g_api.class_get(reinterpret_cast<void*>(a), static_cast<U32>(b));
        if (!klass) return "error Mono couldn't load that class";
        return describe(klass);
    }
    if (command == "find") {
        // find <namespace>\t<name>[\t<image>]: nested classes as Outer/Inner.
        if (args.size() < 2 || !g_api.class_from_name) return "error find needs a namespace and a name";
        std::vector<void*> where;
        if (args.size() >= 3) {
            if (!parse(args[2], &a) || !knownImage(a)) return "error unknown assembly image";
            where.push_back(reinterpret_cast<void*>(a));
        } else {
            where = images();
        }
        for (void* image : where) {
            if (void* klass = g_api.class_from_name(image, args[0].c_str(), args[1].c_str())) return describe(klass);
        }
        return "error no class " + (args[0].empty() ? args[1] : args[0] + "." + args[1]);
    }
    if (command == "describe") {
        if (args.size() != 1 || !parse(args[0], &a) || !g_classes.count(a)) return "error unknown class";
        return describe(reinterpret_cast<void*>(a));
    }
    if (command == "jit") {
        if (args.size() != 1 || !parse(args[0], &a) || !g_methods.count(a)) return "error unknown method";
        if (!g_api.compile_method) return "error " + g_api.module_name + " can't compile methods";
        void* method = reinterpret_cast<void*>(a);
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        if (flags & kMethodAbstract) return "error that method is abstract: it has no code";
        if (g_api.method_get_class) {
            const std::string owner = clean(g_api.class_get_name(g_api.method_get_class(method)));
            if (owner.find('`') != std::string::npos) return "error methods of generic classes have no single address";
        }
        void* code = g_api.compile_method(method);
        if (!code) return "error Mono couldn't compile that method";
        return "ok " + hex(code);
    }
    if (command == "method-at") {
        if (args.size() != 1 || !parse(args[0], &a)) return "error method-at needs an address";
        if (!g_api.jit_info_table_find || !g_api.jit_info_get_method) return "error not available in this Mono";
        void* info = g_api.jit_info_table_find(g_api.get_root_domain(), reinterpret_cast<void*>(a));
        if (!info) return "error that isn't in C# code";
        void* method = g_api.jit_info_get_method(info);
        if (!method) return "error that isn't in C# code";
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        void* klass = g_api.method_get_class ? g_api.method_get_class(method) : nullptr;
        if (klass) g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
        return "ok " + hex(method) + "\t" + hex(klass) + "\t" + clean(klass ? g_api.class_get_namespace(klass) : "") + "\t" +
               clean(klass ? g_api.class_get_name(klass) : "") + "." + clean(g_api.method_get_name(method)) + "\t" +
               hex(g_api.jit_info_get_code_start ? g_api.jit_info_get_code_start(info) : nullptr) + "\t" +
               hex(static_cast<U32>(g_api.jit_info_get_code_size ? g_api.jit_info_get_code_size(info) : 0));
    }
    if (command == "object-class") {
        if (args.size() != 1 || !parse(args[0], &a) || a < 0x10000) return "error object-class needs an object address";
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            return "error there's no object there";
        }
        // A Mono object starts with its vtable, whose first field is the class.
        void* vtable = *reinterpret_cast<void**>(a);
        if (!vtable || !VirtualQuery(vtable, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            return "error there's no object there";
        }
        void* klass = *reinterpret_cast<void**>(vtable);
        void* image = klass && g_api.class_get_image ? g_api.class_get_image(klass) : nullptr;
        if (!image || !knownImage(reinterpret_cast<std::uintptr_t>(image))) return "error there's no object there";
        return describe(klass);
    }
    return "error unknown mono command: " + command;
}

}  // namespace

bool present() {
    for (const char* name : {"mono-2.0-bdwgc.dll", "mono-2.0-sgen.dll", "mono-2.0.dll", "mono.dll"}) {
        if (GetModuleHandleA(name)) return true;
    }
    return false;
}

std::string answer(const std::string& request) {
    if (request.rfind("call", 0) == 0 && (request.size() == 4 || request[4] == ' ')) {
        // Checked and found under the lock; run on the game's main thread without it (that thread
        // may be waiting for the lock itself, e.g. for another request).
        Call c;
        {
            std::lock_guard lock(g_lock);
            try {
                std::string error;
                if (!load(&error)) return "error " + error;
                const std::vector<std::string> args = request.size() > 5 ? split(request.substr(5)) : std::vector<std::string>{};
                const std::string problem = prepare(args, &c);
                if (!problem.empty()) return problem;
            } catch (...) {
                return "error Mono failed on that request";
            }
        }
        std::string error;
        if (!main_thread::run(&callOnMainThread, &c, 2500, &error)) return "error " + error;
        return c.reply.empty() ? "error the call didn't finish" : c.reply;
    }
    std::lock_guard lock(g_lock);
    try {
        return answerLocked(request);
    } catch (...) {
        // /EHa: an access violation inside Mono lands here instead of crashing the game.
        return "error Mono failed on that request";
    }
}

void detach_thread() {
    std::lock_guard lock(g_lock);
    if (t_thread && g_api.thread_detach) {
        try {
            g_api.thread_detach(t_thread);
        } catch (...) {
        }
    }
    t_thread = nullptr;
}

}  // namespace mono
