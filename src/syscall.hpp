#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>

// Direct-syscall memory transport.
//
// This is the mechanism the reference client (Matcha) uses for every silent-aim write, measured
// live on app.exe: three instructions per call,
//
//     mov r10, rcx
//     mov eax, <service number>
//     jmp ntdll's `syscall`
//
// so no exported ntdll/Win32 entry point is ever entered. A breakpoint on NtWriteVirtualMemory
// cannot fire, and an IAT/API hook installed by the game sees nothing. This class reproduces the
// same three instructions inside a callable stub page we own:
//
//     mov r10, rcx ; mov eax, <ssn> ; syscall ; ret
//
// The service numbers are read out of the running ntdll's own export stubs (`4C 8B D1 B8 <ssn>`)
// instead of being hardcoded, so a different Windows build does not silently call the wrong
// service. If a stub is hooked or the export cannot be parsed, Resolve() reports it and every
// read/write falls back to the ordinary Win32 call - the tool keeps working, it just stops being
// syscall-only.
//
// What this is not: it is not a bypass and it does not hide the writes from the kernel. A process
// that watches for syscalls, an ETW provider on the syscall layer, or a game with an anti-cheat
// driver still sees the memory operations. It removes exactly the user-mode API surface Matcha
// also removes, and nothing more.
class DirectSyscall {
public:
    DirectSyscall() = default;
    ~DirectSyscall();

    DirectSyscall(const DirectSyscall&) = delete;
    DirectSyscall& operator=(const DirectSyscall&) = delete;

    // Resolves the two service numbers, allocates the stub page and proves it with a read/write of
    // this process's own memory. Safe to call once; repeated calls are no-ops. `note` receives a
    // short human-readable result on failure (and a one-line summary on success).
    bool Init(std::string& note);

    bool Ready() const { return m_ready; }
    const std::string& Status() const { return m_status; }

    // Service numbers as resolved from ntdll, or 0 when unresolved.
    uint32_t ReadSsn() const { return m_readSsn; }
    uint32_t WriteSsn() const { return m_writeSsn; }

    bool Read(HANDLE process, uintptr_t address, void* out, std::size_t size) const;
    bool Write(HANDLE process, uintptr_t address, const void* data, std::size_t size) const;

    // Reads and writes this process's own memory through the stub and compares the bytes. Cheap
    // and side-effect free except for one 4 KB page that is released again before returning.
    bool SelfTest(std::string& report);

    unsigned long Reads() const { return m_reads.load(std::memory_order_relaxed); }
    unsigned long Writes() const { return m_writes.load(std::memory_order_relaxed); }

private:
    bool BuildStub(uint32_t ssn, std::size_t slot);
    void Release();

    void* m_page = nullptr;          // one executable page holding the stubs
    void* m_readStub = nullptr;      // mov r10,rcx ; mov eax,ssn ; syscall ; ret
    void* m_writeStub = nullptr;
    uint32_t m_readSsn = 0;
    uint32_t m_writeSsn = 0;
    bool m_ready = false;
    std::string m_status = "not initialised";
    mutable std::atomic<unsigned long> m_reads{0};
    mutable std::atomic<unsigned long> m_writes{0};
};
