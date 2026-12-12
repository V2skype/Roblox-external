#include "crashlog.hpp"

#include "offsets_roblox.hpp"

#include <windows.h>
#include <psapi.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <exception>
#include <string>

namespace {

FILE* g_file = nullptr;
std::string g_path;
std::size_t g_pathWideLength = 0;
wchar_t g_pathWide[MAX_PATH * 2]{};
DWORD g_started = 0;

void WriteRaw(const char* text) {
    if (g_file == nullptr) return;
    std::fputs(text, g_file);
    std::fflush(g_file);
}

void Stamp(char* out, std::size_t size) {
    const DWORD now = GetTickCount() - g_started;
    std::snprintf(out, size, "%8lu ms  ", static_cast<unsigned long>(now));
}

// Names the module containing `address` as "module.exe+0x1234"; a raw address alone is
// useless after the process is gone.
std::string Where(uintptr_t address) {
    char buffer[256]{};
    HMODULE modules[256]{};
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) {
        const DWORD count = needed / sizeof(HMODULE);
        for (DWORD i = 0; i < count; ++i) {
            MODULEINFO info{};
            if (!GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info))) {
                continue;
            }
            const uintptr_t base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
            if (address >= base && address < base + info.SizeOfImage) {
                char name[MAX_PATH]{};
                GetModuleBaseNameA(GetCurrentProcess(), modules[i], name, MAX_PATH);
                std::snprintf(buffer, sizeof(buffer), "%s+0x%llX", name,
                              static_cast<unsigned long long>(address - base));
                return buffer;
            }
        }
    }
    std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(address));
    return buffer;
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* info) {
    char line[512]{};
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        const EXCEPTION_RECORD& record = *info->ExceptionRecord;
        std::snprintf(line, sizeof(line), "CRASH exception 0x%08lX at %s\n",
                      static_cast<unsigned long>(record.ExceptionCode),
                      Where(reinterpret_cast<uintptr_t>(record.ExceptionAddress)).c_str());
        WriteRaw(line);
        if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
            record.NumberParameters >= 2) {
            const char* how = record.ExceptionInformation[0] == 0   ? "read"
                              : record.ExceptionInformation[0] == 1 ? "write"
                                                                    : "execute";
            std::snprintf(line, sizeof(line), "CRASH access violation: %s at 0x%llX\n", how,
                          static_cast<unsigned long long>(record.ExceptionInformation[1]));
            WriteRaw(line);
        }
    } else {
        WriteRaw("CRASH unhandled exception with no record\n");
    }

    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }

    if (!IsDebuggerPresent() && g_pathWide[0] != L'\0') {
        wchar_t message[900]{};
        std::swprintf(message, 900,
                      L"Roblox External stopped with an error.\n\n"
                      L"The log next to the exe says where:\n%ls\n\n"
                      L"Send me that file.",
                      g_pathWide);
        MessageBoxW(nullptr, message, L"Roblox External", MB_OK | MB_ICONERROR | MB_TOPMOST);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void OnTerminate() {
    WriteRaw("CRASH std::terminate called (uncaught exception or noexcept violation)\n");
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    if (!IsDebuggerPresent()) {
        MessageBoxW(nullptr, L"Roblox External hit an uncaught C++ exception. See the log.",
                    L"Roblox External", MB_OK | MB_ICONERROR | MB_TOPMOST);
    }
    std::abort();
}

}  // namespace

namespace CrashLog {

std::string Path() { return g_path; }

void Init() {
    g_started = GetTickCount();

    wchar_t exe[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    std::wstring directory;
    if (length != 0 && length < std::size(exe)) {
        std::wstring full(exe, length);
        const std::size_t slash = full.find_last_of(L"\\/");
        if (slash != std::wstring::npos) directory = full.substr(0, slash + 1);
    }
    if (directory.empty()) directory = L".\\";

    const std::wstring file = directory + L"roblox_external_crash.log";
    // Keep the previous run instead of truncating it. The log used to be opened "wb", so starting
    // the tool once after a crash (or running --diag) destroyed the only record of where the last
    // run stopped. The older file is rotated once; a second start does not overwrite .prev.
    const std::wstring previous = directory + L"roblox_external_crash.prev.log";
    const std::wstring keep = directory + L"roblox_external_crash.prev2.log";
    DeleteFileW(keep.c_str());
    MoveFileW(previous.c_str(), keep.c_str());
    MoveFileW(file.c_str(), previous.c_str());
    g_pathWideLength = file.size();
    std::wcsncpy(g_pathWide, file.c_str(), std::size(g_pathWide) - 1);

    char narrow[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, file.c_str(), -1, narrow, sizeof(narrow), nullptr, nullptr);
    g_path = narrow;

    g_file = _wfopen(file.c_str(), L"wb");
    if (g_file == nullptr) return;  // read-only folder: the message box still fires

    SYSTEMTIME time{};
    GetLocalTime(&time);
    char header[512]{};
    std::snprintf(header, sizeof(header),
                  "roblox-external crash log\n"
                  "%04u-%02u-%02u %02u:%02u:%02u\n"
                  "exe    : %s\n"
                  "pid    : %lu  (arch %s)\n"
                  "table  : %s\n"
                  "source : %s\n\n",
                  time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
                  narrow, static_cast<unsigned long>(GetCurrentProcessId()),
                  sizeof(void*) == 8 ? "x64" : "x86", RbxOffsets::kActiveBuild.c_str(),
                  RbxOffsets::kTableSource.c_str());
    WriteRaw(header);

    SetUnhandledExceptionFilter(OnUnhandledException);
    std::set_terminate(OnTerminate);
}

void Note(const char* text) {
    if (text == nullptr) return;
    char stamp[32]{};
    Stamp(stamp, sizeof(stamp));
    WriteRaw(stamp);
    WriteRaw(text);
    WriteRaw("\n");
}

void Notef(const char* format, ...) {
    if (format == nullptr) return;
    char text[768]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    Note(text);
}

}  // namespace CrashLog
