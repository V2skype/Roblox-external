#include "target.hpp"

#include "kernel.hpp"

#include <psapi.h>
#include <tlhelp32.h>

#include <array>
#include <iterator>
#include <utility>

namespace {

DWORD FindProcessId(const std::wstring& exeName) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD pid = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exeName.c_str()) == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

bool ProcessExists(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == pid) {
                found = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

struct WindowSearch {
    DWORD pid = 0;
    HWND best = nullptr;
    LONG bestArea = 0;
};

BOOL CALLBACK EnumWindowProc(HWND window, LPARAM parameter) {
    auto* search = reinterpret_cast<WindowSearch*>(parameter);

    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search->pid) return TRUE;
    if (!IsWindowVisible(window)) return TRUE;
    if (GetWindow(window, GW_OWNER) != nullptr) return TRUE;

    RECT client{};
    if (!GetClientRect(window, &client)) return TRUE;
    const LONG area = (client.right - client.left) * (client.bottom - client.top);
    if (area < 160 * 120) return TRUE;

    if (area > search->bestArea) {
        search->bestArea = area;
        search->best = window;
    }
    return TRUE;
}

HWND FindMainWindow(DWORD pid) {
    WindowSearch search;
    search.pid = pid;
    EnumWindows(EnumWindowProc, reinterpret_cast<LPARAM>(&search));
    return search.best;
}

}  // namespace

bool IsGameForeground(HWND window) {
    if (window == nullptr) return false;
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) return false;
    if (foreground == window) return true;
    if (GetAncestor(foreground, GA_ROOT) == GetAncestor(window, GA_ROOT)) return true;
    DWORD foregroundPid = 0;
    DWORD windowPid = 0;
    GetWindowThreadProcessId(foreground, &foregroundPid);
    GetWindowThreadProcessId(window, &windowPid);
    return foregroundPid != 0 && foregroundPid == windowPid;
}

void Target::SetProcessName(std::wstring name) {
    if (name == m_status.processName) return;
    Reset();
    m_status.processName = std::move(name);
}

void Target::Reset() {
    CloseHandleIfOpen();
    const std::wstring keepName = m_status.processName;
    m_status = TargetStatus{};
    m_status.processName = keepName;
    m_nextOpenAttempt = {};
}

void Target::Refresh() {
    if (m_status.pid != 0 && !ProcessExists(m_status.pid)) {
        Reset();
    }

    if (m_status.pid == 0) {
        m_status.pid = FindProcessId(m_status.processName);
        m_status.processFound = m_status.pid != 0;
        if (!m_status.processFound) return;
        m_nextOpenAttempt = {};
    }

    if (m_status.window == nullptr || !IsWindow(m_status.window)) {
        m_status.window = FindMainWindow(m_status.pid);
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_process == nullptr && now >= m_nextOpenAttempt) {
        OpenTargetHandle();
        m_nextOpenAttempt = now + std::chrono::seconds(5);
    }

    const bool kernelOpen = m_kernel != nullptr && m_kernel->IsOpen();
    m_status.kernelOpen = kernelOpen;

    // Module base: through the loader when a handle is there, through the driver when it is not.
    // Only the second path matters for kernel mode - a handle based EnumProcessModules is exactly
    // what a protected client refuses.
    if (m_status.moduleKnown) {
        // already resolved this session
    } else if (m_process != nullptr) {
        QueryModules();
    } else if (kernelOpen) {
        QueryModulesViaKernel();
    }

    if (m_status.moduleKnown && !m_status.readProbeAttempted) ProbeRead();

    if (m_status.imagePath.empty() && m_process != nullptr) {
        wchar_t path[1024]{};
        DWORD length = static_cast<DWORD>(std::size(path));
        if (QueryFullProcessImageNameW(m_process, 0, path, &length)) {
            m_status.imagePath.assign(path, length);
        }
    }

    UpdateTransport();
}

void Target::UpdateTransport() {
    const bool kernelOpen = m_kernel != nullptr && m_kernel->IsOpen();
    m_status.kernelOpen = kernelOpen;
    // A driver without kCapBase cannot replace the loader query, so the kernel path stays dark and
    // the handle path carries the session. Nothing is assumed from IsOpen() alone.
    m_status.memoryViaKernel = kernelOpen && m_status.moduleKnown && m_kernel->CanRead();
    m_status.writeViaKernel = kernelOpen && m_status.moduleKnown && m_kernel->CanWrite();
    m_status.memoryAvailable = m_status.handleGranted || m_status.memoryViaKernel;
}

