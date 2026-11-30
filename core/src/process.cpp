#include "mmod/core/process.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <memory>
#include <system_error>
#include <utility>

namespace mmod {
namespace {

struct HandleCloser {
    void operator()(HANDLE h) const noexcept {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

bool valid(const UniqueHandle& h) noexcept {
    return h && h.get() != INVALID_HANDLE_VALUE;
}

std::system_error last_error(const char* what) {
    return {static_cast<int>(GetLastError()), std::system_category(), what};
}

std::wstring image_path(HANDLE process) {
    std::wstring buffer(1024, L'\0');
    auto size = static_cast<DWORD>(buffer.size());
    if (!QueryFullProcessImageNameW(process, 0, buffer.data(), &size)) return {};
    buffer.resize(size);
    return buffer;
}

std::wstring file_name(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// e.g. L"c:\windows\"
std::wstring windows_folder() {
    wchar_t buffer[MAX_PATH] = {};
    const UINT n = GetWindowsDirectoryW(buffer, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"c:\\windows\\";
    return lower(std::wstring(buffer, n)) + L"\\";
}

bool is_64bit(HANDLE process) {
    USHORT process_machine = 0;
    USHORT native_machine = 0;
    if (!IsWow64Process2(process, &process_machine, &native_machine)) return true;
    // IMAGE_FILE_MACHINE_UNKNOWN means "not running under WOW64", i.e. a native 64-bit process.
    return process_machine == IMAGE_FILE_MACHINE_UNKNOWN;
}

constexpr DWORD kExecuteFlags =
    PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
constexpr DWORD kWriteFlags =
    PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

}  // namespace

// ---- MemoryRegion -----------------------------------------------------------------------

bool MemoryRegion::readable() const noexcept {
    return protect != 0 && (protect & PAGE_NOACCESS) == 0 && (protect & PAGE_GUARD) == 0;
}

bool MemoryRegion::writable() const noexcept {
    return readable() && (protect & kWriteFlags) != 0;
}

bool MemoryRegion::executable() const noexcept {
    return (protect & kExecuteFlags) != 0;
}

// ---- ModuleMap --------------------------------------------------------------------------

ModuleMap::ModuleMap(std::vector<ModuleInfo> modules) : modules_(std::move(modules)) {
    std::sort(modules_.begin(), modules_.end(),
              [](const ModuleInfo& a, const ModuleInfo& b) { return a.base < b.base; });
}

const ModuleInfo* ModuleMap::find(Address address) const noexcept {
    // The last module starting at or before the address.
    auto it = std::upper_bound(modules_.begin(), modules_.end(), address,
                               [](Address a, const ModuleInfo& m) { return a < m.base; });
    if (it == modules_.begin()) return nullptr;
    --it;
    return address < it->base + it->size ? &*it : nullptr;
}

std::optional<Address> ModuleMap::base_of(std::wstring_view name) const {
    const std::wstring wanted = lower(std::wstring(name));
    for (const auto& m : modules_) {
        if (lower(m.name) == wanted) return m.base;
    }
    return std::nullopt;
}

// ---- Free functions ---------------------------------------------------------------------

bool is_shared_system_module(const ModuleInfo& module) {
    const std::wstring name = lower(module.name);
    for (const wchar_t* prefix : {L"vcruntime", L"msvcp", L"ucrtbase", L"concrt", L"vccorlib", L"api-ms-win-", L"msvcrt"}) {
        if (name.rfind(prefix, 0) == 0) return true;
    }
    wchar_t windows[MAX_PATH] = {};
    const UINT length = GetWindowsDirectoryW(windows, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return false;
    std::wstring folder = lower(std::wstring(windows, length));
    if (folder.back() != L'\\') folder += L'\\';
    return lower(module.path).rfind(folder, 0) == 0;
}

std::vector<ProcessInfo> list_processes() {
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!valid(snapshot)) throw last_error("CreateToolhelp32Snapshot");

    const std::wstring windows = windows_folder();
    std::vector<ProcessInfo> result;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot.get(), &entry); ok;
         ok = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ProcessID == 0) continue;  // "System Idle Process" isn't a real process

        ProcessInfo info;
        info.pid = entry.th32ProcessID;
        info.name = entry.szExeFile;
        UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        if (valid(h)) {
            info.path = image_path(h.get());
            info.is64bit = is_64bit(h.get());
        }
        DWORD session = 0;
        info.is_system = !ProcessIdToSessionId(info.pid, &session) || session == 0 ||
                         info.path.empty() || lower(info.path).starts_with(windows);
        result.push_back(std::move(info));
    }
    return result;
}

bool enable_debug_privilege() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)) {
        return false;
    }
    UniqueHandle token(raw);

    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &privileges.Privileges[0].Luid)) {
        return false;
    }
    if (!AdjustTokenPrivileges(token.get(), FALSE, &privileges, sizeof(privileges), nullptr,
                               nullptr)) {
        return false;
    }
    // AdjustTokenPrivileges "succeeds" with ERROR_NOT_ALL_ASSIGNED when we're not an administrator.
    return GetLastError() == ERROR_SUCCESS;
}

