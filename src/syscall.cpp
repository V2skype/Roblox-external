#include "syscall.hpp"

#include <cstdio>
#include <cstring>

namespace {

using NtReadVirtualMemoryFn = LONG(NTAPI*)(HANDLE, void*, void*, SIZE_T, SIZE_T*);
using NtWriteVirtualMemoryFn = LONG(NTAPI*)(HANDLE, void*, const void*, SIZE_T, SIZE_T*);

// One 16-byte slot per service: 3 + 5 + 2 + 1 = 11 bytes of code, padded so the stubs stay
// 16-byte aligned like the ones in ntdll.
constexpr std::size_t kStubSlot = 16;
constexpr std::size_t kStubBytes = 11;

bool ReadU32(const unsigned char* at, uint32_t& value) {
    std::memcpy(&value, at, sizeof(value));
    return true;
}

// Reads the service number out of the export's own stub. Every ntdll service stub on this Windows
// generation starts with `4C 8B D1 B8` (`mov r10, rcx` / `mov eax, imm32`); when the bytes are not
// that, the export is hooked or the layout changed and the caller must NOT guess a number.
bool ExportServiceNumber(const char* wanted, uint32_t& ssn, std::string& why) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        why = "ntdll.dll is not loaded";
        return false;
    }
    const auto* base = reinterpret_cast<const unsigned char*>(ntdll);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        why = "ntdll has no DOS header";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        why = "ntdll has no PE32+ header";
        return false;
    }
    const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (directory.VirtualAddress == 0 || directory.VirtualAddress >= imageSize) {
        why = "ntdll has no export directory";
        return false;
    }
    const auto* exports =
        reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
    const DWORD nameCount = exports->NumberOfNames;
    if (nameCount == 0 || nameCount > 0x10000 || exports->NumberOfFunctions == 0) {
        why = "ntdll export table looks wrong";
        return false;
    }
    const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
    const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
    const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);

    for (DWORD index = 0; index < nameCount; ++index) {
        if (names[index] >= imageSize) continue;
        const char* name = reinterpret_cast<const char*>(base + names[index]);
        if (std::strcmp(name, wanted) != 0) continue;
        const WORD ordinal = ordinals[index];
        if (ordinal >= exports->NumberOfFunctions) {
            why = "export ordinal out of range";
            return false;
        }
        const DWORD rva = functions[ordinal];
        if (rva == 0 || rva + 8 >= imageSize) {
            why = "export points outside the image";
            return false;
        }
        const unsigned char* stub = base + rva;
        if (stub[0] == 0x4C && stub[1] == 0x8B && stub[2] == 0xD1 && stub[3] == 0xB8) {
            uint32_t value = 0;
            ReadU32(stub + 4, value);
            if (value == 0 || value > 0x2000) {
                why = "service number out of range";
                return false;
            }
            ssn = value;
            return true;
        }
        why = std::string(wanted) + " does not start with mov r10, rcx / mov eax, imm32 (hooked?)";
        return false;
    }
    why = std::string(wanted) + " is not exported";
    return false;
}

}  // namespace

DirectSyscall::~DirectSyscall() { Release(); }

bool DirectSyscall::BuildStub(uint32_t ssn, std::size_t slot) {
    if (m_page == nullptr) return false;
    auto* code = static_cast<unsigned char*>(m_page) + slot * kStubSlot;
    std::size_t at = 0;
    code[at++] = 0x4C;  // mov r10, rcx
    code[at++] = 0x8B;
    code[at++] = 0xD1;
    code[at++] = 0xB8;  // mov eax, imm32
    std::memcpy(code + at, &ssn, sizeof(ssn));
    at += sizeof(ssn);
    code[at++] = 0x0F;  // syscall
    code[at++] = 0x05;
    code[at++] = 0xC3;  // ret
    if (at != kStubBytes) return false;
    for (std::size_t pad = at; pad < kStubSlot; ++pad) code[pad] = 0xCC;  // int3 never reached
    FlushInstructionCache(GetCurrentProcess(), code, kStubSlot);
    return true;
}

void DirectSyscall::Release() {
    if (m_page != nullptr) {
        VirtualFree(m_page, 0, MEM_RELEASE);
        m_page = nullptr;
    }
    m_readStub = nullptr;
    m_writeStub = nullptr;
    m_ready = false;
}

