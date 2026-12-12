#include "core.hpp"

#include <tlhelp32.h>

#include <cstdio>
#include <vector>

namespace Loader {
namespace {

std::wstring ExePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return {};
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        if (path.size() > 32768) return {};
        path.resize(path.size() * 2);
    }
}

std::wstring ParentOf(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return path.substr(0, slash);
}

std::wstring Join(const std::wstring& dir, const wchar_t* name) {
    if (dir.empty()) return name;
    return dir + L"\\" + name;
}

}  // namespace

std::wstring Directory() { return ParentOf(ExePath()); }

std::wstring OverlayPath() {
    const std::wstring path = Join(Directory(), L"roblox_external.exe");
    if (path.empty()) return {};
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return {};
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return {};
    return path;
}

DWORD RunningOverlayPid() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    DWORD pid = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"roblox_external.exe") == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

SpawnResult SpawnOverlay(Mode mode) {
    SpawnResult result;
    const std::wstring exe = OverlayPath();
    if (exe.empty()) {
        result.error = ERROR_FILE_NOT_FOUND;
        result.message = L"roblox_external.exe is missing next to this launcher";
        return result;
    }

    const DWORD running = RunningOverlayPid();
    if (running != 0) {
        result.ok = true;
        result.pid = running;
        result.message = L"already running (pid " + std::to_wstring(running) + L")";
        return result;
    }

    // CreateProcessW may modify this buffer, so it must be writable storage of its own.
    std::wstring command = L"\"" + exe + L"\" --mode ";
    command += (mode == Mode::Kernel) ? L"kernel" : L"usermode";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring dir = ParentOf(exe);

    const BOOL created = CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, FALSE, 0,
                                        nullptr, dir.empty() ? nullptr : dir.c_str(), &startup,
                                        &process);
    if (!created) {
        result.error = GetLastError();
        result.message = L"CreateProcess failed (error " + std::to_wstring(result.error) + L")";
        return result;
    }

    result.ok = true;
    result.pid = process.dwProcessId;
    result.message = L"launched (pid " + std::to_wstring(process.dwProcessId) + L")";
    // The overlay owns its lifetime; the loader's handles are only needed to report the pid.
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}

namespace Driver {

ProbeResult Probe() {
    ProbeResult result;

    const HANDLE device = CreateFileW(kDeviceName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        result.error = GetLastError();
        if (result.error == ERROR_FILE_NOT_FOUND || result.error == ERROR_PATH_NOT_FOUND) {
            result.message = L"kernel driver not loaded";
        } else if (result.error == ERROR_ACCESS_DENIED) {
            result.message = L"kernel driver present but access denied (run as admin)";
        } else {
            result.message =
                L"kernel driver open failed (error " + std::to_wstring(result.error) + L")";
        }
        return result;
    }

    PingRequest request{};
    PingReply reply{};
    DWORD returned = 0;
    const BOOL sent = DeviceIoControl(device, kIoctlPing, &request, sizeof(request), &reply,
                                      sizeof(reply), &returned, nullptr);
    if (!sent) {
        result.error = GetLastError();
        result.message =
            L"kernel driver did not answer the ping (error " + std::to_wstring(result.error) + L")";
        CloseHandle(device);
        return result;
    }

    if (returned < sizeof(reply) || reply.magic != kReplyMagic) {
        result.error = ERROR_INVALID_DATA;
        result.message = L"device \\.\\Illuminati is not this driver (bad reply magic)";
        CloseHandle(device);
        return result;
    }
    if (reply.version < kProtocolVersion) {
        result.error = ERROR_INVALID_DATA;
        result.message = L"kernel driver protocol v" + std::to_wstring(reply.version) +
                         L" is older than v" + std::to_wstring(kProtocolVersion);
        CloseHandle(device);
        return result;
    }

    result.present = true;
    result.version = reply.version;
    result.capabilities = reply.capabilities;
    result.message = L"kernel driver v" + std::to_wstring(reply.version) + L" ready";
    if ((reply.capabilities & kCapRead) == 0 || (reply.capabilities & kCapWrite) == 0) {
        result.message += L" (no read+write capability)";
    }
    // Without the base query the overlay can read through the driver but still needs a process
    // handle to find the module, so kernel mode is not handle-free on that driver.
    if ((reply.capabilities & kCapBase) == 0) {
        result.message += L" (no base query: a target handle is still required)";
    }
    CloseHandle(device);
    return result;
}

}  // namespace Driver

}  // namespace Loader
