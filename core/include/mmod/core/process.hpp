#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace mmod {

using Address = std::uintptr_t;

// A running process, as listed before attaching.
struct ProcessInfo {
    std::uint32_t pid = 0;
    std::wstring name;  // executable file name, e.g. L"MISERY-Win64-Shipping.exe"
    std::wstring path;  // full path; empty when Windows won't tell us (protected processes)
    bool is64bit = true;
    // A Windows component or background service (session 0, or a program in the Windows
    // folder), as opposed to a program the user started. Games are never "system".
    bool is_system = false;
};

// A DLL or EXE loaded in the attached process.
struct ModuleInfo {
    std::wstring name;
    std::wstring path;
    Address base = 0;
    std::size_t size = 0;
};

// A committed block of memory in the attached process (one VirtualQueryEx result).
struct MemoryRegion {
    Address base = 0;
    std::size_t size = 0;
    std::uint32_t protect = 0;  // PAGE_* flags
    std::uint32_t type = 0;     // MEM_IMAGE, MEM_MAPPED or MEM_PRIVATE

    bool readable() const noexcept;
    bool writable() const noexcept;
    bool executable() const noexcept;
};

// Lists every process the current user can see.
std::vector<ProcessInfo> list_processes();

// Turns on SeDebugPrivilege for MMOD itself. Only succeeds when MMOD runs as administrator;
// it lets MMOD open processes owned by other accounts.
bool enable_debug_privilege();

// An open handle to another process, with memory read/write access. Move-only.
class Process {
public:
    // Opens the process for reading and writing memory.
    // Throws std::system_error (with the Windows error) if access is denied or the PID is gone.
    static Process open(std::uint32_t pid);

    Process() = default;
    ~Process();
    Process(Process&& other) noexcept;
    Process& operator=(Process&& other) noexcept;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    bool is_open() const noexcept { return handle_ != nullptr; }
    bool is_running() const noexcept;
    std::uint32_t pid() const noexcept { return pid_; }
    const std::wstring& name() const noexcept { return name_; }
    const std::wstring& path() const noexcept { return path_; }

    // Copies up to `size` bytes from the process. Returns how many bytes were read
    // (0 if the address is not readable).
    std::size_t read(Address address, void* out, std::size_t size) const;

    // Writes `size` bytes into the process. Read-only pages are made writable for the
    // duration of the write and then restored. Returns true only if every byte was written.
    bool write(Address address, const void* data, std::size_t size);

    template <class T>
        requires std::is_trivially_copyable_v<T>
    std::optional<T> read(Address address) const {
        T value{};
        if (read(address, &value, sizeof(T)) != sizeof(T)) return std::nullopt;
        return value;
    }

    template <class T>
        requires std::is_trivially_copyable_v<T>
    bool write(Address address, const T& value) {
        return write(address, &value, sizeof(T));
    }

    // Committed memory regions, lowest address first.
    std::vector<MemoryRegion> regions() const;

    // Loaded modules; the main executable comes first.
    std::vector<ModuleInfo> modules() const;

private:
    void close() noexcept;

    void* handle_ = nullptr;  // Windows HANDLE; kept as void* so this header doesn't need <windows.h>
    std::uint32_t pid_ = 0;
    std::wstring name_;
    std::wstring path_;
};

}  // namespace mmod
