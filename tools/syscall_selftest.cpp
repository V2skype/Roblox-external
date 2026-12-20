// Standalone proof that the direct-syscall transport in src/syscall.cpp works on this Windows
// build: resolves the service numbers from the live ntdll, builds the stub page, performs a
// read/write round trip through it and checks that a bad address is refused.
//
// Build (from the repository root, Developer Command Prompt or the vcvars64 environment):
//   cl /nologo /std:c++20 /EHsc /O2 /I src tools/syscall_selftest.cpp src/syscall.cpp /Fe:syscall_selftest.exe
#include "syscall.hpp"

#include <cstdio>

int main() {
    DirectSyscall syscalls;
    std::string note;
    const bool ok = syscalls.Init(note);
    std::printf("init      : %s\n", ok ? "ok" : "FAILED");
    std::printf("status    : %s\n", note.c_str());
    std::printf("NtReadVirtualMemory  ssn : 0x%X\n", syscalls.ReadSsn());
    std::printf("NtWriteVirtualMemory ssn : 0x%X\n", syscalls.WriteSsn());
    if (!ok) return 1;

    std::string report;
    const bool selftest = syscalls.SelfTest(report);
    std::printf("self-test : %s (%s)\n", selftest ? "ok" : "FAILED", report.c_str());
    std::printf("calls     : %lu reads, %lu writes\n", syscalls.Reads(), syscalls.Writes());
    return selftest ? 0 : 2;
}