// ---- Process ----------------------------------------------------------------------------

Process Process::open(std::uint32_t pid) {
    constexpr DWORD access = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                             PROCESS_QUERY_INFORMATION | SYNCHRONIZE;
    HANDLE handle = OpenProcess(access, FALSE, pid);
    if (handle == nullptr) throw last_error("OpenProcess");

    Process process;
    process.handle_ = handle;
    process.pid_ = pid;
    process.path_ = image_path(handle);
    process.pointer_size_ = is_64bit(handle) ? 8 : 4;
    process.name_ = process.path_.empty() ? L"PID " + std::to_wstring(pid) : file_name(process.path_);
    return process;
}

std::optional<Address> Process::allocate(std::size_t size, Address nearby) {
    if (!handle_ || size == 0) return std::nullopt;
    constexpr DWORD kProtect = PAGE_EXECUTE_READWRITE;
    if (nearby == 0) {
        if (void* p = VirtualAllocEx(handle_, nullptr, size, MEM_RESERVE | MEM_COMMIT, kProtect)) return reinterpret_cast<Address>(p);
        return std::nullopt;
    }
    // Walk the free regions within +-2 GB (minus the allocation itself), nearest first:
    // below `nearby` going down, then above it going up.
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const Address granularity = info.dwAllocationGranularity;  // 64 KB
    const Address reach = 0x7FFF0000ull - static_cast<Address>(size) - granularity;
    const Address low = nearby > reach ? nearby - reach : granularity;
    const Address high = nearby + reach;
    auto try_at = [&](Address at) -> std::optional<Address> {
        void* p = VirtualAllocEx(handle_, reinterpret_cast<void*>(at), size, MEM_RESERVE | MEM_COMMIT, kProtect);
        if (p) return reinterpret_cast<Address>(p);
        return std::nullopt;
    };
    // Downwards from just below `nearby`.
    for (Address at = (nearby & ~(granularity - 1)) - granularity; at >= low && at < nearby;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(handle_, reinterpret_cast<void*>(at), &mbi, sizeof(mbi))) break;
        const Address base = reinterpret_cast<Address>(mbi.BaseAddress);
        if (mbi.State == MEM_FREE && mbi.RegionSize >= size) {
            // The top of this free region, aligned down, so the block sits close to `nearby`.
            const Address top = (base + mbi.RegionSize - size) & ~(granularity - 1);
            if (top >= base && top >= low) {
                if (auto p = try_at(top)) return p;
            }
        }
        if (base < granularity) break;
        at = (base - 1) & ~(granularity - 1);
    }
    // Upwards from `nearby`.
    for (Address at = (nearby + granularity) & ~(granularity - 1); at < high;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(handle_, reinterpret_cast<void*>(at), &mbi, sizeof(mbi))) break;
        const Address base = reinterpret_cast<Address>(mbi.BaseAddress);
        if (mbi.State == MEM_FREE) {
            const Address start = (base + granularity - 1) & ~(granularity - 1);
            if (start + size <= base + mbi.RegionSize && start + size <= high) {
                if (auto p = try_at(start)) return p;
            }
        }
        at = base + mbi.RegionSize;
    }
    return std::nullopt;
}

