// See crash_report.hpp. The crash handler itself only uses Windows calls and a path prepared
// beforehand: after a crash the heap or Qt may be broken.

#include "crash_report.hpp"

#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

#include <cstdio>
#include <cwchar>
#include <exception>

namespace mmod::app::crash_report {
namespace {

wchar_t g_folder[MAX_PATH] = {};

void writeReport(EXCEPTION_POINTERS* info) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1) != 0) return;  // one report per crash
    if (!g_folder[0]) return;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t base[MAX_PATH];
    std::swprintf(base, MAX_PATH, L"%ls\\MMOD-%04u%02u%02u-%02u%02u%02u-%lu", g_folder, t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, GetCurrentProcessId());

    // Where it happened: the module and offset (the same in every copy of that version).
    DWORD code = 0;
    void* at = nullptr;
    if (info && info->ExceptionRecord) {
        code = info->ExceptionRecord->ExceptionCode;
        at = info->ExceptionRecord->ExceptionAddress;
    }
    wchar_t module[MAX_PATH] = L"?";
    std::uintptr_t offset = reinterpret_cast<std::uintptr_t>(at);
    HMODULE owner = nullptr;
    if (at && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(at), &owner)) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(owner, path, MAX_PATH);
        const wchar_t* slash = std::wcsrchr(path, L'\\');
        wcsncpy_s(module, slash ? slash + 1 : path, _TRUNCATE);
        offset -= reinterpret_cast<std::uintptr_t>(owner);
    }

    wchar_t textPath[MAX_PATH];
    std::swprintf(textPath, MAX_PATH, L"%ls.txt", base);
    HANDLE text = CreateFileW(textPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (text != INVALID_HANDLE_VALUE) {
        char line[512];
        const int n = std::snprintf(line, sizeof line,
                                    "MMOD %s crashed.\r\nException: 0x%08lX\r\nWhere: %ls+0x%llX\r\n"
                                    "The .dmp file next to this one shows where each of MMOD's threads was. "
                                    "Attach both to a bug report.\r\n",
                                    MMOD_VERSION, code, module, static_cast<unsigned long long>(offset));
        DWORD written = 0;
        if (n > 0) WriteFile(text, line, static_cast<DWORD>(n), &written, nullptr);
        CloseHandle(text);
    }

    wchar_t dumpPath[MAX_PATH];
    std::swprintf(dumpPath, MAX_PATH, L"%ls.dmp", base);
    HANDLE dump = CreateFileW(dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dump != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception{GetCurrentThreadId(), info, FALSE};
        // Threads and their stacks only: no memory of MMOD (or of games) beyond that.
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dump,
                          static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo), info ? &exception : nullptr,
                          nullptr, nullptr);
        CloseHandle(dump);
    }
}

LONG WINAPI onCrash(EXCEPTION_POINTERS* info) {
    writeReport(info);
    return EXCEPTION_CONTINUE_SEARCH;  // Windows ends the program as usual
}

[[noreturn]] void onTerminate() {
    // An exception nobody caught (or std::terminate): report it like a crash.
    __try {
        RaiseException(0xE0000001, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    } __except (writeReport(GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER) {
    }
    TerminateProcess(GetCurrentProcess(), 3);
    for (;;) {
    }
}

}  // namespace

QString folder() {
    // (MMOD_CRASH_DIR: elsewhere, for the tests.)
    if (const QString chosen = qEnvironmentVariable("MMOD_CRASH_DIR"); !chosen.isEmpty()) return QDir::toNativeSeparators(chosen);
    return QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
                                    QStringLiteral("/MMOD/Crashes"));
}

void install() {
    const QString dir = folder();
    QDir().mkpath(dir);
    const std::wstring w = dir.toStdWString();
    wcsncpy_s(g_folder, w.c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(&onCrash);
    std::set_terminate(&onTerminate);
    // For the tests: crash now, as a bug would.
    if (qEnvironmentVariable("MMOD_TEST_CRASH") == QStringLiteral("1")) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);  // no Windows error window in the tests
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    }
}

QStringList newReports() {
    QSettings settings;
    const QDateTime seen = settings.value(QStringLiteral("crashReports/seen")).toDateTime();
    QStringList out;
    const auto files = QDir(folder()).entryInfoList({QStringLiteral("MMOD-*.txt")}, QDir::Files, QDir::Time);
    for (const QFileInfo& f : files) {
        if (!seen.isValid() || f.lastModified() > seen) out << f.absoluteFilePath();
    }
    settings.setValue(QStringLiteral("crashReports/seen"), QDateTime::currentDateTime());
    return out;
}

}  // namespace mmod::app::crash_report
