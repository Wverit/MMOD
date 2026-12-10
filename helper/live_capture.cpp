// See live_capture.hpp.

#include "live_capture.hpp"

#include <windows.h>

#include <algorithm>
#include <vector>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#if defined(_WIN64)
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>
#endif

namespace live_capture {
namespace {

#if defined(_WIN64)

}  // namespace
namespace slots {  // live_capture_slots.cpp
int deviceCreateRenderTargetView();
int listResourceBarrier();
int list7Barrier();
int queueExecuteCommandLists();
}  // namespace slots
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* self, UINT sync, UINT flags);
using CreateTexture2DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device* self, const D3D11_TEXTURE2D_DESC* desc,
                                                      const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** out);
constexpr int kPresentSlot = 8;           // IDXGISwapChain::Present
constexpr int kCreateTexture2DSlot = 5;   // ID3D11Device::CreateTexture2D

std::mutex g_lock;  // start and stop
std::atomic<int> g_inside{0};  // game threads inside a hook right now
std::atomic<bool> g_active{false};

void** g_presentSlot = nullptr;
// CreateTexture2D is watched in every device class seen: the one our probe device has and the
// game's own (an overlay may wrap the game's device in another class).
struct CreateHook {
    void** slot = nullptr;
    void* original = nullptr;
};
CreateHook g_createHooks[4];
std::atomic<int> g_createHookCount{0};
std::atomic<bool> g_gameDeviceSeen{false};
PresentFn g_present = nullptr;


std::atomic<UINT> g_width{0}, g_height{0};
std::mutex g_textureLock;  // the texture, the staging copies and the shared memory
ID3D11Texture2D* g_texture = nullptr;  // the render target (a reference held)
ID3D11Texture2D* g_staging[2] = {};
bool g_pending[2] = {};
int g_next = 0;
// The pictures MMOD asks for: copied once the game has drawn two more frames (the camera's drawing
// is done by then), each copy marked with the drawing it shows.
std::atomic<std::uint32_t> g_want{0};
std::atomic<std::uint64_t> g_wantAfter{0};
std::uint32_t g_copiedWant = 0;   // the last want copied
std::uint32_t g_stagingWant[2] = {};
std::uint64_t g_stagingFrame[2] = {};  // the frame each copy was made in: read two frames later
std::uint32_t g_writtenWant = 0;  // the last one in shared memory
int g_retries = 0;                // copies of the wanted picture that came out still black
std::atomic<bool> g_isD3D11{false};
// What happened, for "live status": presents seen, copies made, reads that waited for the card, failures.
std::atomic<std::uint64_t> g_presents{0}, g_copies{0}, g_busy{0}, g_failed{0};
std::atomic<long> g_lastError{0};
std::atomic<bool> g_faulted{false};
std::atomic<std::uint64_t> g_creates{0};
std::atomic<UINT> g_lastW{0}, g_lastH{0}, g_lastBind{0}, g_lastFormat{0};
// What was found and where (for "live status"): the target's format, binding, other flags and mip
// levels, the device's creation flags, and the threads that made the target and present frames.
std::atomic<UINT> g_foundFormat{0}, g_foundBind{0}, g_foundMisc{0}, g_foundMips{0}, g_deviceFlags{0};
std::atomic<DWORD> g_foundThread{0}, g_presentThread{0};
// Whether the target and its staging copies are the presenting device's (-1: not checked yet). A
// copy between two devices' textures can take the graphics device down: never made.
std::atomic<int> g_sameDevice{-1};
std::atomic<long> g_removedReason{0};
// For "live status": the two devices (as pointers, and whether they're one object underneath) and
// the adapters they're on.
std::atomic<std::uint64_t> g_textureDevice{0}, g_chainDevice{0};
std::atomic<int> g_sameObject{-1};
std::atomic<long> g_textureAdapter{0}, g_chainAdapter{0};

long adapterOf(ID3D11Device* device) {
    long id = 0;
    IDXGIDevice* dxgi = nullptr;
    if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) && dxgi) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgi->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC d{};
            if (SUCCEEDED(adapter->GetDesc(&d))) id = static_cast<long>(d.AdapterLuid.LowPart);
            adapter->Release();
        }
        dxgi->Release();
    }
    return id;
}  // GetDeviceRemovedReason, once a read finds the device gone

HANDLE g_mapping = nullptr;
Header* g_header = nullptr;
std::uint8_t* g_pixels = nullptr;
std::atomic<std::uint64_t> g_frames{0};
wchar_t g_mappingName[64];

bool writeSlot(void** slot, void* value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    InterlockedExchangePointer(slot, value);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    return true;
}

void releaseCopies() {
    for (int i = 0; i < 2; ++i) {
        if (g_staging[i]) g_staging[i]->Release();
        g_staging[i] = nullptr;
        g_pending[i] = false;
    }
}

HRESULT STDMETHODCALLTYPE createTexture2DHook(ID3D11Device* self, const D3D11_TEXTURE2D_DESC* desc,
                                              const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** out);
std::mutex& g_lock2() {
    static std::mutex m;  // the hook table
    return m;
}

thread_local bool t_ours = false;  // this thread is making our own staging texture: not the game's

struct Inside {
    Inside() { ++g_inside; }
    ~Inside() { --g_inside; }
};