void Target::QueryModulesViaKernel() {
    if (m_kernel == nullptr || !m_kernel->IsOpen() || m_status.pid == 0) return;
    if (!m_kernel->CanQueryBase()) {
        m_status.kernelError = m_kernel->Message();
        return;
    }

    uintptr_t base = 0;
    std::size_t size = 0;
    if (!m_kernel->QueryBase(m_status.pid, base, size)) {
        m_status.kernelError = m_kernel->LastError();
        // Throttled by the caller's five second reopen timer; no separate retry state needed.
        return;
    }

    m_status.kernelModuleBase = base;
    m_status.kernelModuleSize = size;
    m_status.moduleBase = base;
    m_status.moduleSize = size;
    m_status.moduleError = 0;
    m_status.moduleKnown = true;
    m_status.kernelError.clear();
}

void Target::OpenTargetHandle() {
    const DWORD readAccess = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ;
    const DWORD writeAccess = readAccess | PROCESS_VM_WRITE | PROCESS_VM_OPERATION;

    m_process = OpenProcess(writeAccess, FALSE, m_status.pid);
    if (m_process != nullptr) {
        m_status.handleGranted = true;
        m_status.writeGranted = true;
        m_status.openError = 0;
        m_status.writeError = 0;
    } else {
        m_status.writeError = GetLastError();
        m_process = OpenProcess(readAccess, FALSE, m_status.pid);
        if (m_process != nullptr) {
            m_status.handleGranted = true;
            m_status.writeGranted = false;
            m_status.openError = 0;
        } else {
            m_status.handleGranted = false;
            m_status.writeGranted = false;
            m_status.openError = GetLastError();
        }
    }
}

void Target::QueryModules() {
    m_status.moduleError = 0;
    m_status.moduleKnown = false;

    std::array<HMODULE, 1024> modules{};
    DWORD needed = 0;
    if (!EnumProcessModulesEx(m_process, modules.data(),
                              static_cast<DWORD>(modules.size() * sizeof(HMODULE)),
                              &needed, LIST_MODULES_64BIT)) {
        m_status.moduleError = GetLastError();
        return;
    }
    if (needed == 0 || needed > modules.size() * sizeof(HMODULE)) {
        m_status.moduleError = ERROR_PARTIAL_COPY;
        return;
    }

    MODULEINFO info{};
    if (!GetModuleInformation(m_process, modules[0], &info, sizeof(info))) {
        m_status.moduleError = GetLastError();
        return;
    }

    m_status.moduleBase = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
    m_status.moduleSize = info.SizeOfImage;
    m_status.moduleKnown = m_status.moduleBase != 0;

    if (m_status.imagePath.empty()) {
        wchar_t path[1024]{};
        const DWORD length = GetModuleFileNameExW(m_process, modules[0], path,
                                                  static_cast<DWORD>(std::size(path)));
        if (length != 0 && length < std::size(path)) {
            m_status.imagePath.assign(path, length);
        }
    }
}

void Target::ProbeRead() {
    m_status.readProbeAttempted = true;
    m_status.readProbeOk = false;
    m_status.readError = 0;

    if (!m_status.moduleKnown) return;

    std::array<unsigned char, 2> header{};
    if (m_kernel != nullptr && m_kernel->IsOpen() && m_kernel->CanRead()) {
        if (!m_kernel->Read(m_status.pid, m_status.moduleBase, header.data(), header.size())) {
            m_status.readError = ERROR_PARTIAL_COPY;
            return;
        }
    } else {
        if (m_process == nullptr) return;
        SIZE_T read = 0;
        if (!ReadProcessMemory(m_process, reinterpret_cast<LPCVOID>(m_status.moduleBase),
                               header.data(), header.size(), &read) ||
            read != header.size()) {
            m_status.readError = GetLastError();
            return;
        }
    }
    m_status.readProbeOk = header[0] == 'M' && header[1] == 'Z';
}

void Target::CloseHandleIfOpen() {
    if (m_process != nullptr) {
        CloseHandle(m_process);
        m_process = nullptr;
    }
}

bool Target::ReadMemory(uintptr_t address, void* out, std::size_t size) const {
    if (address == 0 || out == nullptr) return false;
    if (size == 0 || size > 1024 * 1024) return false;

    if (m_kernel != nullptr && m_kernel->IsOpen() && m_kernel->CanRead() && m_status.pid != 0) {
        return m_kernel->Read(m_status.pid, address, out, size);
    }
    if (m_process == nullptr) return false;

    SIZE_T read = 0;
    if (!ReadProcessMemory(m_process, reinterpret_cast<LPCVOID>(address), out, size, &read)) {
        return false;
    }
    return read == size;
}
