// A small imitation of Unreal Engine 5.4's internal tables (name pool, object array, classes,
// properties, GWorld and a player), laid out byte-for-byte like the real engine. MMOD's tests
// attach to it so the Unreal reader and pointer features can be tested without a real game.

#include "fake_unreal.hpp"

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

namespace {

struct NamePool {  // FNameEntryAllocator
    std::uint64_t lock;
    std::uint32_t current_block;
    std::uint32_t current_byte_cursor;
    std::uint8_t* blocks[8192];
};

struct ObjectItem {  // FUObjectItem (24 bytes)
    void* object;
    std::int32_t flags;
    std::int32_t cluster_root_index;
    std::int32_t serial_number;
};
static_assert(sizeof(ObjectItem) == 24);

struct ObjectArray {  // FChunkedFixedUObjectArray
    ObjectItem** objects;
    ObjectItem* preallocated;
    std::int32_t max_elements;
    std::int32_t num_elements;
    std::int32_t max_chunks;
    std::int32_t num_chunks;
};

struct FString {
    wchar_t* data;
    std::int32_t num;  // including the terminating null
    std::int32_t max;
};

// UObject offsets
constexpr std::size_t kIndex = 0x0C, kClass = 0x10, kName = 0x18, kOuter = 0x20;
// UStruct offsets
std::size_t kSuper = 0x40, kChildProperties = 0x50, kSize = 0x58;  // (old Unreal 4: 0x30, 0x38, 0x40)
// FField / FProperty offsets. Unreal 4.25-4.27 (use_unreal4_layout) has a 16-byte owner where
// Unreal 5 has 8, so everything after it is 8 bytes further on.
constexpr std::size_t kFieldClass = 0x08;
std::size_t kNext = 0x18, kFieldName = 0x20, kArrayDim = 0x30, kElementSize = 0x34, kOffset = 0x44, kExtra = 0x70;

std::uint8_t* allocate(std::size_t size) {
    return static_cast<std::uint8_t*>(std::calloc(1, size));
}

template <class T>
void put(std::uint8_t* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(T));
}

template <class T>
T get(const std::uint8_t* base, std::size_t offset) {
    T value;
    std::memcpy(&value, base + offset, sizeof(T));
    return value;
}

}  // namespace

// These live in the EXE's data section, like the real engine's globals.
NamePool g_fake_name_pool;
ObjectArray g_fake_object_array;
void* g_fake_gworld;

// Unreal 4 before 4.23 (use_old_unreal4_layout): a TNameEntryArray (16384 FNameEntry* per chunk,
// the module points at it) and the objects in a TStaticIndirectArray of UObject* (in the module).
struct LegacyNames {
    std::uint8_t** chunks[128];
    std::int32_t num_elements;
    std::int32_t num_chunks;
};
struct LegacyObjects {
    void** chunks[512];
    std::int32_t num_elements;
    std::int32_t num_chunks;
};
LegacyNames* g_fake_legacy_names = nullptr;
LegacyObjects g_fake_legacy_objects;
bool g_fake_legacy = false;
std::size_t g_fake_item_object = 0;  // where FUObjectItem's UObject* is: 0, or 8 in Unreal 5.7

namespace {

std::unordered_map<std::string, std::uint32_t> g_names;
std::unordered_map<std::string, std::uint8_t*> g_field_classes;
FakeUnreal g_fake;

std::uint32_t name(const std::string& text) {
    if (auto it = g_names.find(text); it != g_names.end()) return it->second;
    if (g_fake_legacy) {
        // FNameEntry {FNameEntry* HashNext; int32 Index (shifted, bit 0: wide); ...; char Name[] at +0x10}
        auto& names = *g_fake_legacy_names;
        const auto index = static_cast<std::uint32_t>(names.num_elements++);
        if (!names.chunks[0]) names.chunks[0] = static_cast<std::uint8_t**>(std::calloc(16384, sizeof(void*)));
        names.num_chunks = 1;
        std::uint8_t* entry = allocate(0x10 + text.size() + 1);
        put<std::int32_t>(entry, 8, static_cast<std::int32_t>(index << 1));
        std::memcpy(entry + 0x10, text.data(), text.size());
        names.chunks[0][index] = entry;
        g_names.emplace(text, index);
        return index;
    }
    auto& pool = g_fake_name_pool;
    if (!pool.blocks[0]) pool.blocks[0] = allocate(0x20000);
    const std::uint32_t cursor = pool.current_byte_cursor;
    const auto header = static_cast<std::uint16_t>(text.size() << 6);  // Len, not wide
    std::memcpy(pool.blocks[0] + cursor, &header, 2);
    std::memcpy(pool.blocks[0] + cursor + 2, text.data(), text.size());
    pool.current_byte_cursor = (cursor + 2 + static_cast<std::uint32_t>(text.size()) + 1) & ~1u;
    const std::uint32_t index = cursor / 2;  // block 0, 2-byte stride
    g_names.emplace(text, index);
    return index;
}

std::uint8_t* object(const std::string& object_name, std::uint8_t* cls, std::uint8_t* outer, std::size_t size) {
    std::uint8_t* o = allocate(size < 0x60 ? 0x60 : size);
    std::int32_t index = 0;
    if (g_fake_legacy) {
        auto& objects = g_fake_legacy_objects;
        index = objects.num_elements++;
        objects.chunks[0][index] = o;
    } else {
        auto& array = g_fake_object_array;
        index = array.num_elements++;
        // The object pointer: first in the item, or 8 bytes in (Unreal 5.7).
        std::memcpy(reinterpret_cast<std::uint8_t*>(&array.objects[0][index]) + g_fake_item_object, &o, sizeof(o));
    }
    put<std::int32_t>(o, kIndex, index);
    put<void*>(o, kClass, cls);
    put<std::uint32_t>(o, kName, name(object_name));
    put<void*>(o, kOuter, outer);
    return o;
}

std::uint8_t* g_class_class = nullptr;
std::uint8_t* g_package = nullptr;

// ---- A stand-in for UObject::ProcessEvent and two engine functions ----
// Slot 77 of the objects' vtable, like Unreal 5.4's: code that starts by testing the function's
// FunctionFlags (at 0xB0) for FUNC_Native, then jumps to fake_process_event.
std::uint8_t* g_exec_command = nullptr;  // KismetSystemLibrary.ExecuteConsoleCommand
std::uint8_t* g_spawn_object = nullptr;  // GameplayStatics.SpawnObject
std::uint8_t* g_add_health = nullptr;
std::uint8_t* g_get_location = nullptr;  // Actor.K2_GetActorLocation() -> Vector
std::uint8_t* g_set_location = nullptr;  // Actor.K2_SetActorLocation(Vector, bool, bool) -> bool
constexpr std::size_t kLocation = 0x4C0;
std::uint8_t* g_set_mode = nullptr;        // CharacterMovementComponent.SetMovementMode(byte, byte)
std::uint8_t* g_get_collision = nullptr;   // Actor.GetActorEnableCollision() -> bool
std::uint8_t* g_set_collision = nullptr;   // Actor.SetActorEnableCollision(bool)
constexpr std::size_t kCollision = 0x4D8;  // where the fake keeps an actor's collision switch  // where the fake keeps an actor's location (3 floats)    // BP_TestCharacter_C.AddHealth(float) -> float (a Blueprint function)
std::uint8_t* g_line_trace = nullptr;  // KismetSystemLibrary.LineTraceSingle: ground at z 50 where |x| < 5000
// The map's game view: spawning a CameraActor, looking through it, moving and removing it.
std::uint8_t* g_begin_spawn = nullptr;    // GameplayStatics.BeginDeferredActorSpawnFromClass
std::uint8_t* g_finish_spawn = nullptr;   // GameplayStatics.FinishSpawningActor
std::uint8_t* g_view_target = nullptr;    // PlayerController.SetViewTargetWithBlend (kept at controller+0x500)
std::uint8_t* g_set_loc_rot = nullptr;    // Actor.K2_SetActorLocationAndRotation (rotation kept at +0x4F0)
std::uint8_t* g_destroy = nullptr;        // Actor.K2_DestroyActor (+0x4FC = 1)
std::uint8_t* g_capture_scene = nullptr;  // SceneCaptureComponent2D.CaptureScene (counted at +0x200)
std::uint8_t* g_create_target = nullptr;  // KismetRenderingLibrary.CreateRenderTarget2D (size kept at +0x100)
std::uint8_t* g_export_target = nullptr;  // KismetRenderingLibrary.ExportRenderTarget (writes a BMP of that size)
std::uint8_t* g_release_target = nullptr; // KismetRenderingLibrary.ReleaseRenderTarget2D (+0x108 = 1)
std::uint8_t* g_camera_class = nullptr;   // SceneCapture2D
std::uint8_t* g_camera_component_class = nullptr;
std::uint8_t* g_lens_component_class = nullptr;  // CameraComponent (the free camera's lens)
std::uint8_t* g_target_class = nullptr;
std::uint8_t* g_plain_camera_class = nullptr;  // CameraActor (the free camera)
std::uint8_t* g_hide_component = nullptr;  // SceneCaptureComponent.HideComponent (counted at +0x208)
std::uint8_t* g_clear_hidden = nullptr;    // SceneCaptureComponent.ClearHiddenComponents
int g_targets = 0;

// --d3d11: the fake game draws with Direct3D 11 (WARP, no graphics card needed): render targets are
// real textures, CaptureScene fills the target with a test colour on the drawing thread, and that
// thread presents a frame every 16 ms (where MMOD's helper copies the map's picture off).
ID3D11Device* g_device = nullptr;
// --d3d11two: pictures drawn with one device and frames presented with another (as some games
// do), the targets made on the drawing thread.
bool g_twoDevices = false;
std::atomic<std::uint64_t> g_targetWanted{0};  // (width << 32 | height)

ID3D11Texture2D* make_target11(UINT width, UINT height) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* texture = nullptr;
    return SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &texture)) ? texture : nullptr;
}
// --d3d12: the same with Direct3D 12 (WARP): the target is a committed texture with a render target
// view (as engines make them), left readable by shaders after each drawing.
ID3D12Device* g_device12 = nullptr;
ID3D12DescriptorHeap* g_rtvHeap = nullptr;
std::atomic<ID3D12Resource*> g_drawTarget12{nullptr};
std::atomic<ID3D11Texture2D*> g_drawTarget{nullptr};
std::atomic<bool> g_drawWanted{false};
std::uint8_t* g_scene_component_class = nullptr;
std::uint8_t* g_level = nullptr;
int g_cameras = 0;
void** fake_vtable();
wchar_t g_last_command[128] = L"";