// The picture: copied after the frame's drawing, read a frame or more later (never waiting).
// The game's own device, from its swap chain: its class's CreateTexture2D watched too.
void watchGameDevice(IDXGISwapChain* chain) {
    ID3D11Device* device = nullptr;
    if (FAILED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) || !device) return;
    void** slot = *reinterpret_cast<void***>(device) + kCreateTexture2DSlot;
    device->Release();
    std::lock_guard hold(g_lock2());
    for (int i = 0; i < g_createHookCount; ++i) {
        if (g_createHooks[i].slot == slot) {  // (known from an earlier start: watched again)
            if (*slot != reinterpret_cast<void*>(&createTexture2DHook)) writeSlot(slot, reinterpret_cast<void*>(&createTexture2DHook));
            g_gameDeviceSeen = true;
            return;
        }
    }
    const int n = g_createHookCount;
    if (n >= 4 || *slot == reinterpret_cast<void*>(&createTexture2DHook)) {
        g_gameDeviceSeen = true;
        return;
    }
    g_createHooks[n].slot = slot;
    g_createHooks[n].original = *slot;
    g_createHookCount = n + 1;
    writeSlot(slot, reinterpret_cast<void*>(&createTexture2DHook));
    g_gameDeviceSeen = true;
}

// Direct3D 12. The render target is found when the game makes a view to draw into it
// (CreateRenderTargetView); the game's command lists are watched for the state it leaves the
// target in (their ResourceBarrier), because a copy must move it from exactly that state and back.
// The copy goes on the game's own queue (the one its swap chain presents from), after its frame,
// into a buffer the processor can read; a fence says when the graphics card is done with it.
using CreateRtvFn = void(STDMETHODCALLTYPE*)(ID3D12Device* self, ID3D12Resource* resource,
                                            const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle);
using ResourceBarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList* self, UINT count,
                                                   const D3D12_RESOURCE_BARRIER* barriers);
using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue* self, UINT count, ID3D12CommandList* const* lists);
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7* self, UINT32 count, const D3D12_BARRIER_GROUP* groups);

CreateHook g_rtvHook, g_barrierHook, g_barrier7Hook, g_executeHook;
std::atomic<ID3D12Resource*> g_texture12{nullptr};  // the render target (a reference held; set under g_textureLock)
std::atomic<int> g_state12{-1};                    // the state the game last moved it to (-1: not seen yet)
std::atomic<std::uint64_t> g_onTarget{0};          // the game's barriers on it
std::atomic<std::uint64_t> g_enhanced{0}, g_enhancedOnTarget{0};  // the newer kind (Barrier): its state can't be followed
std::atomic<bool> g_isD3D12{false};
bool g_watchOnly = false;  // "live start ... watch": everything but the copying
ID3D12Device* g_device12 = nullptr;
ID3D12CommandQueue* g_queue12 = nullptr;  // the game's (see executeHook)
ID3D12Fence* g_fence12 = nullptr;
UINT64 g_fenceValue = 0;
ID3D12CommandAllocator* g_allocator12[2] = {};
ID3D12GraphicsCommandList* g_list12[2] = {};
ID3D12Resource* g_readback12[2] = {};
UINT64 g_readbackFence[2] = {};
D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_footprint{};
UINT64 g_readbackBytes = 0;  // (the last row isn't padded to the row pitch)

void STDMETHODCALLTYPE createRtvHook(ID3D12Device* self, ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                                     D3D12_CPU_DESCRIPTOR_HANDLE handle) {
    Inside inside;
    reinterpret_cast<CreateRtvFn>(g_rtvHook.original)(self, resource, desc, handle);
    if (t_ours || !g_active || !resource || g_texture12.load(std::memory_order_relaxed)) return;
    const D3D12_RESOURCE_DESC d = resource->GetDesc();
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.Width != g_width || d.Height != g_height ||
        d.DepthOrArraySize != 1 || d.MipLevels != 1 || d.SampleDesc.Count != 1) {
        return;
    }
    g_lastFormat = d.Format;
    // Four bytes a pixel, red, green, blue and alpha (in either order), as the map reads them.
    switch (d.Format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        break;
    default:
        return;
    }
    ++g_creates;
    std::lock_guard hold(g_textureLock);
    if (g_texture12 || !g_device12) return;
    ID3D12Device* owner = nullptr;
    if (FAILED(resource->GetDevice(IID_PPV_ARGS(&owner))) || !owner) return;
    owner->Release();
    if (owner != g_device12) return;  // (another device's: an overlay's, say)
    // The buffers it's read through, made now (making them at the first picture is a hitch).
    UINT64 total = 0;
    g_device12->GetCopyableFootprints(&d, 0, 1, 0, &g_footprint, nullptr, nullptr, &total);
    g_readbackBytes = total;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    t_ours = true;
    for (auto& readback : g_readback12) {
        if (!readback &&
            FAILED(g_device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(&readback)))) {
            ++g_failed;
        }
    }
    t_ours = false;
    g_state12 = -1;
    resource->AddRef();
    g_texture12 = resource;
}

// The states the game's command lists move the target to, taken as each list is handed to a queue
// (the order the graphics card runs them in), not as it's recorded (lists are recorded ahead, on
// many threads). Only whole barriers on the whole texture (its one picture): the first half of a
// split barrier isn't a state it's left in.
struct ListState {
    ID3D12CommandList* list = nullptr;  // (only compared)
    int state = -1;
};
std::mutex g_listStatesLock;
ListState g_listStates[16];
int g_listStateNext = 0;

