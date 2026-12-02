#include "mmod/core/symbols.hpp"

// clang-format off
#include <windows.h>
#include <dbghelp.h>
// clang-format on

#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

namespace mmod {
namespace {

#ifndef SYMOPT_IGNORE_NT_SYMPATH
#define SYMOPT_IGNORE_NT_SYMPATH 0x00001000
#endif
#ifndef SYMOPT_IGNORE_CVREC
#define SYMOPT_IGNORE_CVREC 0x00000080
#endif
#ifndef SYMOPT_DISABLE_SYMSRV_AUTODETECT
#define SYMOPT_DISABLE_SYMSRV_AUTODETECT 0x02000000
#endif

std::string narrow(const wchar_t* text) {
    if (!text || !*text) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), n);
    return out;
}

// DbgHelp isn't thread-safe: one session, used under one lock. Its "process" is just an id here
// (MMOD reads the .pdb files from disk; it doesn't look inside the game for them).
class Session {
public:
    static Session& instance() {
        static Session s;
        return s;
    }

    std::mutex mutex;

    bool tried(const ModuleInfo& module) const {
        const auto it = loaded_.find(module.base);
        return it != loaded_.end() && it->second.path == module.path;
    }

    // Loads the module's .pdb if not tried yet; true if it has one.
    bool ensure(const ModuleInfo& module, std::wstring* alias) {
        if (!ready_) return false;
        auto it = loaded_.find(module.base);
        if (it != loaded_.end() && it->second.path != module.path) {
            if (it->second.pdb) SymUnloadModule64(id(), module.base);
            loaded_.erase(it);
            it = loaded_.end();
        }
        if (it == loaded_.end()) {
            Entry entry;
            entry.path = module.path;
            wchar_t name[32];
            std::swprintf(name, 32, L"m%llx", static_cast<unsigned long long>(module.base));
            entry.alias = name;
            // The same module loaded somewhere else before (the game restarted): let that one go.
            for (auto old = loaded_.begin(); old != loaded_.end();) {
                if (old->second.path == module.path) {
                    if (old->second.pdb) SymUnloadModule64(id(), old->first);
                    old = loaded_.erase(old);
                } else {
                    ++old;
                }
            }
            // Only <name>.pdb in the module's own folder: nothing is looked for anywhere else.
            const std::filesystem::path file(module.path);
            std::error_code ec;
            const bool nextToIt = std::filesystem::is_regular_file(std::filesystem::path(file).replace_extension(L".pdb"), ec);
            const std::wstring folder = file.parent_path().wstring();
            SymSetSearchPathW(id(), folder.c_str());
            if (nextToIt && SymLoadModuleExW(id(), nullptr, module.path.c_str(), entry.alias.c_str(), module.base,
                                             static_cast<DWORD>(module.size), nullptr, 0)) {
                IMAGEHLP_MODULEW64 info{};
                info.SizeOfStruct = sizeof(info);
                if (SymGetModuleInfoW64(id(), module.base, &info) && info.SymType == SymPdb) {
                    entry.pdb = true;
                } else {
                    SymUnloadModule64(id(), module.base);  // exports only: MMOD reads those itself
                }
            }
            it = loaded_.emplace(module.base, std::move(entry)).first;
        }
        if (alias) *alias = it->second.alias;
        return it->second.pdb;
    }

    HANDLE id() const { return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x4D4D4F44)); }

private:
    Session() {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS | SYMOPT_EXACT_SYMBOLS |
                      SYMOPT_IGNORE_NT_SYMPATH | SYMOPT_DISABLE_SYMSRV_AUTODETECT | SYMOPT_IGNORE_CVREC);
        ready_ = SymInitializeW(id(), L"", FALSE) != FALSE;
    }
    struct Entry {
        std::wstring path;
        std::wstring alias;
        bool pdb = false;
    };
    bool ready_ = false;
    std::map<Address, Entry> loaded_;
};

}  // namespace

bool has_pdb(const ModuleInfo& module) {
    auto& s = Session::instance();
    std::lock_guard lock(s.mutex);
    return s.ensure(module, nullptr);
}

bool pdb_tried(const ModuleInfo& module) {
    auto& s = Session::instance();
    std::unique_lock lock(s.mutex, std::try_to_lock);
    return lock.owns_lock() && s.tried(module);
}

std::optional<SymbolName> pdb_symbol(const ModuleInfo& module, Address address, bool load) {
    if (address < module.base || address >= module.base + module.size) return std::nullopt;
    auto& s = Session::instance();
    std::unique_lock lock(s.mutex, std::defer_lock);
    if (load) {
        lock.lock();
    } else if (!lock.try_lock() || !s.tried(module)) {
        return std::nullopt;
    }
    if (!s.ensure(module, nullptr)) return std::nullopt;
    std::vector<std::uint8_t> buffer(sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t));
    auto* info = reinterpret_cast<SYMBOL_INFOW*>(buffer.data());
    info->SizeOfStruct = sizeof(SYMBOL_INFOW);
    info->MaxNameLen = MAX_SYM_NAME;
    DWORD64 displacement = 0;
    if (!SymFromAddrW(s.id(), address, &displacement, info)) return std::nullopt;
    SymbolName out;
    out.name = narrow(info->Name);
    out.displacement = displacement;
    if (out.name.empty()) return std::nullopt;
    return out;
}

std::optional<Address> pdb_address(const ModuleInfo& module, const std::string& name) {
    auto& s = Session::instance();
    std::lock_guard lock(s.mutex);
    std::wstring alias;
    if (!s.ensure(module, &alias)) return std::nullopt;
    std::vector<std::uint8_t> buffer(sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t));
    auto* info = reinterpret_cast<SYMBOL_INFOW*>(buffer.data());
    info->SizeOfStruct = sizeof(SYMBOL_INFOW);
    info->MaxNameLen = MAX_SYM_NAME;
    const std::wstring query = alias + L"!" + widen(name);
    if (!SymFromNameW(s.id(), query.c_str(), info)) return std::nullopt;
    return static_cast<Address>(info->Address);
}

}  // namespace mmod
