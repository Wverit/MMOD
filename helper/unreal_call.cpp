// See unreal_call.hpp. Compiled with /EHa: a crash inside the game's code is caught here.

#include "unreal_call.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include "main_thread.hpp"

namespace unreal_call {
namespace {

std::atomic<bool> g_faulted{false};
std::mutex g_lock;
std::deque<std::wstring> g_strings;  // FString text handed to the game (kept: it may hold on to it)

bool readable(const void* p, std::size_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return static_cast<const char*>(p) + size <= static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize;
}

bool executable(const void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    return (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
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

bool hexNumber(const std::string& text, std::uintptr_t* out) {
    if (text.empty()) return false;
    char* end = nullptr;
    *out = static_cast<std::uintptr_t>(std::strtoull(text.c_str(), &end, 16));
    return *end == 0;
}

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

struct FString {
    const wchar_t* data;
    std::int32_t num;  // including the terminating null
    std::int32_t max;
};

struct Job {
    std::uintptr_t slot = 0;
    void* object = nullptr;
    void* function = nullptr;
    std::vector<std::uint8_t> params;
    void** assignTo = nullptr;
    std::size_t assignFrom = 0;
    std::string reply;
};

using ProcessEvent = void(__fastcall*)(void* object, void* function, void* params);

void run(void* context) {
    auto* job = static_cast<Job*>(context);
    try {
        // Through the object's own vtable: its class may override ProcessEvent.
        void** vtable = *static_cast<void***>(job->object);
        if (!readable(vtable + job->slot, sizeof(void*)) || !executable(vtable[job->slot])) {
            job->reply = "error the object's ProcessEvent isn't where MMOD expected";
            return;
        }
        reinterpret_cast<ProcessEvent>(vtable[job->slot])(job->object, job->function,
                                                         job->params.empty() ? nullptr : job->params.data());
        std::string tail;
        if (job->assignTo) {
            void* value = nullptr;
            std::memcpy(&value, job->params.data() + job->assignFrom, sizeof(void*));
            if (value && *job->assignTo == nullptr) {
                *job->assignTo = value;
                tail = " assigned";
            } else {
                tail = " kept";
            }
        }
        static const char digits[] = "0123456789ABCDEF";
        std::string hex;
        for (const std::uint8_t b : job->params) {
            hex += digits[b >> 4];
            hex += digits[b & 15];
        }
        job->reply = "ok " + hex + tail;
    } catch (...) {
        g_faulted = true;
        job->reply = "error the game crashed inside that function (MMOD caught it); no more Unreal calls will be "
                     "made in this game until it restarts";
    }
}

// One "call" request read into a job (the caller holds g_lock); "" or what's wrong with it.
std::string prepare(const std::vector<std::string>& args, Job& job) {
    if (args.size() < 5 || args[0] != "call") return "error usage: ue call <slot> <object> <function> <params>";
    std::uintptr_t object = 0;
    std::uintptr_t function = 0;
    if (!hexNumber(args[1], &job.slot) || job.slot > 0x400) return "error bad vtable slot";
    if (!hexNumber(args[2], &object) || !readable(reinterpret_cast<void*>(object), 0x30)) return "error there's no object there";
    if (!hexNumber(args[3], &function) || !readable(reinterpret_cast<void*>(function), 0x100)) return "error there's no function there";
    job.object = reinterpret_cast<void*>(object);
    job.function = reinterpret_cast<void*>(function);
    const std::string& hex = args[4];
    if (hex.size() % 2 || hex.size() > 2 * 4096) return "error bad parameter bytes";
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        job.params.push_back(static_cast<std::uint8_t>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));
    }
    for (std::size_t i = 5; i < args.size(); ++i) {
        const std::string& extra = args[i];
        const auto equals = extra.find('=');
        if (equals == std::string::npos) return "error bad extra: " + extra;
        std::uintptr_t at = 0;
        if (extra.rfind("str:", 0) == 0) {
            if (!hexNumber(extra.substr(4, equals - 4), &at) || at + sizeof(FString) > job.params.size()) {
                return "error a string doesn't fit in the parameters";
            }
            g_strings.push_back(widen(extra.substr(equals + 1)));
            if (g_strings.size() > 256) g_strings.pop_front();  // old commands: long finished
            const std::wstring& text = g_strings.back();
            const FString s{text.c_str(), static_cast<std::int32_t>(text.size() + 1), static_cast<std::int32_t>(text.size() + 1)};
            std::memcpy(job.params.data() + at, &s, sizeof(s));
        } else if (extra.rfind("assign:", 0) == 0) {
            std::uintptr_t from = 0;
            if (!hexNumber(extra.substr(7, equals - 7), &at) || !hexNumber(extra.substr(equals + 1), &from) ||
                !readable(reinterpret_cast<void*>(at), sizeof(void*)) || from + sizeof(void*) > job.params.size()) {
                return "error bad assign";
            }
            job.assignTo = reinterpret_cast<void**>(at);
            job.assignFrom = from;
        } else {
            return "error bad extra: " + extra;
        }
    }
    return {};
}

// Several calls in one go on the game's thread, one after another within the same moment (so the
// game draws nothing in between): stops at the first that fails.
void runAll(void* context) {
    auto* jobs = static_cast<std::vector<Job>*>(context);
    for (auto& job : *jobs) {
        run(&job);
        if (job.reply.rfind("ok", 0) != 0) break;
    }
}

}  // namespace

std::string answer(const std::string& request) {
#if !defined(_WIN64)
    (void)request;
    return "error Unreal functions can only be called in 64-bit games";
#else
    if (g_faulted) return "error an earlier Unreal call crashed inside the game; restart the game to call again";
    std::lock_guard lock(g_lock);
    std::string error;
    if (request.rfind("batch\n", 0) == 0) {
        // "batch", then one "call ..." per line; the answer: one line per call.
        std::vector<Job> jobs;
        std::size_t at = 6;
        while (at < request.size()) {
            const auto end = request.find('\n', at);
            const std::string line = request.substr(at, end == std::string::npos ? std::string::npos : end - at);
            at = end == std::string::npos ? request.size() : end + 1;
            if (line.empty()) continue;
            jobs.emplace_back();
            const std::string problem = prepare(split(line), jobs.back());
            if (!problem.empty()) return problem;
        }
        if (jobs.empty() || jobs.size() > 64) return "error a batch holds 1 to 64 calls";
        if (!main_thread::run(&runAll, &jobs, 2500, &error)) return "error " + error;
        std::string out;
        for (const auto& job : jobs) {
            out += (out.empty() ? "" : "\n") + (job.reply.empty() ? std::string("error not run") : job.reply);
        }
        return out;
    }
    Job job;
    const std::string problem = prepare(split(request), job);
    if (!problem.empty()) return problem;
    if (!main_thread::run(&run, &job, 2500, &error)) return "error " + error;
    return job.reply.empty() ? "error the call didn't finish" : job.reply;
#endif
}

}  // namespace unreal_call