// Where an actor's location is kept: its root component's RelativeLocation (0x128), as in the
// engine, or (without one) the fake's own spot in the actor.
std::uint8_t* location_of(void* self_object) {
    auto* self = static_cast<std::uint8_t*>(self_object);
    auto* root = get<std::uint8_t*>(self, 0x1A0);
    return root ? root + 0x128 : self + kLocation;
}
constexpr int kProcessEventSlot = 77;

void fake_process_event(void* self_object, void* function, void* params) {
    auto* p = static_cast<std::uint8_t*>(params);
    if (function == g_exec_command) {
        const auto s = get<FString>(p, 0x08);
        wcsncpy_s(g_last_command, s.data ? s.data : L"", _TRUNCATE);
    } else if (function == g_add_health) {
        auto* self = static_cast<std::uint8_t*>(self_object);
        const float health = get<float>(self, 0x400) + get<float>(p, 0x00);
        put<float>(self, 0x400, health);
        put<float>(p, 0x04, health);
    } else if (function == g_get_location) {
        std::memcpy(p, location_of(self_object), 12);
    } else if (function == g_set_location) {
        std::memcpy(location_of(self_object), p, 12);
        put<std::uint8_t>(p, 0x0E, 1);  // ReturnValue = true
    } else if (function == g_set_mode) {
        put<std::uint8_t>(static_cast<std::uint8_t*>(self_object), 0x201, get<std::uint8_t>(p, 0));
    } else if (function == g_get_collision) {
        put<std::uint8_t>(p, 0, get<std::uint8_t>(static_cast<std::uint8_t*>(self_object), kCollision));
    } else if (function == g_set_collision) {
        put<std::uint8_t>(static_cast<std::uint8_t*>(self_object), kCollision, get<std::uint8_t>(p, 0) ? 1 : 0);
    } else if (function == g_line_trace) {
        // Start at 0x08, End at 0x14; OutHit (0x40) with ImpactPoint at +0x10; ReturnValue at 0xA8.
        const float x = get<float>(p, 0x08), y = get<float>(p, 0x0C);
        const bool hit = x > -5000 && x < 5000 && get<float>(p, 0x10) >= 50 && get<float>(p, 0x1C) <= 50;
        if (hit) {
            put<float>(p, 0x40 + 0x10, x);
            put<float>(p, 0x40 + 0x14, y);
            put<float>(p, 0x40 + 0x18, 50.0f);
        }
        put<std::uint8_t>(p, 0xA8, hit ? 1 : 0);
    } else if (function == g_begin_spawn) {
        // A CameraActor in the level, at the transform's Translation (0x10 + 0x10), with a root and
        // a camera component.
        if (get<std::uint8_t*>(p, 0x08) == g_camera_class) {
            std::uint8_t* a = object("SceneCapture2D_" + std::to_string(g_cameras++), g_camera_class, g_level, 0x500);
            put<void*>(a, 0, fake_vtable());
            std::uint8_t* root = object("SceneComponent", g_scene_component_class, a, 0x200);
            std::uint8_t* camera = object("CaptureComponent2D", g_camera_component_class, a, 0x300);
            put<void*>(camera, 0, fake_vtable());
            put<void*>(a, 0x1A0, root);
            put<void*>(a, 0x2A8, camera);
            std::memcpy(root + 0x128, p + 0x10 + 0x10, 12);
            put<void*>(p, 0x50, a);
        } else if (get<std::uint8_t*>(p, 0x08) == g_plain_camera_class) {
            std::uint8_t* a = object("CameraActor_" + std::to_string(g_cameras++), g_plain_camera_class, g_level, 0x500);
            put<void*>(a, 0, fake_vtable());
            std::uint8_t* root = object("SceneComponent", g_scene_component_class, a, 0x200);
            put<void*>(a, 0x1A0, root);
            std::uint8_t* lens = object("CameraComponent", g_lens_component_class, a, 0x400);
            put<float>(lens, 0x200, 90.0f);  // FieldOfView
            put<float>(lens, 0x2F0, 1.0f);   // PostProcessBlendWeight
            put<void*>(a, 0x2B0, lens);
            std::memcpy(root + 0x128, p + 0x10 + 0x10, 12);
            put<void*>(p, 0x50, a);
        }
    } else if (function == g_finish_spawn) {
        put<void*>(p, 0x40, get<void*>(p, 0x00));
    } else if (function == g_view_target) {
        put<void*>(static_cast<std::uint8_t*>(self_object), 0x500, get<void*>(p, 0x00));
    } else if (function == g_set_loc_rot) {
        std::memcpy(location_of(self_object), p, 12);
        std::memcpy(static_cast<std::uint8_t*>(self_object) + 0x4F0, p + 0x0C, 12);
        put<std::uint8_t>(p, 0x61, 1);
    } else if (function == g_destroy) {
        put<std::uint8_t>(static_cast<std::uint8_t*>(self_object), 0x4FC, 1);
    } else if (function == g_capture_scene) {
        auto* self = static_cast<std::uint8_t*>(self_object);
        put<std::int32_t>(self, 0x200, get<std::int32_t>(self, 0x200) + 1);
        g_drawWanted = true;
    } else if (function == g_hide_component) {
        auto* self = static_cast<std::uint8_t*>(self_object);
        put<std::int32_t>(self, 0x208, get<std::int32_t>(self, 0x208) + 1);
    } else if (function == g_clear_hidden) {
        put<std::int32_t>(static_cast<std::uint8_t*>(self_object), 0x208, 0);
    } else if (function == g_create_target) {
        std::uint8_t* t = object("TextureRenderTarget2D_" + std::to_string(g_targets++), g_target_class, g_package, 0x200);
        put<std::int32_t>(t, 0x100, get<std::int32_t>(p, 0x08));
        put<std::int32_t>(t, 0x104, get<std::int32_t>(p, 0x0C));
        put<void*>(p, 0x28, t);
        if (g_twoDevices) {
            // Made on the drawing thread (see start_fake_d3d11).
            g_targetWanted = static_cast<std::uint64_t>(get<std::int32_t>(p, 0x08)) << 32 |
                             static_cast<std::uint32_t>(get<std::int32_t>(p, 0x0C));
        } else if (g_device) {
            // A real texture, as an engine makes one for a render target.
            if (ID3D11Texture2D* texture = make_target11(static_cast<UINT>(get<std::int32_t>(p, 0x08)),
                                                         static_cast<UINT>(get<std::int32_t>(p, 0x0C)))) {
                if (auto* old = g_drawTarget.exchange(texture)) old->Release();
            }
        }
        if (g_device12) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = static_cast<UINT64>(get<std::int32_t>(p, 0x08));
            desc.Height = static_cast<UINT>(get<std::int32_t>(p, 0x0C));
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            ID3D12Resource* texture = nullptr;
            if (SUCCEEDED(g_device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                              IID_PPV_ARGS(&texture)))) {
                g_device12->CreateRenderTargetView(texture, nullptr, g_rtvHeap->GetCPUDescriptorHandleForHeapStart());
                if (auto* old = g_drawTarget12.exchange(texture)) old->Release();  // (the fake never draws twice at once)
            }
        }
    } else if (function == g_export_target) {
        // A picture of the target's size in a test colour (blue-green), as a 24-bit BMP.
        auto* t = get<std::uint8_t*>(p, 0x08);
        const auto folder = get<FString>(p, 0x10), name = get<FString>(p, 0x20);
        const int w = get<std::int32_t>(t, 0x100), h = get<std::int32_t>(t, 0x104);
        std::wstring path = std::wstring(folder.data ? folder.data : L"") + L"\\" + (name.data ? name.data : L"");
        const int row = (w * 3 + 3) & ~3;
        std::vector<std::uint8_t> bmp(54 + static_cast<std::size_t>(row) * h, 0);
        bmp[0] = 'B';
        bmp[1] = 'M';
        const std::uint32_t fileSize = static_cast<std::uint32_t>(bmp.size()), offset = 54, header = 40;
        std::memcpy(&bmp[2], &fileSize, 4);
        std::memcpy(&bmp[10], &offset, 4);
        std::memcpy(&bmp[14], &header, 4);
        std::memcpy(&bmp[18], &w, 4);
        std::memcpy(&bmp[22], &h, 4);
        bmp[26] = 1;
        bmp[28] = 24;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                std::uint8_t* px = &bmp[54 + static_cast<std::size_t>(y) * row + static_cast<std::size_t>(x) * 3];
                px[0] = 200;  // blue
                px[1] = 120;  // green
                px[2] = 20;   // red
            }
        }
        HANDLE out = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(out, bmp.data(), static_cast<DWORD>(bmp.size()), &written, nullptr);
            CloseHandle(out);
        }
    } else if (function == g_release_target) {
        put<std::uint8_t>(get<std::uint8_t*>(p, 0x00), 0x108, 1);
    } else if (function == g_spawn_object) {
        auto* cls = get<std::uint8_t*>(p, 0x00);
        auto* outer = get<std::uint8_t*>(p, 0x08);
        put<void*>(p, 0x10, object("Console_0", cls, outer, 0x80));
    }
}
void fake_other_virtual() {}