void STDMETHODCALLTYPE resourceBarrierHook(ID3D12GraphicsCommandList* self, UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
    Inside inside;
    if (ID3D12Resource* target = g_texture12.load(std::memory_order_relaxed); target && !t_ours && barriers) {
        for (UINT i = 0; i < count; ++i) {
            const auto& b = barriers[i];
            if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || b.Transition.pResource != target ||
                (b.Flags & D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) ||
                (b.Transition.Subresource != 0 && b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) {
                continue;
            }
            ++g_onTarget;
            std::lock_guard hold(g_listStatesLock);
            int slot = -1;
            for (int k = 0; k < 16 && slot < 0; ++k) slot = g_listStates[k].list == self ? k : -1;
            if (slot < 0) slot = g_listStateNext++ % 16;
            g_listStates[slot] = {self, static_cast<int>(b.Transition.StateAfter)};
        }
    }
    reinterpret_cast<ResourceBarrierFn>(g_barrierHook.original)(self, count, barriers);
}

void STDMETHODCALLTYPE barrier7Hook(ID3D12GraphicsCommandList7* self, UINT32 count, const D3D12_BARRIER_GROUP* groups) {
    Inside inside;
    ++g_enhanced;
    if (ID3D12Resource* target = g_texture12.load(std::memory_order_relaxed); target && groups) {
        for (UINT32 g = 0; g < count; ++g) {
            if (groups[g].Type != D3D12_BARRIER_TYPE_TEXTURE || !groups[g].pTextureBarriers) continue;
            for (UINT32 i = 0; i < groups[g].NumBarriers; ++i) {
                if (groups[g].pTextureBarriers[i].pResource == target) ++g_enhancedOnTarget;
            }
        }
    }
    reinterpret_cast<BarrierFn>(g_barrier7Hook.original)(self, count, groups);
}

// (The original is kept after the hook is taken out: see unhook.)
void hookSlot(CreateHook& hook, void** slot, void* ours) {
    if (*slot == ours) return;
    if (hook.slot != slot) {
        if (hook.slot) return;  // (one class per hook)
        hook.original = *slot;
        hook.slot = slot;
    }
    writeSlot(slot, ours);
}

// The game's queues: the swap chain doesn't say which one it presents from, so the copies go on the
// game's busiest drawing (direct) queue, the one its frames are drawn on.
struct QueueSeen {
    ID3D12CommandQueue* queue = nullptr;  // (not held: only compared, and held once chosen)
    std::uint64_t submits = 0;
};
std::mutex g_queuesLock;
QueueSeen g_queues[8];
int g_queueCount = 0;

void STDMETHODCALLTYPE executeHook(ID3D12CommandQueue* self, UINT count, ID3D12CommandList* const* lists) {
    Inside inside;
    if (!t_ours && g_active) {
        if (g_texture12.load(std::memory_order_relaxed) && lists) {
            std::lock_guard hold(g_listStatesLock);
            for (UINT n = 0; n < count; ++n) {
                for (auto& entry : g_listStates) {
                    if (entry.list && entry.list == lists[n]) {
                        g_state12 = entry.state;
                        entry = {};
                    }
                }
            }
        }
        std::lock_guard hold(g_queuesLock);
        int i = 0;
        while (i < g_queueCount && g_queues[i].queue != self) ++i;
        if (i == g_queueCount && i < 8 && self->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            // Only the game's device's queues (an overlay may draw with a device of its own).
            ID3D12Device* owner = nullptr;
            if (SUCCEEDED(self->GetDevice(IID_PPV_ARGS(&owner))) && owner) {
                owner->Release();
                if (owner == g_device12) {
                    self->AddRef();  // (held until stop: a queue the game lets go can't come back as another)
                    g_queues[g_queueCount++].queue = self;
                }
            }
        }
        if (i < g_queueCount) ++g_queues[i].submits;
    }
    reinterpret_cast<ExecuteFn>(g_executeHook.original)(self, count, lists);
}

// The game's device, from its swap chain: what it draws with watched, and the objects the copies
// are made with. Under g_textureLock.
void watchGameDevice12(ID3D12Device* device) {
    g_gameDeviceSeen = true;
    device->AddRef();
    t_ours = true;
    bool ok = SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence12)));
    for (int i = 0; ok && i < 2; ++i) {
        ok = SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_allocator12[i]))) &&
             SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_allocator12[i], nullptr,
                                                 IID_PPV_ARGS(&g_list12[i])));
        if (ok) g_list12[i]->Close();
    }
    t_ours = false;
    if (!ok) {
        ++g_failed;
        device->Release();
        return;
    }
    g_device12 = device;
    g_fenceValue = 0;
    {
        std::lock_guard hold(g_queuesLock);
        g_queueCount = 0;
    }
    {
        std::lock_guard hold(g_listStatesLock);
        for (auto& entry : g_listStates) entry = {};
    }
    // The queues' class, from one of our own (made and let go).
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* probe = nullptr;
    if (SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&probe))) && probe) {
        hookSlot(g_executeHook, *reinterpret_cast<void***>(probe) + slots::queueExecuteCommandLists(),
                 reinterpret_cast<void*>(&executeHook));
        probe->Release();
    }
    // The device's and the command lists' classes (the game's lists are the same class as ours).
    hookSlot(g_rtvHook, *reinterpret_cast<void***>(device) + slots::deviceCreateRenderTargetView(),
             reinterpret_cast<void*>(&createRtvHook));
    hookSlot(g_barrierHook, *reinterpret_cast<void***>(g_list12[0]) + slots::listResourceBarrier(),
             reinterpret_cast<void*>(&resourceBarrierHook));
    ID3D12GraphicsCommandList7* list7 = nullptr;
    if (SUCCEEDED(g_list12[0]->QueryInterface(IID_PPV_ARGS(&list7))) && list7) {
        hookSlot(g_barrier7Hook, *reinterpret_cast<void***>(list7) + slots::list7Barrier(), reinterpret_cast<void*>(&barrier7Hook));
        list7->Release();
    }
}

