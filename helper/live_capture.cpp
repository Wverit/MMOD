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
#include <dxgi.h>
#endif

namespace live_capture {
namespace {

#if defined(_WIN64)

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
        if (g_createHooks[i].slot == slot) {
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
    if (!g_gameDeviceSeen) watchGameDevice(chain);
    std::lock_guard hold(g_textureLock);
    if (!g_texture || !g_header) return;
    ID3D11Device* device = nullptr;
    if (FAILED(chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) || !device) {
        g_isD3D11 = false;
        return;
    }
    g_isD3D11 = true;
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
            continue;
        }
        const UINT w = g_header->width, h = g_header->height;
        // Still black (the target's clear colour: the game hasn't drawn into it yet)? Copied again
        // a frame later, a few times, rather than handed over.
        if (w == desc.Width && h == desc.Height && g_stagingWant[i] > g_writtenWant && g_stagingWant[i] == g_want &&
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
    if (want > g_copiedWant && g_presents >= g_wantAfter) {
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
    HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
    if (!d3d11) {
        *error = "the game doesn't draw with Direct3D 11";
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
    // Wait until no game thread is still inside a hook (they're short: a copy at most).
    for (int i = 0; i < 400 && g_inside > 0; ++i) Sleep(5);
    g_presentSlot = nullptr;
    for (auto& h : g_createHooks) h = {};
    g_createHookCount = 0;
    g_gameDeviceSeen = false;
    g_present = nullptr;

}

void stopLocked() {
    g_active = false;
    unhook();
    std::lock_guard hold(g_textureLock);
    releaseCopies();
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
        if (std::sscanf(request.c_str() + 6, "%u %u", &w, &h) != 2 || w < 16 || h < 16 || w > 4096 || h > 4096) {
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
        g_next = 0;
        g_want = 0;
        g_wantAfter = 0;
        g_copiedWant = 0;
        g_writtenWant = 0;
        g_stagingWant[0] = g_stagingWant[1] = 0;
        g_present = reinterpret_cast<PresentFn>(*g_presentSlot);
        g_createHooks[0].original = *g_createHooks[0].slot;
        g_createHookCount = 1;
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
        char text[320];
        bool found = false;
        {
            std::lock_guard hold(g_textureLock);
            found = g_texture != nullptr;
        }
        std::snprintf(text, sizeof text, "ok %d %llu %d presents=%llu copies=%llu busy=%llu failed=%llu last=0x%08lX active=%d faulted=%d creates=%llu lastRT=%ux%u bind=%X fmt=%u hooks=%d",
                      found ? 1 : 0, static_cast<unsigned long long>(g_frames.load()), g_isD3D11 ? 1 : 0,
                      static_cast<unsigned long long>(g_presents.load()), static_cast<unsigned long long>(g_copies.load()),
                      static_cast<unsigned long long>(g_busy.load()), static_cast<unsigned long long>(g_failed.load()),
                      static_cast<unsigned long>(g_lastError.load()), g_active ? 1 : 0, g_faulted ? 1 : 0,
                      static_cast<unsigned long long>(g_creates.load()), g_lastW.load(), g_lastH.load(), g_lastBind.load(), g_lastFormat.load(), g_createHookCount.load());
        return text;
    }
    if (request == "stop") {
        stopLocked();
        return "ok";
    }
    return "error usage: live start|status|stop";
#endif
}

void stop() {
#if defined(_WIN64)
    std::lock_guard lock(g_lock);
    stopLocked();
#endif
}

}  // namespace live_capture
