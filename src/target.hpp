#pragma once

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

class KernelMemory;

// True when `window` (the game window found for the client process) is the foreground window in
// any of the forms Windows reports it: the exact HWND, a child/owner sharing the same root, or
// another top-level window of the same process (the client creates more than one).
bool IsGameForeground(HWND window);

struct TargetStatus {
    std::wstring processName = L"RobloxPlayerBeta.exe";
    bool processFound = false;
    DWORD pid = 0;
    HWND window = nullptr;

    bool handleGranted = false;
    DWORD openError = 0;
    bool writeGranted = false;
    DWORD writeError = 0;
    std::wstring imagePath;

    bool moduleKnown = false;
    uintptr_t moduleBase = 0;
    std::size_t moduleSize = 0;
    DWORD moduleError = 0;

    bool readProbeAttempted = false;
    bool readProbeOk = false;
    DWORD readError = 0;

    // Kernel transport. `memoryViaKernel` means the module base came from the driver and it can
    // read, so the chain resolves with no process handle at all. Every consumer that used to ask
    // "is a handle granted" asks "can we reach the process" instead, through the two helpers below.
    bool kernelOpen = false;
    bool memoryViaKernel = false;
    bool writeViaKernel = false;
    uintptr_t kernelModuleBase = 0;
    std::size_t kernelModuleSize = 0;
    std::wstring kernelError;

    bool memoryAvailable = false;

    bool CanRead() const { return memoryAvailable; }
    bool CanWrite() const { return writeGranted || (writeViaKernel && memoryAvailable); }
    const wchar_t* Transport() const {
        return memoryViaKernel ? L"kernel" : (handleGranted ? L"handle" : L"none");
    }
};

class Target {
public:
    // Must be called before the first Refresh. The pointer is not owned here.
    void SetKernel(KernelMemory* kernel) { m_kernel = kernel; }

    // "Can this process be reached at all", via handle or driver. Use these for gating instead of
    // reading handleGranted, which is only one of the two transports.
    bool CanReadProcess() const { return m_status.memoryAvailable; }
    bool CanWriteProcess() const {
        return m_status.writeGranted || (m_status.writeViaKernel && m_status.memoryAvailable);
    }

    void SetProcessName(std::wstring name);
    void Refresh();
    void Reset();

    const TargetStatus& Status() const { return m_status; }

    HANDLE ProcessHandle() const { return m_process; }
    uintptr_t ModuleBase() const { return m_status.moduleBase; }
    std::size_t ModuleSize() const { return m_status.moduleSize; }

    bool ReadMemory(uintptr_t address, void* out, std::size_t size) const;

    template <typename T>
    bool Read(uintptr_t address, T& value) const {
        return ReadMemory(address, &value, sizeof(T));
    }

private:
    void OpenTargetHandle();
    void QueryModules();
    void QueryModulesViaKernel();
    void ProbeRead();
    void CloseHandleIfOpen();
    void UpdateTransport();

    TargetStatus m_status;
    HANDLE m_process = nullptr;
    KernelMemory* m_kernel = nullptr;
    std::chrono::steady_clock::time_point m_nextOpenAttempt{};
};