void** fake_vtable() {
    static void** table = nullptr;
    if (table) return table;
    table = static_cast<void**>(std::calloc(kProcessEventSlot + 8, sizeof(void*)));
    for (int i = 0; i < kProcessEventSlot + 4; ++i) table[i] = reinterpret_cast<void*>(&fake_other_virtual);
    auto* code = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    const std::uint8_t test[] = {0xF7, 0x82, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00};  // test dword ptr [rdx+0xB0], 0x400
    std::memcpy(code, test, sizeof(test));
    code[10] = 0x48;  // mov rax, fake_process_event
    code[11] = 0xB8;
    const auto target = reinterpret_cast<std::uint64_t>(&fake_process_event);
    std::memcpy(code + 12, &target, 8);
    code[20] = 0xFF;  // jmp rax
    code[21] = 0xE0;
    table[kProcessEventSlot] = code;
    return table;
}

std::uint8_t* make_class(const std::string& class_name, std::uint8_t* super, std::int32_t size) {
    std::uint8_t* c = object(class_name, g_class_class, g_package, 0x100);
    put<void*>(c, kSuper, super);
    put<std::int32_t>(c, kSize, size);
    return c;
}

std::uint8_t* make_class(const std::string& class_name, std::uint8_t* super, std::int32_t size);

std::uint8_t* field_class(const std::string& type) {
    auto& fc = g_field_classes[type];
    if (!fc && g_fake_legacy) {
        fc = make_class(type, nullptr, 0x80);  // a UProperty's class is a UClass named after it
    } else if (!fc) {
        fc = allocate(0x40);
        put<std::uint32_t>(fc, 0, name(type));  // FFieldClass starts with its FName
    }
    return fc;
}

std::uint8_t* add_property(std::uint8_t* strukt, const std::string& property_name, const std::string& type,
                           std::int32_t offset, std::int32_t size, void* extra = nullptr) {
    std::uint8_t* p = nullptr;
    if (g_fake_legacy) {
        p = object(property_name, field_class(type), strukt, 0xA0);  // a UProperty is a UObject
    } else {
        p = allocate(0xA0);
        put<void*>(p, kFieldClass, field_class(type));
        put<std::uint32_t>(p, kFieldName, name(property_name));
    }
    put<std::int32_t>(p, kArrayDim, 1);
    put<std::int32_t>(p, kElementSize, size);
    put<std::int32_t>(p, kOffset, offset);
    put<void*>(p, kExtra, extra);
    // Append to the end of the struct's ChildProperties chain.
    std::size_t link = kChildProperties;
    std::uint8_t* owner = strukt;
    while (auto* next = get<std::uint8_t*>(owner, link)) {
        owner = next;
        link = kNext;
    }
    put<void*>(owner, link, p);
    return p;
}

// A property that isn't in a struct's list (an array's element, a map's key or value).
std::uint8_t* inner_property(const std::string& type) {
    if (g_fake_legacy) return object("Inner", field_class(type), g_package, 0xA0);  // a UProperty is a UObject
    std::uint8_t* p = allocate(0xA0);
    put<void*>(p, kFieldClass, field_class(type));
    return p;
}

}  // namespace

void use_unreal57_items() {
    g_fake_item_object = 8;
}

void use_old_unreal4_layout() {
    g_fake_legacy = true;
    g_fake_legacy_names = static_cast<LegacyNames*>(std::calloc(1, sizeof(LegacyNames)));
    g_fake_legacy_objects.chunks[0] = static_cast<void**>(std::calloc(16384, sizeof(void*)));
    g_fake_legacy_objects.num_chunks = 1;
    kSuper = 0x30;
    kChildProperties = 0x38;  // UStruct::Children
    kSize = 0x40;
    kNext = 0x28;             // UField::Next
    kFieldName = 0x18;        // the UObject's own name
    kArrayDim = 0x30;
    kElementSize = 0x34;
    kOffset = 0x4C;
    kExtra = 0x70;
}

void use_unreal4_layout() {
    for (std::size_t* offset : {&kNext, &kFieldName, &kArrayDim, &kElementSize, &kOffset, &kExtra}) *offset += 8;
}