// One copy, on the game's queue: the target from the state the game left it in to a copy source,
// into the buffer, and back.
bool copy12(int i) {
    auto* target = g_texture12.load();
    const int state = g_state12;
    if (!target || state < 0 || !g_readback12[i] || g_enhancedOnTarget) return false;
    if (FAILED(g_allocator12[i]->Reset()) || FAILED(g_list12[i]->Reset(g_allocator12[i], nullptr))) {
        ++g_failed;
        return false;
    }
    const auto before = static_cast<D3D12_RESOURCE_STATES>(state);
    const bool move = !(before & D3D12_RESOURCE_STATE_COPY_SOURCE);  // (a read state that already allows copying)
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = target;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    t_ours = true;
    if (move) {
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        g_list12[i]->ResourceBarrier(1, &barrier);
    }
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = g_readback12[i];
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = g_footprint;
    from.pResource = target;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = 0;
    g_list12[i]->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    if (move) {
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barrier.Transition.StateAfter = before;
        g_list12[i]->ResourceBarrier(1, &barrier);
    }
    t_ours = false;
    if (FAILED(g_list12[i]->Close())) {
        ++g_failed;
        return false;
    }
    ID3D12CommandList* lists[] = {g_list12[i]};
    g_queue12->ExecuteCommandLists(1, lists);
    g_queue12->Signal(g_fence12, ++g_fenceValue);
    g_readbackFence[i] = g_fenceValue;
    return true;
}

void copyOut12(IDXGISwapChain* chain) {
    ID3D12Device* device = nullptr;
    if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device))) || !device) return;
    g_isD3D12 = true;
    std::lock_guard hold(g_textureLock);
    if (!g_device12 && !g_gameDeviceSeen) watchGameDevice12(device);
    const bool same = device == g_device12;
    device->Release();
    if (!same || !g_texture12 || !g_header || !g_fence12) return;
    if (!g_queue12) {
        std::lock_guard hold2(g_queuesLock);
        const QueueSeen* busiest = nullptr;
        for (int i = 0; i < g_queueCount; ++i) {
            if (!busiest || g_queues[i].submits > busiest->submits) busiest = &g_queues[i];
        }
        if (!busiest) return;  // (no drawing seen yet)
        g_queue12 = busiest->queue;
        g_queue12->AddRef();
    }
    const UINT64 done = g_fence12->GetCompletedValue();
    const UINT w = g_header->width, h = g_header->height;
    const UINT pitch = g_footprint.Footprint.RowPitch;
    // Earlier copies the graphics card has finished: into shared memory.
    for (int i = 0; i < 2; ++i) {
        if (!g_pending[i]) continue;
        if (done < g_readbackFence[i]) {
            ++g_busy;
            continue;
        }
        g_pending[i] = false;
        void* data = nullptr;
        const D3D12_RANGE everything{0, static_cast<SIZE_T>(g_readbackBytes)};
        if (const HRESULT hr = g_readback12[i]->Map(0, &everything, &data); FAILED(hr) || !data) {
            ++g_failed;
            g_lastError = hr;
            continue;
        }
        const auto* pixels = static_cast<const std::uint8_t*>(data) + g_footprint.Offset;
        const D3D12_RANGE nothing{0, 0};
        if (g_footprint.Footprint.Width == w && g_footprint.Footprint.Height == h && pitch >= w * 4 && g_stagingWant[i] > g_writtenWant &&
            g_stagingWant[i] == g_want && g_retries < 8) {
            bool drawn = false;
            for (UINT y = 0; y < h && !drawn; y += 7) {
                const auto* row = pixels + static_cast<std::size_t>(y) * pitch;
                for (UINT x = 0; x < w && !drawn; x += 13) drawn = row[x * 4] || row[x * 4 + 1] || row[x * 4 + 2];
            }
            if (!drawn) {  // not drawn yet: copied again a frame later, a few times
                ++g_retries;
                g_copiedWant = g_stagingWant[i] - 1;
                g_readback12[i]->Unmap(0, &nothing);
                continue;
            }
        }
        if (g_footprint.Footprint.Width == w && g_footprint.Footprint.Height == h && pitch >= w * 4 &&
            g_stagingWant[i] > g_writtenWant) {
            g_writtenWant = g_stagingWant[i];
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_header->sequence));  // odd: writing
            for (UINT y = 0; y < h; ++y) {
                std::memcpy(g_pixels + static_cast<std::size_t>(y) * w * 4, pixels + static_cast<std::size_t>(y) * pitch, w * 4);
            }
            g_header->format = g_footprint.Footprint.Format;
            g_header->drawing = g_stagingWant[i];
            g_header->frames = ++g_frames;
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_header->sequence));  // even: whole
        }
        g_readback12[i]->Unmap(0, &nothing);
    }
    // A new copy when MMOD has asked for one and the game has drawn it.
    const std::uint32_t want = g_want;
    if (!g_watchOnly && want > g_copiedWant && g_presents >= g_wantAfter && !g_pending[g_next]) {
        const int i = g_next;
        if (copy12(i)) {
            ++g_copies;
            g_pending[i] = true;
            g_stagingWant[i] = want;
            g_copiedWant = want;
            g_next = 1 - i;
        }
    }
}

