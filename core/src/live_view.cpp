#include "mmod/core/live_view.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>

namespace mmod {
namespace {

// helper/live_capture.hpp's Header.
struct Header {
    std::uint32_t magic;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t sequence;
    std::uint64_t frames;
    std::uint32_t format;
    std::uint32_t drawing;
};
constexpr std::uint32_t kMagic = 0x564C4D4D;

bool blueFirst(std::uint32_t format) {
    // DXGI_FORMAT_B8G8R8A8_UNORM, B8G8R8X8_UNORM, B8G8R8A8_TYPELESS, B8G8R8A8_UNORM_SRGB,
    // B8G8R8X8_TYPELESS, B8G8R8X8_UNORM_SRGB
    return format == 87 || format == 88 || format == 90 || format == 91 || format == 92 || format == 93;
}

}  // namespace

std::unique_ptr<LiveView> LiveView::open(const std::string& name, std::string* error) {
    HANDLE mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, name.c_str());
    if (!mapping) {
        *error = "the game's live pictures aren't there";
        return nullptr;
    }
    const auto* view = static_cast<const std::uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
    MEMORY_BASIC_INFORMATION info{};
    if (!view || !VirtualQuery(view, &info, sizeof info) || info.RegionSize < sizeof(Header)) {
        if (view) UnmapViewOfFile(view);
        CloseHandle(mapping);
        *error = "the game's live pictures can't be read";
        return nullptr;
    }
    const auto* h = reinterpret_cast<const Header*>(view);
    if (h->magic != kMagic || sizeof(Header) + std::size_t(h->width) * h->height * 4 > info.RegionSize) {
        UnmapViewOfFile(view);
        CloseHandle(mapping);
        *error = "the game's live pictures aren't in a form MMOD knows";
        return nullptr;
    }
    std::unique_ptr<LiveView> out(new LiveView);
    out->mapping_ = mapping;
    out->view_ = view;
    out->size_ = info.RegionSize;
    return out;
}

LiveView::~LiveView() {
    if (view_) UnmapViewOfFile(view_);
    if (mapping_) CloseHandle(mapping_);
}

std::uint64_t LiveView::frames() const {
    const auto* h = reinterpret_cast<const volatile Header*>(view_);
    return h->frames;
}

bool LiveView::latest(std::uint64_t after, Frame* out) const {
    const auto* h = reinterpret_cast<const volatile Header*>(view_);
    // A whole picture: the sequence number even and the same before and after copying it.
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint32_t before = h->sequence;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (before & 1) {
            Sleep(1);
            continue;
        }
        const std::uint64_t number = h->frames;
        if (number == 0 || number <= after) return false;
        const int w = static_cast<int>(h->width), height = static_cast<int>(h->height);
        const std::uint32_t format = h->format;
        const std::uint32_t drawing = h->drawing;
        out->rgba.resize(static_cast<std::size_t>(w) * height * 4);
        std::memcpy(out->rgba.data(), view_ + sizeof(Header), out->rgba.size());
        std::atomic_thread_fence(std::memory_order_acquire);
        if (h->sequence != before) continue;  // written to meanwhile: again
        if (blueFirst(format)) {
            for (std::size_t i = 0; i + 3 < out->rgba.size(); i += 4) std::swap(out->rgba[i], out->rgba[i + 2]);
        }
        out->width = w;
        out->height = height;
        out->number = number;
        out->drawing = drawing;
        return true;
    }
    return false;
}

}  // namespace mmod