const FakeUnreal& build_fake_unreal() {
    if (g_fake.pawn) return g_fake;

    // The real pool always starts with these two names.
    name("None");
    name("ByteProperty");

    auto& array = g_fake_object_array;
    if (!g_fake_legacy) {
        array.objects = static_cast<ObjectItem**>(std::calloc(1, sizeof(ObjectItem*)));
        array.objects[0] = static_cast<ObjectItem*>(std::calloc(65536, sizeof(ObjectItem)));
    }
    array.max_elements = 65536;
    array.max_chunks = 1;
    array.num_chunks = 1;

    // Bootstrap: a package and the "Class" class, which is its own class.
    g_package = object("/Script/CoreUObject", nullptr, nullptr, 0x60);
    std::uint8_t* object_class = object("Object", nullptr, g_package, 0x100);
    g_class_class = object("Class", nullptr, g_package, 0x100);
    put<void*>(g_class_class, kClass, g_class_class);
    put<void*>(object_class, kClass, g_class_class);
    put<void*>(g_class_class, kSuper, object_class);
    put<std::int32_t>(object_class, kSize, 0x28);
    std::uint8_t* package_class = make_class("Package", object_class, 0x80);
    put<void*>(g_package, kClass, package_class);
    std::uint8_t* script_struct = make_class("ScriptStruct", object_class, 0xC0);

    std::uint8_t* scene_component = make_class("SceneComponent", object_class, 0x200);
    std::uint8_t* actor = make_class("Actor", object_class, 0x2A0);
    add_property(actor, "RootComponent", "ObjectProperty", 0x1A0, 8, scene_component);
    add_property(actor, "CustomTimeDilation", "FloatProperty", 0x68, 4);  // the actor's own speed
    std::uint8_t* pawn_class = make_class("Pawn", actor, 0x340);
    std::uint8_t* game_instance_class = make_class("GameInstance", object_class, 0x1A0);
    std::uint8_t* local_player_class = make_class("LocalPlayer", object_class, 0x200);
    std::uint8_t* controller_class = make_class("PlayerController", actor, 0x800);
    std::uint8_t* world_class = make_class("World", object_class, 0x900);
    add_property(world_class, "OwningGameInstance", "ObjectProperty", 0x1D8, 8, game_instance_class);
    // World -> PersistentLevel -> WorldSettings, whose TimeDilation is the game's speed.
    std::uint8_t* world_settings_class = make_class("WorldSettings", actor, 0x400);
    add_property(world_settings_class, "TimeDilation", "FloatProperty", 0x3C0, 4);
    add_property(world_settings_class, "MinGlobalTimeDilation", "FloatProperty", 0x3C4, 4);
    add_property(world_settings_class, "MaxGlobalTimeDilation", "FloatProperty", 0x3C8, 4);
    std::uint8_t* level_class = make_class("Level", object_class, 0x400);
    add_property(level_class, "WorldSettings", "ObjectProperty", 0x298, 8, world_settings_class);
    add_property(world_class, "PersistentLevel", "ObjectProperty", 0x30, 8, level_class);
    std::uint8_t* local_player_prop = inner_property("ObjectProperty");
    put<std::uint32_t>(local_player_prop, kFieldName, name("LocalPlayers"));
    put<std::int32_t>(local_player_prop, kElementSize, 8);
    put<void*>(local_player_prop, kExtra, local_player_class);
    add_property(game_instance_class, "LocalPlayers", "ArrayProperty", 0x38, 16, local_player_prop);
    add_property(local_player_class, "PlayerController", "ObjectProperty", 0x30, 8, controller_class);
    add_property(controller_class, "AcknowledgedPawn", "ObjectProperty", 0x338, 8, pawn_class);

    std::uint8_t* stats_struct = object("TestStats", script_struct, g_package, 0x100);
    put<std::int32_t>(stats_struct, kSize, 8);
    add_property(stats_struct, "Level", "IntProperty", 0x0, 4);
    add_property(stats_struct, "XP", "FloatProperty", 0x4, 4);
    // The engine's Vector (old Unreal 4's layout is worked out from it).
    std::uint8_t* vector_struct = object("Vector", script_struct, g_package, 0x100);
    put<std::int32_t>(vector_struct, kSize, 12);
    add_property(vector_struct, "X", "FloatProperty", 0x0, 4);
    add_property(vector_struct, "Y", "FloatProperty", 0x4, 4);
    add_property(vector_struct, "Z", "FloatProperty", 0x8, 4);

    // Blueprint script: a class with a function, run by the "script interpreter" in main.cpp.
    std::uint8_t* function_class = make_class("Function", object_class, 0xE0);
    std::uint8_t* survival_class = make_class("BP_Survival_C", object_class, 0x40);
    add_property(survival_class, "Thirst", "DoubleProperty", 0x30, 8);
    std::uint8_t* update_thirst = object("UpdateThirst", function_class, survival_class, 0xE0);
    std::uint8_t* survival = object("BP_Survival_C_0", survival_class, g_package, 0x40);
    put<double>(survival, 0x30, 100.0);
    g_fake.survival = survival;
    g_fake.thirst = reinterpret_cast<double*>(survival + 0x30);
    g_fake.update_thirst = update_thirst;

    std::uint8_t* character = make_class("BP_TestCharacter_C", pawn_class, 0x500);
    add_property(character, "Health", "FloatProperty", 0x400, 4);
    add_property(character, "Stamina", "DoubleProperty", 0x408, 8);
    add_property(character, "Ammo", "IntProperty", 0x410, 4);
    std::uint8_t* god = add_property(character, "bGodMode", "BoolProperty", 0x414, 1);
    put<std::uint8_t>(god, kExtra, 1);      // FieldSize
    put<std::uint8_t>(god, kExtra + 1, 0);  // ByteOffset
    put<std::uint8_t>(god, kExtra + 2, 2);  // ByteMask: bit 1
    put<std::uint8_t>(god, kExtra + 3, 2);  // FieldMask
    add_property(character, "PlayerName", "StrProperty", 0x418, 16);
    add_property(character, "Stats", "StructProperty", 0x430, 8, stats_struct);
    // TMap<uint8, double> Speeds, laid out like UE 5.4's FMapProperty (as seen in a UE 5.4 game).
    std::uint8_t* speeds = add_property(character, "Speeds", "MapProperty", 0x440, 0x50);
    std::uint8_t* speed_key = inner_property("ByteProperty");
    put<std::uint32_t>(speed_key, kFieldName, name("Speeds_Key"));
    put<std::int32_t>(speed_key, kElementSize, 1);
    // Its keys are an enum: UEnum with Names (TArray<TPair<FName, int64>>) at +0x40.
    std::uint8_t* enum_class = make_class("Enum", object_class, 0x60);
    std::uint8_t* speed_enum = object("ETestSpeed", enum_class, g_package, 0x60);
    std::uint8_t* enum_names = allocate(3 * 16);
    const std::pair<const char*, std::int64_t> enum_values[] = {
        {"ETestSpeed::Walking", 1}, {"ETestSpeed::Running", 2}, {"ETestSpeed::Crawling", 5}};
    for (int i = 0; i < 3; ++i) {
        put<std::uint32_t>(enum_names, i * 16, name(enum_values[i].first));
        put<std::int64_t>(enum_names, i * 16 + 8, enum_values[i].second);
    }
    put<void*>(speed_enum, 0x40, enum_names);
    put<std::int32_t>(speed_enum, 0x48, 3);
    put<std::int32_t>(speed_enum, 0x4C, 3);
    put<void*>(speed_key, kExtra, speed_enum);
    std::uint8_t* speed_value = inner_property("DoubleProperty");
    put<std::uint32_t>(speed_value, kFieldName, name("Speeds_Value"));
    put<std::int32_t>(speed_value, kElementSize, 8);
    put<void*>(speeds, kExtra, speed_key);
    put<void*>(speeds, kExtra + 8, speed_value);
    put<std::int32_t>(speeds, kExtra + 0x10, 8);     // ValueOffset
    put<std::int32_t>(speeds, kExtra + 0x14, 0x10);  // HashNextIdOffset
    put<std::int32_t>(speeds, kExtra + 0x18, 0x14);  // HashIndexOffset
    put<std::int32_t>(speeds, kExtra + 0x1C, 0x18);  // entry size
    // FText Title: { ITextData*; uint32 Flags }, the text data holding an FString at +0x28.
    add_property(character, "Title", "TextProperty", 0x490, 0x10);
    // An array laid out as Unreal 5 does it: EArrayPropertyFlags first, then the element property.
    {
        std::uint8_t* items = add_property(character, "Debug Items", "ArrayProperty", 0x4E8, 16);
        std::uint8_t* element = inner_property("IntProperty");
        put<std::int32_t>(element, kElementSize, 4);
        put<std::uint64_t>(items, kExtra, 0);  // ArrayFlags (none)
        put<void*>(items, kExtra + 8, element);
    }
    add_property(character, "Target", "ObjectProperty", 0x4E0, 8, actor);  // nothing yet (null)

    // Instances: World -> GameInstance -> LocalPlayers[0] -> PlayerController -> pawn
    std::uint8_t* level_package = object("/Game/Maps/TestMap", package_class, nullptr, 0x80);
    std::uint8_t* world = object("TestMap", world_class, level_package, 0x900);
    std::uint8_t* game_instance = object("GameInstance_0", game_instance_class, nullptr, 0x1A0);
    std::uint8_t* local_player = object("LocalPlayer_0", local_player_class, game_instance, 0x200);
    std::uint8_t* controller = object("PlayerController_0", controller_class, world, 0x800);
    std::uint8_t* pawn = object("BP_TestCharacter_C_0", character, world, 0x500);
    put<void*>(world, 0x1D8, game_instance);
    std::uint8_t* level = object("PersistentLevel", level_class, world, 0x400);
    std::uint8_t* settings = object("WorldSettings", world_settings_class, level, 0x400);
    put<void*>(world, 0x30, level);
    put<void*>(level, 0x298, settings);
    put<float>(settings, 0x3C0, 1.0f);
    put<float>(settings, 0x3C4, 0.0001f);
    put<float>(settings, 0x3C8, 20.0f);
    auto** players = static_cast<std::uint8_t**>(std::calloc(4, sizeof(void*)));
    players[0] = local_player;
    put<void*>(game_instance, 0x38, players);
    put<std::int32_t>(game_instance, 0x40, 1);  // Num
    put<std::int32_t>(game_instance, 0x44, 4);  // Max
    put<void*>(local_player, 0x30, controller);
    put<void*>(controller, 0x338, pawn);

    put<float>(pawn, 0x68, 1.0f);  // CustomTimeDilation
    {
        auto* debugItems = reinterpret_cast<std::int32_t*>(allocate(3 * sizeof(std::int32_t)));
        debugItems[0] = 11;
        debugItems[1] = 22;
        debugItems[2] = 33;
        put<void*>(pawn, 0x4E8, debugItems);
        put<std::int32_t>(pawn, 0x4F0, 3);
        put<std::int32_t>(pawn, 0x4F4, 3);
    }
    put<float>(pawn, 0x400, 87.5f);
    put<double>(pawn, 0x408, 64.25);
    put<std::int32_t>(pawn, 0x410, 30);
    put<std::uint8_t>(pawn, 0x414, 0);
    static wchar_t player_name[] = L"Tester";
    put<FString>(pawn, 0x418, FString{player_name, 7, 7});
    put<std::int32_t>(pawn, 0x430, 7);
    put<float>(pawn, 0x434, 1234.5f);

    // Speeds: 4 slots, slot 2 freed (a removed entry): {1: 250, 2: 600, 5: 100}.
    std::uint8_t* entries = allocate(4 * 0x18);
    const std::pair<std::uint8_t, double> speed_entries[] = {{1, 250.0}, {2, 600.0}, {9, 0.0}, {5, 100.0}};
    for (int i = 0; i < 4; ++i) {
        put<std::uint8_t>(entries, i * 0x18, speed_entries[i].first);
        put<double>(entries, i * 0x18 + 8, speed_entries[i].second);
        put<std::int32_t>(entries, i * 0x18 + 0x10, -1);
    }
    put<void*>(pawn, 0x440, entries);
    put<std::int32_t>(pawn, 0x448, 4);           // Num (slots)
    put<std::int32_t>(pawn, 0x44C, 4);           // Max
    put<std::uint32_t>(pawn, 0x450, 0b1011);     // allocation flags: slots 0, 1, 3 used
    put<std::int32_t>(pawn, 0x468, 4);           // NumBits
    put<std::int32_t>(pawn, 0x46C, 128);         // MaxBits (inline)
    put<std::int32_t>(pawn, 0x470, 2);           // FirstFreeIndex
    put<std::int32_t>(pawn, 0x474, 1);           // NumFreeIndices

    static wchar_t title[] = L"Wanderer Ü";
    std::uint8_t* text_data = allocate(0x60);
    put<std::int32_t>(text_data, 0x08, 1);  // reference count
    put<FString>(text_data, 0x28, FString{title, 11, 11});
    put<void*>(pawn, 0x490, text_data);

    // ProcessEvent's world (64-bit only, like MMOD's calls): Default__Object's vtable, the two
    // functions MMOD calls, an engine whose viewport has no console, and a Console class.
#if defined(_WIN64)
    if (!g_fake_legacy) {
        std::uint8_t* object_cdo = object("Default__Object", object_class, g_package, 0x40);
        put<void*>(object_cdo, 0, fake_vtable());
        auto native = [&](std::uint8_t* fn, std::int32_t size, std::int32_t ret) {
            put<std::uint32_t>(fn, 0xB0, 0x04022403);  // Final | RequiredAPI | Native | Static | Public | BlueprintCallable
            put<std::uint8_t>(fn, 0xB4, 3);
            put<std::uint16_t>(fn, 0xB6, static_cast<std::uint16_t>(size));
            put<std::uint16_t>(fn, 0xB8, static_cast<std::uint16_t>(ret));
        };
        std::uint8_t* kismet = make_class("KismetSystemLibrary", object_class, 0x28);
        put<void*>(object("Default__KismetSystemLibrary", kismet, g_package, 0x40), 0, fake_vtable());
        g_exec_command = object("ExecuteConsoleCommand", function_class, kismet, 0xE0);
        native(g_exec_command, 0x20, 0xFFFF);
        add_property(g_exec_command, "WorldContextObject", "ObjectProperty", 0x00, 8, object_class);
        add_property(g_exec_command, "Command", "StrProperty", 0x08, 16);
        add_property(g_exec_command, "SpecificPlayer", "ObjectProperty", 0x18, 8, controller_class);
        std::uint8_t* statics = make_class("GameplayStatics", object_class, 0x28);
        put<void*>(object("Default__GameplayStatics", statics, g_package, 0x40), 0, fake_vtable());
        g_spawn_object = object("SpawnObject", function_class, statics, 0xE0);
        native(g_spawn_object, 0x18, 0x10);
        add_property(g_spawn_object, "ObjectClass", "ClassProperty", 0x00, 8, object_class);
        add_property(g_spawn_object, "Outer", "ObjectProperty", 0x08, 8, object_class);
        add_property(g_spawn_object, "ReturnValue", "ObjectProperty", 0x10, 8, object_class);

        std::uint8_t* console_class = make_class("Console", object_class, 0x80);
        std::uint8_t* viewport_class = make_class("GameViewportClient", object_class, 0x100);
        add_property(viewport_class, "ViewportConsole", "ObjectProperty", 0x40, 8, console_class);
        std::uint8_t* engine_class = make_class("GameEngine", object_class, 0x200);
        add_property(engine_class, "GameViewport", "ObjectProperty", 0x100, 8, viewport_class);
        add_property(engine_class, "ConsoleClass", "ClassProperty", 0x108, 8, g_class_class);
        std::uint8_t* engine = object("GameEngine_0", engine_class, g_package, 0x200);
        std::uint8_t* viewport = object("GameViewportClient_0", viewport_class, engine, 0x100);
        put<void*>(engine, 0x100, viewport);
        put<void*>(engine, 0x108, console_class);
        g_fake.last_console_command = g_last_command;

        // A Blueprint function of the player's class, in its function list (UStruct::Children at 0x48,
        // UField::Next at 0x28), with its parameters flagged like the engine's (FProperty
        // PropertyFlags at 0x38: CPF_Parm 0x80, CPF_OutParm 0x100, CPF_ReturnParm 0x400).
        g_add_health = object("AddHealth", function_class, character, 0xE0);
        put<std::uint32_t>(g_add_health, 0xB0, 0x0C020400);  // BlueprintCallable | Public | Native (for the fake)
        put<std::uint8_t>(g_add_health, 0xB4, 2);
        put<std::uint16_t>(g_add_health, 0xB6, 0xC);
        put<std::uint16_t>(g_add_health, 0xB8, 4);
        put<std::uint64_t>(add_property(g_add_health, "Amount", "FloatProperty", 0x00, 4), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_add_health, "ReturnValue", "FloatProperty", 0x04, 4), 0x38, 0x580);
        put<std::uint64_t>(add_property(g_add_health, "Temp_Local", "FloatProperty", 0x08, 4), 0x38, 0x200);  // not a parameter
        put<void*>(character, kChildProperties - 8, g_add_health);
        put<void*>(pawn, 0, fake_vtable());  // real objects start with their vtable

        // Actor.K2_GetActorLocation / K2_SetActorLocation (the player starts at 100, 200, 300).
        auto boolParam = [&](std::uint8_t* fn, const char* n, std::int32_t at, std::uint64_t flags) {
            std::uint8_t* b = add_property(fn, n, "BoolProperty", at, 1);
            put<std::uint64_t>(b, 0x38, flags);
            put<std::uint8_t>(b, kExtra, 1);      // FieldSize
            put<std::uint8_t>(b, kExtra + 1, 0);  // ByteOffset
            put<std::uint8_t>(b, kExtra + 2, 1);  // ByteMask
            put<std::uint8_t>(b, kExtra + 3, 0xFF);
        };
        g_get_location = object("K2_GetActorLocation", function_class, actor, 0xE0);
        put<std::uint32_t>(g_get_location, 0xB0, 0x54820400);
        put<std::uint8_t>(g_get_location, 0xB4, 1);
        put<std::uint16_t>(g_get_location, 0xB6, 12);
        put<std::uint16_t>(g_get_location, 0xB8, 0);
        put<std::uint64_t>(add_property(g_get_location, "ReturnValue", "StructProperty", 0x00, 12, vector_struct), 0x38, 0x580);
        g_set_location = object("K2_SetActorLocation", function_class, actor, 0xE0);
        put<std::uint32_t>(g_set_location, 0xB0, 0x04C20400);
        put<std::uint8_t>(g_set_location, 0xB4, 4);
        put<std::uint16_t>(g_set_location, 0xB6, 0x10);
        put<std::uint16_t>(g_set_location, 0xB8, 0x0E);
        put<std::uint64_t>(add_property(g_set_location, "NewLocation", "StructProperty", 0x00, 12, vector_struct), 0x38, 0x80);
        boolParam(g_set_location, "bSweep", 0x0C, 0x80);
        boolParam(g_set_location, "bTeleport", 0x0D, 0x80);
        boolParam(g_set_location, "ReturnValue", 0x0E, 0x580);
        put<void*>(actor, kChildProperties - 8, g_get_location);
        put<void*>(g_get_location, 0x28, g_set_location);  // UField::Next
        // Fly: the Character's CharacterMovement (MovementMode at 0x201) and collision on/off.
        std::uint8_t* movement_class = make_class("CharacterMovementComponent", object_class, 0x600);
        add_property(movement_class, "MovementMode", "ByteProperty", 0x201, 1);
        add_property(movement_class, "Velocity", "StructProperty", 0x100, 12, vector_struct);
        add_property(movement_class, "MaxFlySpeed", "FloatProperty", 0x210, 4);
        add_property(movement_class, "JumpZVelocity", "FloatProperty", 0x214, 4);
        add_property(movement_class, "GravityScale", "FloatProperty", 0x218, 4);
        add_property(character, "JumpMaxCount", "IntProperty", 0x4F8, 4);
        add_property(character, "CharacterMovement", "ObjectProperty", 0x4D0, 8, movement_class);
        std::uint8_t* movement = object("CharMoveComp", movement_class, pawn, 0x600);
        put<void*>(movement, 0, fake_vtable());
        put<std::uint8_t>(movement, 0x201, 1);  // Walking
        put<float>(movement, 0x210, 800.0f);   // MaxFlySpeed
        put<float>(movement, 0x214, 420.0f);   // JumpZVelocity
        put<float>(movement, 0x218, 1.0f);     // GravityScale
        put<std::int32_t>(pawn, 0x4F8, 1);     // JumpMaxCount
        // AActor.bCanBeDamaged: one bit of a byte of bits, as the engine keeps it (on).
        std::uint8_t* damaged = add_property(actor, "bCanBeDamaged", "BoolProperty", 0x5A, 1);
        put<std::uint8_t>(damaged, kExtra, 1);         // FieldSize
        put<std::uint8_t>(damaged, kExtra + 1, 0);     // ByteOffset
        put<std::uint8_t>(damaged, kExtra + 2, 0x04);  // ByteMask
        put<std::uint8_t>(damaged, kExtra + 3, 0x04);  // FieldMask
        put<std::uint8_t>(pawn, 0x5A, 0x04 | 0x01);    // on, beside another bit that stays as it is
        put<void*>(pawn, 0x4D0, movement);
        put<std::uint8_t>(pawn, kCollision, 1);
        g_set_mode = object("SetMovementMode", function_class, movement_class, 0xE0);
        put<std::uint32_t>(g_set_mode, 0xB0, 0x04020400);
        put<std::uint16_t>(g_set_mode, 0xB6, 2);
        put<std::uint16_t>(g_set_mode, 0xB8, 0xFFFF);
        put<std::uint64_t>(add_property(g_set_mode, "NewMovementMode", "ByteProperty", 0x00, 1), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_set_mode, "NewCustomMode", "ByteProperty", 0x01, 1), 0x38, 0x80);
        put<void*>(movement_class, kChildProperties - 8, g_set_mode);
        g_get_collision = object("GetActorEnableCollision", function_class, actor, 0xE0);
        put<std::uint32_t>(g_get_collision, 0xB0, 0x54020400);
        put<std::uint16_t>(g_get_collision, 0xB6, 1);
        put<std::uint16_t>(g_get_collision, 0xB8, 0);
        boolParam(g_get_collision, "ReturnValue", 0x00, 0x580);
        g_set_collision = object("SetActorEnableCollision", function_class, actor, 0xE0);
        put<std::uint32_t>(g_set_collision, 0xB0, 0x04020400);
        put<std::uint16_t>(g_set_collision, 0xB6, 1);
        put<std::uint16_t>(g_set_collision, 0xB8, 0xFFFF);
        boolParam(g_set_collision, "bNewActorEnableCollision", 0x00, 0x80);
        put<void*>(g_set_location, 0x28, g_get_collision);
        put<void*>(g_get_collision, 0x28, g_set_collision);

        // The overhead map: SceneComponent.RelativeLocation, the player's root component (where its
        // location is kept from here on), a few actors in the level and the engine's line trace.
        add_property(scene_component, "RelativeLocation", "StructProperty", 0x128, 12, vector_struct);
        auto placed = [&](const std::string& n, std::uint8_t* cls, std::uint8_t* outer, float x, float y, float z) {
            std::uint8_t* a = object(n, cls, outer, 0x500);
            put<void*>(a, 0, fake_vtable());
            std::uint8_t* root = object("DefaultSceneRoot", scene_component, a, 0x200);
            put<void*>(a, 0x1A0, root);
            put<float>(root, 0x128, x);
            put<float>(root, 0x12C, y);
            put<float>(root, 0x130, z);
            return a;
        };
        std::uint8_t* chest_class = make_class("BP_Chest_C", actor, 0x2A0);
        std::uint8_t* mesh_actor_class = make_class("StaticMeshActor", actor, 0x2A0);
        placed("BP_Chest_C_1", chest_class, level, 1000, 2000, 60);
        placed("BP_Chest_C_2", chest_class, level, -3000, 500, 60);
        placed("StaticMeshActor_7", mesh_actor_class, level, 4000, -4000, 0);
        placed("GameManager_0", mesh_actor_class, level, 0, 0, 0);            // no place: left off the map
        placed("Default__BP_Chest_C", chest_class, g_package, 9, 9, 9);       // not in the world
        // A streamed-in level: in its own package and world, but owned by the loaded world
        // (ULevel::OwningWorld); and a level of a world that isn't loaded.
        add_property(level_class, "OwningWorld", "ObjectProperty", 0x2B0, 8, world_class);
        put<void*>(level, 0x2B0, world);
        auto subLevel = [&](const std::string& map, std::uint8_t* owner) {
            std::uint8_t* package = object("/Game/Maps/" + map, package_class, nullptr, 0x80);
            std::uint8_t* sub_world = object(map, world_class, package, 0x900);
            std::uint8_t* sub_level = object("PersistentLevel", level_class, sub_world, 0x400);
            put<void*>(sub_level, 0x2B0, owner);
            return sub_level;
        };
        placed("BP_Chest_C_9", chest_class, subLevel("TestMap_Cave", world), 2000, -2000, -500);
        placed("BP_Chest_C_10", chest_class, subLevel("OtherMap", nullptr), 7, 7, 7);
        std::uint8_t* pawn_root = object("CollisionCylinder", scene_component, pawn, 0x200);
        put<void*>(pawn, 0x1A0, pawn_root);
        put<float>(pawn_root, 0x128, 100.0f);
        put<float>(pawn_root, 0x12C, 200.0f);
        put<float>(pawn_root, 0x130, 300.0f);

        std::uint8_t* color_struct = object("LinearColor", script_struct, g_package, 0x100);
        put<std::int32_t>(color_struct, kSize, 16);
        add_property(color_struct, "R", "FloatProperty", 0x0, 4);
        add_property(color_struct, "G", "FloatProperty", 0x4, 4);
        add_property(color_struct, "B", "FloatProperty", 0x8, 4);
        add_property(color_struct, "A", "FloatProperty", 0xC, 4);
        std::uint8_t* hit_struct = object("HitResult", script_struct, g_package, 0x100);
        put<std::int32_t>(hit_struct, kSize, 0x40);
        add_property(hit_struct, "Time", "FloatProperty", 0x0, 4);
        add_property(hit_struct, "ImpactPoint", "StructProperty", 0x10, 12, vector_struct);
        g_line_trace = object("LineTraceSingle", function_class, kismet, 0xE0);
        put<std::uint32_t>(g_line_trace, 0xB0, 0x14C22401);
        put<std::uint8_t>(g_line_trace, 0xB4, 13);
        put<std::uint16_t>(g_line_trace, 0xB6, 0xAC);
        put<std::uint16_t>(g_line_trace, 0xB8, 0xA8);
        put<std::uint64_t>(add_property(g_line_trace, "WorldContextObject", "ObjectProperty", 0x00, 8, object_class), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "Start", "StructProperty", 0x08, 12, vector_struct), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "End", "StructProperty", 0x14, 12, vector_struct), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "TraceChannel", "ByteProperty", 0x20, 1), 0x38, 0x80);
        boolParam(g_line_trace, "bTraceComplex", 0x21, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "ActorsToIgnore", "ArrayProperty", 0x28, 16, inner_property("ObjectProperty")), 0x38,
                           0x8000182);
        put<std::uint64_t>(add_property(g_line_trace, "DrawDebugType", "ByteProperty", 0x38, 1), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "OutHit", "StructProperty", 0x40, 0x40, hit_struct), 0x38, 0x180);
        boolParam(g_line_trace, "bIgnoreSelf", 0x80, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "TraceColor", "StructProperty", 0x84, 16, color_struct), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "TraceHitColor", "StructProperty", 0x94, 16, color_struct), 0x38, 0x80);
        put<std::uint64_t>(add_property(g_line_trace, "DrawTime", "FloatProperty", 0xA4, 4), 0x38, 0x80);
        boolParam(g_line_trace, "ReturnValue", 0xA8, 0x580);
        put<void*>(kismet, kChildProperties - 8, g_line_trace);

        // The game view's camera.
        g_level = level;
        g_scene_component_class = scene_component;
        g_camera_component_class = make_class("SceneCaptureComponent2D", scene_component, 0x300);
        g_camera_class = make_class("SceneCapture2D", actor, 0x500);
        g_target_class = make_class("TextureRenderTarget2D", object_class, 0x200);
        add_property(g_camera_class, "CaptureComponent2D", "ObjectProperty", 0x2A8, 8, g_camera_component_class);
        auto boolField = [&](std::uint8_t* owner, const char* n, std::int32_t at, std::uint8_t mask) {
            std::uint8_t* b = add_property(owner, n, "BoolProperty", at, 1);
            put<std::uint8_t>(b, kExtra, 1);
            put<std::uint8_t>(b, kExtra + 1, 0);
            put<std::uint8_t>(b, kExtra + 2, mask);
            put<std::uint8_t>(b, kExtra + 3, mask);
        };
        add_property(g_camera_component_class, "TextureTarget", "ObjectProperty", 0x110, 8, g_target_class);
        add_property(g_camera_component_class, "CaptureSource", "ByteProperty", 0x118, 1);
        add_property(g_camera_component_class, "FOVAngle", "FloatProperty", 0x11C, 4);
        boolField(g_camera_component_class, "bCaptureEveryFrame", 0x120, 1);
        boolField(g_camera_component_class, "bCaptureOnMovement", 0x120, 2);
        boolField(g_camera_component_class, "bAlwaysPersistRenderingState", 0x120, 4);
        std::uint8_t* post_struct = object("PostProcessSettings", script_struct, g_package, 0x100);
        put<std::int32_t>(post_struct, kSize, 0x20);
        boolField(post_struct, "bOverride_AutoExposureBias", 0x00, 1);
        add_property(post_struct, "AutoExposureBias", "FloatProperty", 0x04, 4);
        add_property(g_camera_component_class, "PostProcessSettings", "StructProperty", 0x140, 0x20, post_struct);
        add_property(controller_class, "ViewTargetForTests", "ObjectProperty", 0x500, 8, actor);
        add_property(pawn_class, "Controller", "ObjectProperty", 0x2C0, 8, controller_class);
        put<void*>(pawn, 0x2C0, controller);
        put<void*>(controller, 0, fake_vtable());
        auto fn = [&](const char* n, std::uint8_t* owner, std::uint32_t flags, std::uint16_t size, std::uint16_t ret) {
            std::uint8_t* f = object(n, function_class, owner, 0xE0);
            put<std::uint32_t>(f, 0xB0, flags);
            put<std::uint16_t>(f, 0xB6, size);
            put<std::uint16_t>(f, 0xB8, ret);
            return f;
        };
        auto param = [&](std::uint8_t* f, const char* n, const char* type, std::int32_t at, std::int32_t size, std::uint64_t flags,
                         void* extra = nullptr) { put<std::uint64_t>(add_property(f, n, type, at, size, extra), 0x38, flags); };
        std::uint8_t* quat_struct = object("Quat", script_struct, g_package, 0x100);
        put<std::int32_t>(quat_struct, kSize, 16);
        add_property(quat_struct, "X", "FloatProperty", 0x0, 4);
        add_property(quat_struct, "Y", "FloatProperty", 0x4, 4);
        add_property(quat_struct, "Z", "FloatProperty", 0x8, 4);
        add_property(quat_struct, "W", "FloatProperty", 0xC, 4);
        std::uint8_t* transform_struct = object("Transform", script_struct, g_package, 0x100);
        put<std::int32_t>(transform_struct, kSize, 0x30);
        add_property(transform_struct, "Rotation", "StructProperty", 0x00, 16, quat_struct);
        add_property(transform_struct, "Translation", "StructProperty", 0x10, 12, vector_struct);
        add_property(transform_struct, "Scale3D", "StructProperty", 0x20, 12, vector_struct);
        std::uint8_t* rotator_struct = object("Rotator", script_struct, g_package, 0x100);
        put<std::int32_t>(rotator_struct, kSize, 12);
        add_property(rotator_struct, "Pitch", "FloatProperty", 0x0, 4);
        add_property(rotator_struct, "Yaw", "FloatProperty", 0x4, 4);
        add_property(rotator_struct, "Roll", "FloatProperty", 0x8, 4);
        // The free camera: a plain CameraActor, and where the player looks (ControlRotation).
        g_plain_camera_class = make_class("CameraActor", actor, 0x500);
        // Its CameraComponent: FieldOfView and PostProcessSettings (depth of field flags and values).
        std::uint8_t* post_process = object("PostProcessSettings", script_struct, g_package, 0x100);
        put<std::int32_t>(post_process, kSize, 0x20);
        std::uint8_t* focal_flag = add_property(post_process, "bOverride_DepthOfFieldFocalDistance", "BoolProperty", 0x00, 1);
        put<std::uint8_t>(focal_flag, kExtra + 1, 0);
        put<std::uint8_t>(focal_flag, kExtra + 2, 1);
        std::uint8_t* fstop_flag = add_property(post_process, "bOverride_DepthOfFieldFstop", "BoolProperty", 0x00, 1);
        put<std::uint8_t>(fstop_flag, kExtra + 1, 0);
        put<std::uint8_t>(fstop_flag, kExtra + 2, 2);
        add_property(post_process, "DepthOfFieldFocalDistance", "FloatProperty", 0x10, 4);
        add_property(post_process, "DepthOfFieldFstop", "FloatProperty", 0x14, 4);
        g_lens_component_class = make_class("CameraComponent", scene_component, 0x400);
        add_property(g_lens_component_class, "FieldOfView", "FloatProperty", 0x200, 4);
        add_property(g_lens_component_class, "PostProcessBlendWeight", "FloatProperty", 0x2F0, 4);
        add_property(g_lens_component_class, "PostProcessSettings", "StructProperty", 0x300, 0x20, post_process);
        add_property(g_plain_camera_class, "CameraComponent", "ObjectProperty", 0x2B0, 8, g_lens_component_class);
        add_property(controller_class, "ControlRotation", "StructProperty", 0x520, 12, rotator_struct);
        put<float>(controller, 0x520, -10.0f);
        put<float>(controller, 0x524, 45.0f);
        g_begin_spawn = fn("BeginDeferredActorSpawnFromClass", statics, 0x04422401, 0x58, 0x50);
        param(g_begin_spawn, "WorldContextObject", "ObjectProperty", 0x00, 8, 0x80, object_class);
        param(g_begin_spawn, "ActorClass", "ClassProperty", 0x08, 8, 0x80, g_class_class);
        param(g_begin_spawn, "SpawnTransform", "StructProperty", 0x10, 0x30, 0x8000182, transform_struct);
        param(g_begin_spawn, "CollisionHandlingOverride", "ByteProperty", 0x40, 1, 0x80);
        param(g_begin_spawn, "Owner", "ObjectProperty", 0x48, 8, 0x80, actor);
        param(g_begin_spawn, "ReturnValue", "ObjectProperty", 0x50, 8, 0x580, actor);
        g_finish_spawn = fn("FinishSpawningActor", statics, 0x04422401, 0x48, 0x40);
        param(g_finish_spawn, "Actor", "ObjectProperty", 0x00, 8, 0x80, actor);
        param(g_finish_spawn, "SpawnTransform", "StructProperty", 0x08, 0x30, 0x8000182, transform_struct);
        param(g_finish_spawn, "ReturnValue", "ObjectProperty", 0x40, 8, 0x580, actor);
        put<void*>(statics, kChildProperties - 8, g_begin_spawn);
        put<void*>(g_begin_spawn, 0x28, g_finish_spawn);
        g_view_target = fn("SetViewTargetWithBlend", controller_class, 0x04020400, 0x18, 0xFFFF);
        param(g_view_target, "NewViewTarget", "ObjectProperty", 0x00, 8, 0x80, actor);
        param(g_view_target, "BlendTime", "FloatProperty", 0x08, 4, 0x80);
        put<void*>(controller_class, kChildProperties - 8, g_view_target);
        g_set_loc_rot = fn("K2_SetActorLocationAndRotation", actor, 0x04C20400, 0x64, 0x61);
        param(g_set_loc_rot, "NewLocation", "StructProperty", 0x00, 12, 0x80, vector_struct);
        param(g_set_loc_rot, "NewRotation", "StructProperty", 0x0C, 12, 0x80, rotator_struct);
        boolParam(g_set_loc_rot, "bSweep", 0x18, 0x80);
        param(g_set_loc_rot, "SweepHitResult", "StructProperty", 0x20, 0x40, 0x180, hit_struct);
        boolParam(g_set_loc_rot, "bTeleport", 0x60, 0x80);
        boolParam(g_set_loc_rot, "ReturnValue", 0x61, 0x580);
        g_destroy = fn("K2_DestroyActor", actor, 0x04020400, 0, 0xFFFF);
        put<void*>(g_set_collision, 0x28, g_set_loc_rot);
        put<void*>(g_set_loc_rot, 0x28, g_destroy);
        g_capture_scene = fn("CaptureScene", g_camera_component_class, 0x04020400, 0, 0xFFFF);
        put<void*>(g_camera_component_class, kChildProperties - 8, g_capture_scene);
        g_hide_component = fn("HideComponent", g_camera_component_class, 0x04020400, 8, 0xFFFF);
        param(g_hide_component, "InComponent", "ObjectProperty", 0x00, 8, 0x80, scene_component);
        g_clear_hidden = fn("ClearHiddenComponents", g_camera_component_class, 0x04020400, 0, 0xFFFF);
        put<void*>(g_capture_scene, 0x28, g_hide_component);
        put<void*>(g_hide_component, 0x28, g_clear_hidden);
        // A smoke effect in the level.
        std::uint8_t* niagara_class = make_class("NiagaraComponent", scene_component, 0x200);
        std::uint8_t* smoke_actor = object("Smoke_1", make_class("NiagaraActor", actor, 0x2A0), level, 0x2A0);
        put<void*>(object("NiagaraComponent0", niagara_class, smoke_actor, 0x200), 0, fake_vtable());
        std::uint8_t* rendering = make_class("KismetRenderingLibrary", object_class, 0x28);
        put<void*>(object("Default__KismetRenderingLibrary", rendering, g_package, 0x40), 0, fake_vtable());
        g_create_target = fn("CreateRenderTarget2D", rendering, 0x04422401, 0x30, 0x28);
        param(g_create_target, "WorldContextObject", "ObjectProperty", 0x00, 8, 0x80, object_class);
        param(g_create_target, "Width", "IntProperty", 0x08, 4, 0x80);
        param(g_create_target, "Height", "IntProperty", 0x0C, 4, 0x80);
        param(g_create_target, "Format", "ByteProperty", 0x10, 1, 0x80);
        param(g_create_target, "ClearColor", "StructProperty", 0x14, 16, 0x80, color_struct);
        boolParam(g_create_target, "bAutoGenerateMipMaps", 0x24, 0x80);
        param(g_create_target, "ReturnValue", "ObjectProperty", 0x28, 8, 0x580, g_target_class);
        g_export_target = fn("ExportRenderTarget", rendering, 0x04422401, 0x30, 0xFFFF);
        param(g_export_target, "WorldContextObject", "ObjectProperty", 0x00, 8, 0x80, object_class);
        param(g_export_target, "TextureRenderTarget", "ObjectProperty", 0x08, 8, 0x80, g_target_class);
        param(g_export_target, "FilePath", "StrProperty", 0x10, 16, 0x80);
        param(g_export_target, "Filename", "StrProperty", 0x20, 16, 0x80);
        g_release_target = fn("ReleaseRenderTarget2D", rendering, 0x04422401, 0x08, 0xFFFF);
        param(g_release_target, "TextureRenderTarget", "ObjectProperty", 0x00, 8, 0x80, g_target_class);
        put<void*>(rendering, kChildProperties - 8, g_create_target);
        put<void*>(g_create_target, 0x28, g_export_target);
        put<void*>(g_export_target, 0x28, g_release_target);
    }
