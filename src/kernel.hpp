#pragma once

// Overlay-side client for the optional ILLUMINATI kernel driver (protocol in kernel_proto.hpp).
//
// When it is open, Game routes every read and write through it instead of
// ReadProcessMemory/WriteProcessMemory. Nothing else changes: the same address checks, the same
// read pacing, the same write journal. If the device is absent the loader does not offer kernel
// mode at all, so this class is only ever opened after a successful probe.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

class KernelMemory {
public:
    ~KernelMemory();

    // Opens \\.\Illuminati and validates it with one ping. `message` always explains the result.
    bool Open();
    void Close();
    bool IsOpen() const { return m_device != INVALID_HANDLE_VALUE; }
    uint32_t Capabilities() const { return m_capabilities; }
    uint32_t Version() const { return m_version; }
    const std::wstring& Message() const { return m_message; }

    // What the driver said it can do, so callers gate on the driver rather than on a guess.
    bool CanRead() const { return (m_capabilities & 1u) != 0; }    // kCapRead
    bool CanWrite() const { return (m_capabilities & 2u) != 0; }   // kCapWrite
    bool CanQueryBase() const { return (m_capabilities & 4u) != 0; }  // kCapBase

    // pid must match the target the caller resolved; the driver maps the caller's own view of the
    // process, so a stale pid is refused rather than silently reading another process.
    bool Read(DWORD pid, uintptr_t address, void* out, std::size_t size) const;
    bool Write(DWORD pid, uintptr_t address, const void* data, std::size_t size) const;

    // Main module base and SizeOfImage of `pid`, straight from the kernel, so the overlay can
    // resolve the chain with no process handle at all. False when the driver lacks kCapBase.
    bool QueryBase(DWORD pid, uintptr_t& base, std::size_t& size);

    // Reason for the most recent refused call. Cleared by a successful one.
    const std::wstring& LastError() const { return m_lastError; }

private:
    HANDLE m_device = INVALID_HANDLE_VALUE;
    uint32_t m_version = 0;
    uint32_t m_capabilities = 0;
    std::wstring m_message;
    mutable std::wstring m_lastError;
};