bool DirectSyscall::Init(std::string& note) {
    if (m_ready) {
        note = m_status;
        return true;
    }
    std::string readWhy;
    std::string writeWhy;
    if (!ExportServiceNumber("NtReadVirtualMemory", m_readSsn, readWhy)) {
        m_status = "direct syscalls unavailable: " + readWhy;
        note = m_status;
        return false;
    }
    if (!ExportServiceNumber("NtWriteVirtualMemory", m_writeSsn, writeWhy)) {
        m_status = "direct syscalls unavailable: " + writeWhy;
        note = m_status;
        return false;
    }
    m_page = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (m_page == nullptr) {
        m_status = "direct syscalls unavailable: stub page could not be allocated";
        note = m_status;
        return false;
    }
    if (!BuildStub(m_readSsn, 0) || !BuildStub(m_writeSsn, 1)) {
        Release();
        m_status = "direct syscalls unavailable: stub could not be written";
        note = m_status;
        return false;
    }
    m_readStub = static_cast<unsigned char*>(m_page) + 0 * kStubSlot;
    m_writeStub = static_cast<unsigned char*>(m_page) + 1 * kStubSlot;
    m_ready = true;

    std::string report;
    if (!SelfTest(report)) {
        Release();
        m_status = "direct syscalls unavailable: " + report;
        note = m_status;
        return false;
    }

    char text[192];
    std::snprintf(text, sizeof(text),
                  "direct syscalls ready: NtReadVirtualMemory 0x%X, NtWriteVirtualMemory 0x%X "
                  "(own stub page, %s)",
                  m_readSsn, m_writeSsn, report.c_str());
    m_status = text;
    note = m_status;
    return true;
}

bool DirectSyscall::Read(HANDLE process, uintptr_t address, void* out, std::size_t size) const {
    if (!m_ready || m_readStub == nullptr || process == nullptr || out == nullptr || size == 0)
        return false;
    SIZE_T done = 0;
    const auto call = reinterpret_cast<NtReadVirtualMemoryFn>(m_readStub);
    const LONG status =
        call(process, reinterpret_cast<void*>(address), out, static_cast<SIZE_T>(size), &done);
    if (status < 0 || done != size) return false;
    m_reads.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool DirectSyscall::Write(HANDLE process, uintptr_t address, const void* data,
                          std::size_t size) const {
    if (!m_ready || m_writeStub == nullptr || process == nullptr || data == nullptr || size == 0)
        return false;
    SIZE_T done = 0;
    const auto call = reinterpret_cast<NtWriteVirtualMemoryFn>(m_writeStub);
    const LONG status =
        call(process, reinterpret_cast<void*>(address), data, static_cast<SIZE_T>(size), &done);
    if (status < 0 || done != size) return false;
    m_writes.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool DirectSyscall::SelfTest(std::string& report) {
    if (!m_ready) {
        report = "stubs are not built";
        return false;
    }
    void* buffer = VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (buffer == nullptr) {
        report = "test page could not be allocated";
        return false;
    }
    const uint64_t pattern = 0x5150E1D3A5A5C3C3ull;
    uint64_t readBack = 0;
    const HANDLE self = GetCurrentProcess();
    const bool wrote = Write(self, reinterpret_cast<uintptr_t>(buffer), &pattern, sizeof(pattern));
    const bool read = Read(self, reinterpret_cast<uintptr_t>(buffer), &readBack, sizeof(readBack));
    // A write to a non-canonical address must fail: proof the call is really going to the kernel
    // rather than being short-circuited somewhere in our own stub page.
    const uint64_t junk = 1;
    const bool refused = !Write(self, 0x1ull, &junk, sizeof(junk));
    VirtualFree(buffer, 0, MEM_RELEASE);
    if (!wrote || !read || readBack != pattern) {
        char text[160];
        std::snprintf(text, sizeof(text),
                      "stub round trip failed (write %s, read %s, value 0x%llX)", wrote ? "ok" : "no",
                      read ? "ok" : "no", static_cast<unsigned long long>(readBack));
        report = text;
        return false;
    }
    if (!refused) {
        report = "the stub accepted a write to address 1, so it is not calling the kernel";
        return false;
    }
    char text[96];
    std::snprintf(text, sizeof(text), "round trip verified, bad address rejected");
    report = text;
    return true;
}