void release12() {
    {
        std::lock_guard hold(g_queuesLock);
        for (int i = 0; i < g_queueCount; ++i) g_queues[i].queue->Release();
        g_queueCount = 0;
    }
    // The graphics card finished with everything first (Direct3D 12 doesn't keep it alive itself).
    bool finished = !g_fence12 || g_fence12->GetCompletedValue() >= g_fenceValue;
    if (!finished) {
        if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
            if (SUCCEEDED(g_fence12->SetEventOnCompletion(g_fenceValue, event))) finished = WaitForSingleObject(event, 2000) == WAIT_OBJECT_0;
            CloseHandle(event);
        }
    }
    if (!finished) {
        // Still in use on the card (the game stalled): kept rather than freed under it, and new
        // ones made at the next start.
        for (int i = 0; i < 2; ++i) g_readback12[i] = nullptr, g_list12[i] = nullptr, g_allocator12[i] = nullptr;
        g_texture12 = nullptr;
        g_fence12 = nullptr;
    }
    for (int i = 0; i < 2; ++i) {
        if (g_readback12[i]) g_readback12[i]->Release();
        if (g_list12[i]) g_list12[i]->Release();
        if (g_allocator12[i]) g_allocator12[i]->Release();
        g_readback12[i] = nullptr;
        g_list12[i] = nullptr;
        g_allocator12[i] = nullptr;
        g_readbackFence[i] = 0;
    }
    if (auto* target = g_texture12.exchange(nullptr)) target->Release();
    if (g_fence12) g_fence12->Release();
    if (g_queue12) g_queue12->Release();
    if (g_device12) g_device12->Release();
    g_fence12 = nullptr;
    g_queue12 = nullptr;
    g_device12 = nullptr;
    g_fenceValue = 0;
    g_state12 = -1;
}

// The game's frame times (from one frame's end to the next), for "live times": the last 1024.
std::mutex g_timesLock;
float g_times[1024] = {};
int g_timeCount = 0, g_timeNext = 0;
LARGE_INTEGER g_lastPresent{};

void noteFrame() {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    std::lock_guard hold(g_timesLock);
    if (g_lastPresent.QuadPart) {
        g_times[g_timeNext] = static_cast<float>(double(now.QuadPart - g_lastPresent.QuadPart) * 1000.0 / double(freq.QuadPart));
        g_timeNext = (g_timeNext + 1) % 1024;
        if (g_timeCount < 1024) ++g_timeCount;
    }
    g_lastPresent = now;
}

// The game's own frames: those of the swap chain with the biggest picture (an overlay may present
// from swap chains of its own, often many times a frame).
IDXGISwapChain* g_mainChain = nullptr;
UINT g_mainArea = 0;

bool isMainChain(IDXGISwapChain* chain) {
    if (chain == g_mainChain) return true;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(chain->GetDesc(&desc))) return false;
    const UINT area = desc.BufferDesc.Width * desc.BufferDesc.Height;
    if (area <= g_mainArea) return false;
    g_mainChain = chain;  // a bigger one (the game's window, or after it was resized)
    g_mainArea = area;
    return true;
}

void copyOut(IDXGISwapChain* chain) {
    if (!isMainChain(chain)) return;
    ++g_presents;
    noteFrame();
    ID3D11Device* device = nullptr;
    if (FAILED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) || !device) {
        g_isD3D11 = false;
        copyOut12(chain);  // (a Direct3D 12 swap chain)
        return;
    }
    g_isD3D11 = true;
    g_presentThread = GetCurrentThreadId();
    if (!g_gameDeviceSeen) watchGameDevice(chain);
    std::lock_guard hold(g_textureLock);
    if (!g_texture || !g_header) {
        device->Release();
        return;
    }
    if (g_sameDevice < 0) {
        bool same = true;
        for (ID3D11Texture2D* texture : {g_texture, g_staging[0], g_staging[1]}) {
            if (!texture) continue;
            ID3D11Device* owner = nullptr;
            texture->GetDevice(&owner);
            same = same && owner == device;
            if (owner && texture == g_texture) {
                g_textureDevice = reinterpret_cast<std::uint64_t>(owner);
                g_chainDevice = reinterpret_cast<std::uint64_t>(device);
                IUnknown* a = nullptr;
                IUnknown* b = nullptr;
                owner->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&a));
                device->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&b));
                g_sameObject = a && a == b ? 1 : 0;
                if (a) a->Release();
                if (b) b->Release();
                g_textureAdapter = adapterOf(owner);
                g_chainAdapter = adapterOf(device);
            }
            if (owner) owner->Release();
        }
        g_sameDevice = same ? 1 : 0;
    }
    // Two devices (a game may draw its pictures with one and present with another): the copy is
    // made and read with the picture's own device, never across the two (that takes the graphics
    // device down), and only on the thread that made the picture (the game's rendering thread,
    // the one that uses that device).
    {
        ID3D11Device* owner = nullptr;
        g_texture->GetDevice(&owner);
        if (owner && owner != device) {
            device->Release();
            if (g_foundThread != GetCurrentThreadId()) {
                owner->Release();
                return;
            }
            device = owner;  // (released at the end, as the presenting one would have been)
        } else if (owner) {
            owner->Release();
        }
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    if (!context) {
        device->Release();
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    g_texture->GetDesc(&desc);
    // Earlier copies the graphics card has finished: into shared memory.
    for (int i = 0; i < 2; ++i) {
        if (!g_pending[i] || !g_staging[i]) continue;
        if (g_presents < g_stagingFrame[i] + 2) continue;  // asking sooner can make the driver wait for the card
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(g_staging[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
            ++g_busy;
            continue;
        }
        g_pending[i] = false;
        if (FAILED(hr)) {
            ++g_failed;
            g_lastError = hr;
            if (hr == DXGI_ERROR_DEVICE_REMOVED) g_removedReason = device->GetDeviceRemovedReason();
            continue;
        }
        const UINT w = g_header->width, h = g_header->height;
        // Still black (the target's clear colour: the game hasn't drawn into it yet)? Copied again
        // a frame later, a few times, rather than handed over.
        if (w == desc.Width && h == desc.Height && mapped.RowPitch >= w * 4 && g_stagingWant[i] > g_writtenWant && g_stagingWant[i] == g_want &&
            g_retries < 8) {
            bool drawn = false;
            for (UINT y = 0; y < h && !drawn; y += 7) {
                const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
                for (UINT x = 0; x < w && !drawn; x += 13) drawn = row[x * 4] || row[x * 4 + 1] || row[x * 4 + 2];
            }
            if (!drawn) {
                ++g_retries;
                g_copiedWant = g_stagingWant[i] - 1;  // again at the next frame
                context->Unmap(g_staging[i], 0);
                continue;
            }
        }
        if (w == desc.Width && h == desc.Height && mapped.RowPitch >= w * 4 && g_stagingWant[i] > g_writtenWant) {
            g_writtenWant = g_stagingWant[i];
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_header->sequence));  // odd: writing
            for (UINT y = 0; y < h; ++y) {
                std::memcpy(g_pixels + static_cast<std::size_t>(y) * w * 4, static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch, w * 4);
            }
            g_header->format = desc.Format;
            g_header->drawing = g_stagingWant[i];
            g_header->frames = ++g_frames;
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_header->sequence));  // even: whole
        }
        context->Unmap(g_staging[i], 0);
    }
    // A new copy when MMOD has asked for one and the game has drawn it.
    const std::uint32_t want = g_want;
    if (!g_watchOnly && want > g_copiedWant && g_presents >= g_wantAfter) {
        const int i = g_next;
        if (!g_pending[i]) {
            if (!g_staging[i]) {
                D3D11_TEXTURE2D_DESC s = desc;
                s.Usage = D3D11_USAGE_STAGING;
                s.BindFlags = 0;
                s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                s.MiscFlags = 0;
                s.MipLevels = 1;
                s.ArraySize = 1;
                t_ours = true;  // (the watched CreateTexture2D lets our own call through untouched)
                device->CreateTexture2D(&s, nullptr, &g_staging[i]);
                t_ours = false;
            }
            if (g_staging[i]) {
                context->CopySubresourceRegion(g_staging[i], 0, 0, 0, 0, g_texture, 0, nullptr);
                ++g_copies;
                g_pending[i] = true;
                g_stagingWant[i] = want;
                g_stagingFrame[i] = g_presents;
                g_copiedWant = want;
                g_next = 1 - i;
            }
        }
    }
    context->Release();
    device->Release();
}