#endif

    g_fake_gworld = world;

    g_fake.pawn = pawn;
    g_fake.health = reinterpret_cast<float*>(pawn + 0x400);
    g_fake.world = world;
    g_fake.name_pool = &g_fake_name_pool;
    g_fake.object_array = &g_fake_object_array;
    g_fake.gworld = &g_fake_gworld;
    return g_fake;
}

// The fake game's Direct3D 11 drawing (see g_device): its own thread, as an engine's rendering thread.
void start_fake_d3d11(bool two_devices) {
    g_twoDevices = two_devices;
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"MMODTestTargetD3D";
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
        ID3D11Device* presenting = nullptr;
        ID3D11DeviceContext* presentingContext = nullptr;
        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd,
                                                 &chain, &presenting, nullptr, &presentingContext))) {
            return 1;
        }
        if (g_twoDevices) {
            ID3D11Device* drawing = nullptr;
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &drawing,
                                         nullptr, &context))) {
                return 1;
            }
            g_device = drawing;
        } else {
            g_device = presenting;
            context = presentingContext;
        }
        for (;;) {
            if (const std::uint64_t size = g_targetWanted.exchange(0)) {
                if (ID3D11Texture2D* texture = make_target11(static_cast<UINT>(size >> 32), static_cast<UINT>(size & 0xFFFFFFFF))) {
                    if (auto* old = g_drawTarget.exchange(texture)) old->Release();
                }
            }
            if (g_drawWanted.exchange(false)) {
                if (ID3D11Texture2D* target = g_drawTarget.load()) {
                    ID3D11RenderTargetView* view = nullptr;
                    if (SUCCEEDED(g_device->CreateRenderTargetView(target, nullptr, &view))) {
                        const float colour[4] = {32 / 255.0f, 160 / 255.0f, 96 / 255.0f, 1.0f};  // the "picture"
                        context->ClearRenderTargetView(view, colour);
                        view->Release();
                    }
                }
            }
            chain->Present(0, 0);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            Sleep(16);
        }
    }, nullptr, 0, nullptr);
}