bool Process::free(Address address) {
    return handle_ && address && VirtualFreeEx(handle_, reinterpret_cast<void*>(address), 0, MEM_RELEASE) != 0;
}

Process::~Process() {
    close();
}

Process::Process(Process&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      pid_(std::exchange(other.pid_, 0)),
      name_(std::move(other.name_)),
      path_(std::move(other.path_)),
      pointer_size_(other.pointer_size_) {}

Process& Process::operator=(Process&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, nullptr);
        pid_ = std::exchange(other.pid_, 0);
        name_ = std::move(other.name_);
        path_ = std::move(other.path_);
        pointer_size_ = other.pointer_size_;
    }
    return *this;
}

void Process::close() noexcept {
    if (handle_ != nullptr) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
}

bool Process::is_running() const noexcept {
    return handle_ != nullptr && WaitForSingleObject(handle_, 0) == WAIT_TIMEOUT;
}

std::optional<Address> Process::read_pointer(Address address) const {
    if (pointer_size_ == 4) {
        const auto p = read<std::uint32_t>(address);
        if (!p) return std::nullopt;
        return static_cast<Address>(*p);
    }
    return read<Address>(address);
}

std::size_t Process::read(Address address, void* out, std::size_t size) const {
    if (handle_ == nullptr || size == 0) return 0;
    SIZE_T done = 0;
    ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(address), out, size, &done);
    return done;
}

bool Process::write(Address address, const void* data, std::size_t size) {
    if (handle_ == nullptr || size == 0) return false;
    auto* target = reinterpret_cast<LPVOID>(address);

    SIZE_T done = 0;
    if (WriteProcessMemory(handle_, target, data, size, &done) && done == size) return true;

    // The page may be read-only (code or constants). Make it writable just for this write.
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQueryEx(handle_, target, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT) {
        return false;
    }
    const bool executable = (info.Protect & kExecuteFlags) != 0;
    DWORD old_protect = 0;
    if (!VirtualProtectEx(handle_, target, size,
                          executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old_protect)) {
        return false;
    }
    const BOOL ok = WriteProcessMemory(handle_, target, data, size, &done);
    DWORD ignored = 0;
    VirtualProtectEx(handle_, target, size, old_protect, &ignored);
    if (executable) FlushInstructionCache(handle_, target, size);
    return ok && done == size;
}

std::vector<MemoryRegion> Process::regions() const {
    std::vector<MemoryRegion> result;
    if (handle_ == nullptr) return result;

    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    auto address = reinterpret_cast<Address>(system.lpMinimumApplicationAddress);
    const auto end = reinterpret_cast<Address>(system.lpMaximumApplicationAddress);

    MEMORY_BASIC_INFORMATION info{};
    while (address < end &&
           VirtualQueryEx(handle_, reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) ==
               sizeof(info)) {
        const auto base = reinterpret_cast<Address>(info.BaseAddress);
        if (info.State == MEM_COMMIT) {
            result.push_back({base, info.RegionSize, info.Protect, info.Type});
        }
        const Address next = base + info.RegionSize;
        if (next <= address) break;  // wrapped around; stop rather than loop forever
        address = next;
    }
    return result;
}

std::vector<ModuleInfo> Process::modules() const {
    std::vector<ModuleInfo> result;
    if (handle_ == nullptr) return result;

    // The snapshot can fail with ERROR_BAD_LENGTH while the target is loading DLLs; retry.
    UniqueHandle snapshot;
    for (int attempt = 0; attempt < 5; ++attempt) {
        snapshot.reset(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid_));
        if (valid(snapshot) || GetLastError() != ERROR_BAD_LENGTH) break;
    }
    if (!valid(snapshot)) return result;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Module32FirstW(snapshot.get(), &entry); ok;
         ok = Module32NextW(snapshot.get(), &entry)) {
        result.push_back({entry.szModule, entry.szExePath,
                          reinterpret_cast<Address>(entry.modBaseAddr), entry.modBaseSize});
    }
    return result;
}

}  // namespace mmod