// Never take the game down over the map's picture: a fault stops the copying instead.
std::atomic<double> g_copyMax{0};  // the longest copyOut (ms) since the last "times"

double nowMs() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}

void copyOutTimed(IDXGISwapChain* chain) {
    const double start = nowMs();
    copyOut(chain);
    const double took = nowMs() - start;
    if (took > g_copyMax) g_copyMax = took;
}

void copyOutGuarded(IDXGISwapChain* chain) {
    __try {
        copyOutTimed(chain);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_active = false;
        g_faulted = true;
    }
}

thread_local int t_presentDepth = 0;  // an overlay's Present calls the real one: one frame, not two

HRESULT STDMETHODCALLTYPE presentHook(IDXGISwapChain* self, UINT sync, UINT flags) {
    Inside inside;
    if (t_presentDepth == 0 && g_active) copyOutGuarded(self);
    ++t_presentDepth;
    const HRESULT hr = g_present(self, sync, flags);
    --t_presentDepth;
    return hr;
}

HRESULT STDMETHODCALLTYPE createTexture2DHook(ID3D11Device* self, const D3D11_TEXTURE2D_DESC* desc,
                                              const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** out) {
    Inside inside;
    // The original of this device's class.
    void** slot = *reinterpret_cast<void***>(self) + kCreateTexture2DSlot;
    auto original = reinterpret_cast<CreateTexture2DFn>(g_createHooks[0].original);
    for (int i = 0; i < g_createHookCount; ++i) {
        if (g_createHooks[i].slot == slot) original = reinterpret_cast<CreateTexture2DFn>(g_createHooks[i].original);
    }
    const HRESULT hr = original(self, desc, data, out);
    if (t_ours) return hr;
    ++g_creates;
    if (desc && (desc->BindFlags & D3D11_BIND_RENDER_TARGET)) {
        g_lastW = desc->Width;
        g_lastH = desc->Height;
        g_lastBind = desc->BindFlags;
        g_lastFormat = desc->Format;
    }
    if (SUCCEEDED(hr) && g_active && desc && out && *out && desc->Width == g_width && desc->Height == g_height &&
        (desc->BindFlags & D3D11_BIND_RENDER_TARGET) && desc->SampleDesc.Count == 1 && desc->ArraySize == 1) {
        std::lock_guard hold(g_textureLock);
        if (!g_texture) {
            g_texture = *out;
            g_texture->AddRef();
            g_foundFormat = desc->Format;
            g_foundBind = desc->BindFlags;
            g_foundMisc = desc->MiscFlags;
            g_foundMips = desc->MipLevels;
            g_deviceFlags = self->GetCreationFlags();
            g_foundThread = GetCurrentThreadId();
            // The copies it's read through, made now (making them at the first picture is a hitch).
            D3D11_TEXTURE2D_DESC s = *desc;
            s.Usage = D3D11_USAGE_STAGING;
            s.BindFlags = 0;
            s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            s.MiscFlags = 0;
            s.MipLevels = 1;
            s.ArraySize = 1;
            t_ours = true;
            for (auto& staging : g_staging) {
                if (!staging) self->CreateTexture2D(&s, nullptr, &staging);
            }
            t_ours = false;
        }
    }
    return hr;
}