// The fake game's Direct3D 12 drawing (see g_device12): a queue, a flip-model swap chain, and a
// command list that clears the target in the test colour when the camera draws (moving it to a
// render target and back to shader-readable, as an engine does). With the debug layer when the
// computer has it (Windows' Graphics Tools): a mistake in MMOD's copy then stops the fake game.
void start_fake_d3d12() {
    CreateThread(nullptr, 0, [](void*) -> DWORD {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"MMODTestTargetD3D12";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, -32000, -32000, 16,
                                      16, nullptr, nullptr, wc.hInstance, nullptr);
        ID3D12Debug* debug = nullptr;
        const bool debugging = SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
        if (debugging) {
            debug->EnableDebugLayer();
            debug->Release();
        }
        IDXGIFactory4* factory = nullptr;
        IDXGIAdapter* warp = nullptr;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
            FAILED(D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_device12)))) {
            return 1;
        }
        if (debugging && !std::getenv("MMOD_FAKE_NO_BREAK")) {
            ID3D12InfoQueue* info = nullptr;
            if (SUCCEEDED(g_device12->QueryInterface(IID_PPV_ARGS(&info)))) {
                info->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
                info->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
                info->Release();
            }
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ID3D12CommandQueue* queue = nullptr;
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        ID3D12Fence* fence = nullptr;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        if (FAILED(g_device12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
            FAILED(g_device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(g_device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list))) ||
            FAILED(g_device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
            FAILED(g_device12->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_rtvHeap)))) {
            return 1;
        }
        list->Close();
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = 16;
        sd.Height = 16;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1* chain = nullptr;
        if (FAILED(factory->CreateSwapChainForHwnd(queue, window, &sd, nullptr, nullptr, &chain))) return 1;
        UINT64 value = 0;
        for (;;) {
            ID3D12Resource* target = g_drawTarget12.load();
            if (g_drawWanted.exchange(false) && target) {
                allocator->Reset();
                list->Reset(allocator, nullptr);
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = target;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                list->ResourceBarrier(1, &b);
                const float colour[4] = {32 / 255.0f, 160 / 255.0f, 96 / 255.0f, 1.0f};  // the "picture"
                list->ClearRenderTargetView(g_rtvHeap->GetCPUDescriptorHandleForHeapStart(), colour, 0, nullptr);
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                list->ResourceBarrier(1, &b);
                list->Close();
                ID3D12CommandList* lists[] = {list};
                queue->ExecuteCommandLists(1, lists);
            }
            chain->Present(0, 0);
            // One frame in flight at most (the allocator is used again next frame).
            queue->Signal(fence, ++value);
            while (fence->GetCompletedValue() < value) Sleep(1);
            if (g_device12->GetDeviceRemovedReason() != S_OK) std::exit(3);  // the graphics device was lost
            if (const char* log = std::getenv("MMOD_FAKE_D3D12_LOG")) {  // (the debug layer's messages, for a person)
                ID3D12InfoQueue* info = nullptr;
                if (debugging && SUCCEEDED(g_device12->QueryInterface(IID_PPV_ARGS(&info)))) {
                    for (UINT64 m = 0; m < info->GetNumStoredMessages(); ++m) {
                        SIZE_T size = 0;
                        info->GetMessage(m, nullptr, &size);
                        std::string bytes(size, '\0');
                        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
                        if (SUCCEEDED(info->GetMessage(m, message, &size))) {
                            if (FILE* f = std::fopen(log, "a")) {
                                std::fprintf(f, "%d %s\n", static_cast<int>(message->Severity), message->pDescription);
                                std::fclose(f);
                            }
                        }
                    }
                    info->ClearStoredMessages();
                    info->Release();
                }
            }
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            Sleep(16);
        }
    }, nullptr, 0, nullptr);
}