// The vtables of this process's swap chains and devices: from a small one of our own, made the way
// the game made its own (through the same dxgi.dll and d3d11.dll, overlays included).
// Found once per game session: the probe device and swap chain aren't made again on each start
// (overlays such as a recorder watch every swap chain made in the game).
void** g_knownPresentSlot = nullptr;
void** g_knownCreateSlot = nullptr;

bool findSlots(std::string* error) {
    if (g_knownPresentSlot && g_knownCreateSlot) {
        g_presentSlot = g_knownPresentSlot;
        g_createHooks[0].slot = g_knownCreateSlot;
        return true;
    }
    // (A Direct3D 12 game may not have it loaded: its swap chains are the same class, from dxgi.dll.)
    HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
    if (!d3d11 && (GetModuleHandleW(L"d3d12.dll") || GetModuleHandleW(L"dxgi.dll"))) d3d11 = LoadLibraryW(L"d3d11.dll");
    if (!d3d11) {
        *error = "the game doesn't draw with Direct3D 11 or 12";
        return false;
    }
    auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain"));
    if (!create) {
        *error = "no D3D11CreateDeviceAndSwapChain";
        return false;
    }
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MMOD-LiveCaptureProbe";
    RegisterClassExW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) {
        *error = "couldn't make a window for the probe";
        return false;
    }
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 8;
    sd.BufferDesc.Height = 8;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = window;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* chain = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &chain, &device,
                        nullptr, &context);
    if (FAILED(hr)) {  // no graphics card (a virtual machine): the same classes, through WARP
        hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &chain, &device, nullptr,
                    &context);
    }
    bool ok = false;
    if (SUCCEEDED(hr) && chain && device) {
        g_presentSlot = *reinterpret_cast<void***>(chain) + kPresentSlot;
        g_createHooks[0].slot = *reinterpret_cast<void***>(device) + kCreateTexture2DSlot;
        g_knownPresentSlot = g_presentSlot;
        g_knownCreateSlot = g_createHooks[0].slot;
        ok = true;
    } else {
        char text[64];
        std::snprintf(text, sizeof text, "couldn't make a Direct3D 11 device (0x%08lX)", static_cast<unsigned long>(hr));
        *error = text;
    }
    if (context) context->Release();
    if (chain) chain->Release();
    if (device) device->Release();
    DestroyWindow(window);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

void unhook() {
    if (g_presentSlot && g_present) writeSlot(g_presentSlot, reinterpret_cast<void*>(g_present));
    for (int i = g_createHookCount - 1; i >= 0; --i) {
        if (g_createHooks[i].slot && g_createHooks[i].original) writeSlot(g_createHooks[i].slot, g_createHooks[i].original);
    }
    for (CreateHook* hook : {&g_rtvHook, &g_barrierHook, &g_barrier7Hook, &g_executeHook}) {
        if (hook->slot && hook->original && *hook->slot != hook->original) writeSlot(hook->slot, hook->original);
    }
    // Wait until no game thread is still inside a hook (they're short: a copy at most). The
    // originals stay where the hooks find them: a game thread may have read a slot just before it
    // was put back and still be on its way in (ResourceBarrier is called thousands of times a frame).
    for (int i = 0; i < 400 && g_inside > 0; ++i) Sleep(5);
    g_presentSlot = nullptr;
    g_gameDeviceSeen = false;
}

void stopLocked() {
    g_active = false;
    unhook();
    std::lock_guard hold(g_textureLock);
    releaseCopies();
    release12();
    if (g_texture) g_texture->Release();
    g_texture = nullptr;
    if (g_header) UnmapViewOfFile(g_header);
    if (g_mapping) CloseHandle(g_mapping);
    g_header = nullptr;
    g_pixels = nullptr;
    g_mapping = nullptr;
}

#endif

}  // namespace

std::string answer(const std::string& request) {
#if !defined(_WIN64)
    (void)request;
    return "error the live view works in 64-bit games only";
#else
    std::lock_guard lock(g_lock);
    if (request.rfind("start ", 0) == 0) {
        unsigned w = 0, h = 0;
        char mode[16] = "";
        if (sscanf_s(request.c_str() + 6, "%u %u %15s", &w, &h, mode, static_cast<unsigned>(sizeof mode)) < 2 || w < 16 || h < 16 || w > 4096 || h > 4096) {
            return "error usage: live start <width> <height>";
        }
        stopLocked();
        std::string error;
        if (!findSlots(&error)) return "error " + error;
        // The shared memory MMOD reads the pictures from.
        std::swprintf(g_mappingName, 64, L"Local\\MMOD-Live-%lu", GetCurrentProcessId());
        const DWORD size = static_cast<DWORD>(sizeof(Header) + static_cast<std::size_t>(w) * h * 4);
        g_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, g_mappingName);
        g_header = g_mapping ? static_cast<Header*>(MapViewOfFile(g_mapping, FILE_MAP_ALL_ACCESS, 0, 0, size)) : nullptr;
        if (!g_header) {
            if (g_mapping) CloseHandle(g_mapping);
            g_mapping = nullptr;
            return "error couldn't make the shared memory";
        }
        std::memset(g_header, 0, sizeof(Header));
        g_header->magic = kMagic;
        g_header->width = w;
        g_header->height = h;
        g_pixels = reinterpret_cast<std::uint8_t*>(g_header + 1);
        g_width = w;
        g_height = h;
        g_frames = 0;
        g_presents = g_copies = g_busy = g_failed = g_creates = 0;
        g_mainChain = nullptr;
        g_mainArea = 0;
        g_faulted = false;
        g_watchOnly = std::strcmp(mode, "watch") == 0;
        g_sameDevice = -1;
        g_removedReason = 0;
        g_isD3D12 = false;
        g_onTarget = g_enhanced = g_enhancedOnTarget = 0;
        g_next = 0;
        g_want = 0;
        g_wantAfter = 0;
        g_copiedWant = 0;
        g_writtenWant = 0;
        g_stagingWant[0] = g_stagingWant[1] = 0;
        // (A slot still holding a hook, if putting it back failed, keeps its original.)
        if (*g_presentSlot != reinterpret_cast<void*>(&presentHook)) g_present = reinterpret_cast<PresentFn>(*g_presentSlot);
        if (*g_createHooks[0].slot != reinterpret_cast<void*>(&createTexture2DHook)) g_createHooks[0].original = *g_createHooks[0].slot;
        g_createHookCount = std::max(g_createHookCount.load(), 1);
        g_active = true;
        if (!writeSlot(g_createHooks[0].slot, reinterpret_cast<void*>(&createTexture2DHook)) ||
            !writeSlot(g_presentSlot, reinterpret_cast<void*>(&presentHook))) {
            stopLocked();
            return "error couldn't watch the game's drawing";
        }
        // Until the game has drawn a frame (its own device is watched then), at most two seconds.
        for (int i = 0; i < 200 && !g_gameDeviceSeen; ++i) Sleep(10);
        char name[80];
        std::snprintf(name, sizeof name, "ok Local\\MMOD-Live-%lu", GetCurrentProcessId());
        return name;
    }
    if (request.rfind("want ", 0) == 0) {
        char* end = nullptr;
        const auto n = static_cast<std::uint32_t>(std::strtoul(request.c_str() + 5, &end, 10));
        const unsigned long frames = end && *end ? std::strtoul(end, nullptr, 10) : 3;  // (optional: how many frames on)
        g_wantAfter = g_presents + (frames ? frames : 3);  // the game draws a frame or two behind: past that
        g_retries = 0;
        g_want = n;
        return "ok";
    }
    if (request == "times") {
        // The frame times since the last "times": average, the slowest 1 in 100, the slowest.
        std::vector<float> t;
        {
            std::lock_guard hold(g_timesLock);
            for (int i = 0; i < g_timeCount; ++i) t.push_back(g_times[(g_timeNext - g_timeCount + i + 1024) % 1024]);
            g_timeCount = 0;
        }
        if (t.empty()) return "ok 0";
        double sum = 0;
        for (const float v : t) sum += v;
        std::sort(t.begin(), t.end());
        char text[128];
        int slow = 0;
        for (const float v : t) slow += v > 3 * sum / t.size() ? 1 : 0;
        std::snprintf(text, sizeof text, "ok %zu avg=%.2f p99=%.2f max=%.2f slow=%d ours=%.2f", t.size(), sum / t.size(),
                      t[t.size() * 99 / 100], t.back(), slow, g_copyMax.exchange(0));
        return text;
    }
    if (request == "status") {
        char text[800];
        bool found = false;
        {
            std::lock_guard hold(g_textureLock);
            found = g_texture != nullptr || g_texture12 != nullptr;
        }
        std::snprintf(text, sizeof text, "ok %d %llu %d presents=%llu copies=%llu busy=%llu failed=%llu last=0x%08lX active=%d faulted=%d creates=%llu lastRT=%ux%u bind=%X fmt=%u  hooks=%d d3d12=%d state=%d barriers=%llu enhanced=%llu/%llu target=%u/%X/%X/%u device=%X threads=%lu/%lu same=%d removed=0x%08lX devices=%llX/%llX object=%d adapters=%lX/%lX",
                      found ? 1 : 0, static_cast<unsigned long long>(g_frames.load()), g_isD3D11 ? 1 : 0,
                      static_cast<unsigned long long>(g_presents.load()), static_cast<unsigned long long>(g_copies.load()),
                      static_cast<unsigned long long>(g_busy.load()), static_cast<unsigned long long>(g_failed.load()),
                      static_cast<unsigned long>(g_lastError.load()), g_active ? 1 : 0, g_faulted ? 1 : 0,
                      static_cast<unsigned long long>(g_creates.load()), g_lastW.load(), g_lastH.load(), g_lastBind.load(), g_lastFormat.load(), g_createHookCount.load(),
                      g_isD3D12 ? 1 : 0, g_state12.load(), static_cast<unsigned long long>(g_onTarget.load()),
                      static_cast<unsigned long long>(g_enhancedOnTarget.load()), static_cast<unsigned long long>(g_enhanced.load()),
                      g_foundFormat.load(), g_foundBind.load(), g_foundMisc.load(), g_foundMips.load(), g_deviceFlags.load(),
                      static_cast<unsigned long>(g_foundThread.load()), static_cast<unsigned long>(g_presentThread.load()),
                      g_sameDevice.load(), static_cast<unsigned long>(g_removedReason.load()),
                      static_cast<unsigned long long>(g_textureDevice.load()), static_cast<unsigned long long>(g_chainDevice.load()),
                      g_sameObject.load(), static_cast<unsigned long>(g_textureAdapter.load()), static_cast<unsigned long>(g_chainAdapter.load()));
        return text;
    }
    if (request == "stop") {
        stopLocked();
        return "ok";
    }
    return "error usage: live start|want|times|status|stop";
#endif
}

void stop() {
#if defined(_WIN64)
    std::lock_guard lock(g_lock);
    stopLocked();
#endif
}

}  // namespace live_capture
