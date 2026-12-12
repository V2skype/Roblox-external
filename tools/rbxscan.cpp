#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace {

struct Process {
    HANDLE handle = nullptr;
    DWORD pid = 0;
    uintptr_t moduleBase = 0;
    std::size_t moduleSize = 0;
    std::wstring modulePath;
};

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

DWORD FindPid(const std::wstring& name) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD pid = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, name.c_str()) == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

bool Open(Process& process, const std::wstring& target) {
    bool numeric = !target.empty();
    for (wchar_t c : target) {
        if (c < L'0' || c > L'9') { numeric = false; break; }
    }

    if (numeric) {
        process.pid = static_cast<DWORD>(_wtoi(target.c_str()));
    } else {
        std::wstring name = target;
        if (name.find(L'.') == std::wstring::npos) name += L".exe";
        process.pid = FindPid(name);
    }
    if (process.pid == 0) {
        std::printf("process not found\n");
        return false;
    }

    process.handle = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
                                     PROCESS_VM_WRITE | PROCESS_VM_OPERATION,
                                 FALSE, process.pid);
    if (process.handle == nullptr) {
        std::printf("write handle denied (%lu), retrying read-only\n", GetLastError());
        process.handle = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, process.pid);
    }
    if (process.handle == nullptr) {
        std::printf("OpenProcess failed: %lu\n", GetLastError());
        return false;
    }

    HMODULE modules[1024]{};
    DWORD needed = 0;
    if (EnumProcessModulesEx(process.handle, modules, sizeof(modules), &needed, LIST_MODULES_64BIT)) {
        MODULEINFO info{};
        if (GetModuleInformation(process.handle, modules[0], &info, sizeof(info))) {
            process.moduleBase = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
            process.moduleSize = info.SizeOfImage;
        }
        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameExW(process.handle, modules[0], path, MAX_PATH)) {
            process.modulePath = path;
        }
    }

    std::printf("pid           : %lu\n", process.pid);
    std::printf("module path   : %s\n", Narrow(process.modulePath).c_str());
    std::printf("module base   : 0x%llX\n", static_cast<unsigned long long>(process.moduleBase));
    std::printf("module size   : %zu\n", process.moduleSize);
    return true;
}

bool IsModulePointer(const Process& process, uint64_t value) {
    return value >= process.moduleBase && value < process.moduleBase + process.moduleSize;
}

bool ReadBytes(const Process& process, uintptr_t address, void* out, std::size_t size) {
    SIZE_T read = 0;
    const BOOL ok = ReadProcessMemory(process.handle, reinterpret_cast<LPCVOID>(address), out, size, &read);
    return ok != FALSE && read == size;
}

uint64_t Q(const Process& process, uintptr_t address) {
    uint64_t value = 0;
    if (!ReadBytes(process, address, &value, sizeof(value))) return 0;
    return value;
}

bool ReadStdStringAt(const Process& process, uintptr_t address, std::string& text) {
    uint64_t size = 0;
    uint64_t capacity = 0;
    if (!ReadBytes(process, address + 0x10, &size, sizeof(size))) return false;
    if (!ReadBytes(process, address + 0x18, &capacity, sizeof(capacity))) return false;
    if (size == 0 || size > 64) return false;

    uintptr_t data = address;
    if (capacity > 15) {
        uint64_t pointer = 0;
        if (!ReadBytes(process, address, &pointer, sizeof(pointer))) return false;
        data = static_cast<uintptr_t>(pointer);
    }
    char buffer[65]{};
    if (!ReadBytes(process, data, buffer, static_cast<std::size_t>(size))) return false;
    for (uint64_t i = 0; i < size; ++i) {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (c < 32 || c > 126) return false;
    }
    text.assign(buffer, static_cast<std::size_t>(size));
    return true;
}

bool ReadName(const Process& process, uintptr_t instance, std::string& name) {
    if (instance < 0x10000) return false;
    const uintptr_t container = static_cast<uintptr_t>(Q(process, instance + 0x68));
    if (container >= 0x10000 && ReadStdStringAt(process, container, name)) return true;
    if (ReadStdStringAt(process, instance + 0x68, name)) return true;
    if (ReadStdStringAt(process, instance + 0x8, name)) return true;
    return false;
}

struct Scanner {
    const Process& process;
    bool skipModule = false;
    std::size_t rawHits = 0;
    std::size_t regions = 0;

    void ForEachHit(const std::vector<unsigned char>& pattern, const std::function<bool(uintptr_t)>& onHit) {
        const std::size_t length = pattern.size();
        const std::size_t chunk = 4 * 1024 * 1024;
        std::vector<unsigned char> buffer(chunk + length + 64);

        MEMORY_BASIC_INFORMATION info{};
        for (uintptr_t address = 0;
             VirtualQueryEx(process.handle, reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == sizeof(info);
             address = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize) {

            if (info.State != MEM_COMMIT) continue;
            const DWORD protect = info.Protect;
            if ((protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) continue;
            const DWORD baseProtect = protect & 0xFF;
            const bool readable = baseProtect == PAGE_READONLY || baseProtect == PAGE_READWRITE ||
                                  baseProtect == PAGE_WRITECOPY || baseProtect == PAGE_EXECUTE_READ ||
                                  baseProtect == PAGE_EXECUTE_READWRITE || baseProtect == PAGE_EXECUTE_WRITECOPY;
            if (!readable) continue;

            const uintptr_t regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
            if (skipModule && regionBase >= process.moduleBase &&
                regionBase < process.moduleBase + process.moduleSize) {
                continue;
            }

            regions++;
            const std::size_t regionSize = info.RegionSize;
            for (std::size_t offset = 0; offset < regionSize;) {
                const std::size_t want = std::min(chunk, regionSize - offset);
                const std::size_t extra = std::min(length - 1, regionSize - offset - want);
                SIZE_T got = 0;
                const BOOL ok = ReadProcessMemory(process.handle,
                                                  reinterpret_cast<LPCVOID>(regionBase + offset),
                                                  buffer.data(), want + extra, &got);
                if (!ok || got < want) break;

                const unsigned char* begin = buffer.data();
                const unsigned char* end = begin + want;
                const unsigned char* cursor = begin;
                while (cursor + length <= end) {
                    const unsigned char* found = std::search(cursor, end, pattern.begin(), pattern.end());
                    if (found == end) break;
                    const uintptr_t hit = regionBase + offset + static_cast<std::size_t>(found - begin);
                    rawHits++;
                    if (!onHit(hit)) return;
                    cursor = found + 1;
                }
                offset += want;
            }
        }
    }
};

std::vector<unsigned char> Bytes(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    return std::vector<unsigned char>(bytes, bytes + size);
}

void CommandRegions(const Process& process) {
    MEMORY_BASIC_INFORMATION info{};
    std::size_t count = 0;
    std::size_t total = 0;
    for (uintptr_t address = 0;
         VirtualQueryEx(process.handle, reinterpret_cast<LPCVOID>(address), &info, sizeof(info)) == sizeof(info);
         address = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize) {
        if (info.State != MEM_COMMIT) continue;
        if ((info.Protect & PAGE_NOACCESS) != 0) continue;
        count++;
        total += info.RegionSize;
    }
    std::printf("committed regions: %zu, bytes: %zu (%.2f GB)\n", count, total,
                static_cast<double>(total) / (1024.0 * 1024.0 * 1024.0));
}

void CommandStr(const Process& process, const std::string& text, std::size_t limit) {
    const std::size_t length = text.size();
    Scanner scanner{process};
    scanner.skipModule = true;
    std::printf("scanning heap for \"%s\" (%zu bytes), printing up to %zu candidates\n",
                text.c_str(), length, limit);

    std::size_t printed = 0;
    scanner.ForEachHit(Bytes(text.data(), length), [&](uintptr_t hit) {
        unsigned char context[0xC0]{};
        const uintptr_t contextBase = hit - 0x60;
        if (!ReadBytes(process, contextBase, context, sizeof(context))) return true;

        const std::size_t offset = 0x60;
        const uint64_t sizeField = *reinterpret_cast<const uint64_t*>(context + offset + 0x10);
        const uint64_t capField = *reinterpret_cast<const uint64_t*>(context + offset + 0x18);
        const bool sso = sizeField == length && capField == 0x0F;

        uintptr_t vtableDistance = 0;
        for (std::size_t distance = 8; distance <= 0x58; distance += 8) {
            const uint64_t value = *reinterpret_cast<const uint64_t*>(context + offset - distance);
            if (IsModulePointer(process, value)) {
                vtableDistance = distance;
                break;
            }
        }

        if (!sso && vtableDistance == 0) return true;

        std::printf("0x%016llX  sso=%s  size=%llu cap=%llu", static_cast<unsigned long long>(hit),
                    sso ? "yes" : "no ", static_cast<unsigned long long>(sizeField),
                    static_cast<unsigned long long>(capField));
        if (vtableDistance != 0) {
            std::printf("  vtbl@-0x%zX -> base 0x%016llX", vtableDistance,
                        static_cast<unsigned long long>(hit - vtableDistance));
        }
        std::printf("\n");
        return ++printed < limit;
    });

    std::printf("regions scanned: %zu, raw hits: %zu, printed: %zu\n",
                scanner.regions, scanner.rawHits, printed);
}

void CommandDump(const Process& process, uintptr_t address, std::size_t size) {
    if (size > 4096) size = 4096;
    std::vector<unsigned char> buffer(size);
    SIZE_T got = 0;
    if (!ReadProcessMemory(process.handle, reinterpret_cast<LPCVOID>(address), buffer.data(), size, &got) || got == 0) {
        std::printf("read failed: %lu\n", GetLastError());
        return;
    }
    for (std::size_t row = 0; row < got; row += 16) {
        std::printf("0x%016llX  ", static_cast<unsigned long long>(address + row));
        for (std::size_t i = 0; i < 16; ++i) {
            if (row + i < got) std::printf("%02X ", buffer[row + i]);
            else std::printf("   ");
        }
        std::printf(" ");
        for (std::size_t i = 0; i < 16 && row + i < got; ++i) {
            const unsigned char c = buffer[row + i];
            std::printf("%c", (c >= 32 && c < 127) ? c : '.');
        }
        std::printf("\n");
    }
}

void CommandFloat(const Process& process, float value, std::size_t limit) {
    Scanner scanner{process};
    std::printf("scanning for float %g\n", value);
    std::size_t printed = 0;
    scanner.ForEachHit(Bytes(&value, sizeof(value)), [&](uintptr_t hit) {
        if ((hit & 3) != 0) return true;
        float probe = 0.0f;
        if (!ReadBytes(process, hit, &probe, sizeof(probe)) || probe != value) return true;
        std::printf("0x%016llX\n", static_cast<unsigned long long>(hit));
        return ++printed < limit;
    });
    std::printf("regions scanned: %zu, raw hits: %zu, printed: %zu\n",
                scanner.regions, scanner.rawHits, printed);
}

void CommandPtrTo(const Process& process, uintptr_t value, std::size_t limit) {
    Scanner scanner{process};
    const unsigned char pattern[8] = {
        static_cast<unsigned char>(value & 0xFF),
        static_cast<unsigned char>((value >> 8) & 0xFF),
        static_cast<unsigned char>((value >> 16) & 0xFF),
        static_cast<unsigned char>((value >> 24) & 0xFF),
        static_cast<unsigned char>((value >> 32) & 0xFF),
        static_cast<unsigned char>((value >> 40) & 0xFF),
        static_cast<unsigned char>((value >> 48) & 0xFF),
        static_cast<unsigned char>((value >> 56) & 0xFF),
    };
    std::printf("scanning for pointers to 0x%llX\n", static_cast<unsigned long long>(value));
    std::size_t printed = 0;
    scanner.ForEachHit(Bytes(pattern, sizeof(pattern)), [&](uintptr_t hit) {
        std::printf("0x%016llX\n", static_cast<unsigned long long>(hit));
        return ++printed < limit;
    });
    std::printf("regions scanned: %zu, raw hits: %zu, printed: %zu\n",
                scanner.regions, scanner.rawHits, printed);
}

void CommandChain(const Process& process, uintptr_t address, int count) {
    uintptr_t current = address;
    for (int i = 0; i < count; ++i) {
        uint64_t value = 0;
        if (!ReadBytes(process, current, &value, sizeof(value))) {
            std::printf("[%02d] 0x%016llX  <unreadable>\n", i, static_cast<unsigned long long>(current));
            return;
        }
        std::printf("[%02d] 0x%016llX -> 0x%016llX%s\n", i,
                    static_cast<unsigned long long>(current),
                    static_cast<unsigned long long>(value),
                    IsModulePointer(process, value) ? "  module" : "");
        current = static_cast<uintptr_t>(value);
    }
}

uintptr_t FindRootByName(const Process& process, uintptr_t humanoid) {
    for (uintptr_t offset = 0; offset < 0x800; offset += 8) {
        const uintptr_t candidate = static_cast<uintptr_t>(Q(process, humanoid + offset));
        if (candidate < 0x10000) continue;
        std::string name;
        if (ReadName(process, candidate, name) && name == "HumanoidRootPart") return candidate;
    }
    return 0;
}

void PrintDataModel(const Process& process, const char* label, uintptr_t dataModel) {
    std::string name;
    ReadName(process, dataModel, name);
    const uintptr_t workspace = static_cast<uintptr_t>(Q(process, dataModel + 0x168));
    std::string workspaceName;
    ReadName(process, workspace, workspaceName);
    const uintptr_t camera = static_cast<uintptr_t>(Q(process, workspace + 0x4A8));
    std::string cameraName;
    ReadName(process, camera, cameraName);
    const uintptr_t subject = static_cast<uintptr_t>(Q(process, camera + 0xB0));
    std::string subjectName;
    ReadName(process, subject, subjectName);
    float speed = 0.0f;
    ReadBytes(process, subject + 0x1C8, &speed, sizeof(speed));
    unsigned char platformStand = 0;
    ReadBytes(process, subject + 0x1D5, &platformStand, sizeof(platformStand));
    const uintptr_t root = FindRootByName(process, subject);
    const uintptr_t primitive = static_cast<uintptr_t>(Q(process, root + 0x178));
    float position[3]{};
    ReadBytes(process, primitive + 0xD4, position, sizeof(position));
    float velocity[3]{};
    ReadBytes(process, primitive + 0xE0, velocity, sizeof(velocity));
    std::printf("%s dm=0x%llX [%s]\n", label, static_cast<unsigned long long>(dataModel), name.c_str());
    std::printf("   ws=0x%llX [%s] cam=0x%llX [%s] subject=0x%llX [%s] speed=%.2f\n",
                static_cast<unsigned long long>(workspace), workspaceName.c_str(),
                static_cast<unsigned long long>(camera), cameraName.c_str(),
                static_cast<unsigned long long>(subject), subjectName.c_str(), speed);
    std::printf("   root=0x%llX prim=0x%llX pos=%.2f %.2f %.2f vel=%.2f %.2f %.2f stand=%u\n",
                static_cast<unsigned long long>(root), static_cast<unsigned long long>(primitive),
                position[0], position[1], position[2],
                velocity[0], velocity[1], velocity[2], platformStand);
}

void CommandResolve(const Process& process) {
    const uintptr_t visual = static_cast<uintptr_t>(Q(process, process.moduleBase + 0x8A07518));
    const uintptr_t fake = visual >= 0x10000 ? static_cast<uintptr_t>(Q(process, visual + 0xAF0)) : 0;
    std::printf("visual 0x%llX fake 0x%llX\n",
                static_cast<unsigned long long>(visual), static_cast<unsigned long long>(fake));
    if (fake < 0x10000) return;
    PrintDataModel(process, "game", static_cast<uintptr_t>(Q(process, fake + 0x1F8)));
}

void CommandVisual(const Process& process) {
    const uintptr_t slot = process.moduleBase + 0x8A07518;
    const uintptr_t visual = static_cast<uintptr_t>(Q(process, slot));
    std::printf("visual slot 0x%llX -> visual 0x%llX\n",
                static_cast<unsigned long long>(slot), static_cast<unsigned long long>(visual));
    if (visual < 0x10000) return;

    const uintptr_t fake = static_cast<uintptr_t>(Q(process, visual + 0xAF0));
    std::printf("visual+0xAF0 fake 0x%llX\n", static_cast<unsigned long long>(fake));
    if (fake < 0x10000) return;

    PrintDataModel(process, "direct ", static_cast<uintptr_t>(Q(process, fake + 0x1F8)));
    PrintDataModel(process, "indirect", static_cast<uintptr_t>(Q(process, static_cast<uintptr_t>(Q(process, fake)) + 0x1F8)));
    PrintDataModel(process, "renderjob", static_cast<uintptr_t>(Q(process, visual + 0x1E0)));
}

void CommandJobs(const Process& process) {
    const uintptr_t scheduler = static_cast<uintptr_t>(Q(process, process.moduleBase + 0x8F17A58));
    const uintptr_t begin = static_cast<uintptr_t>(Q(process, scheduler + 0xC8));
    const uintptr_t end = static_cast<uintptr_t>(Q(process, scheduler + 0xD0));
    std::printf("scheduler 0x%llX begin 0x%llX end 0x%llX\n",
                static_cast<unsigned long long>(scheduler),
                static_cast<unsigned long long>(begin), static_cast<unsigned long long>(end));
    if (begin < 0x10000 || end <= begin) return;
    const std::size_t count = static_cast<std::size_t>((end - begin) / 16);
    std::printf("jobs: %zu\n", count);
    for (std::size_t i = 0; i < count && i < 200; ++i) {
        const uintptr_t job = static_cast<uintptr_t>(Q(process, begin + i * 16));
        std::string name;
        if (job >= 0x10000 && ReadStdStringAt(process, job + 0x18, name)) {
            std::printf("  [%02zu] 0x%llX [%s]\n", i, static_cast<unsigned long long>(job), name.c_str());
        }
    }
}

void CommandQ(const Process& process, uintptr_t address, int count) {
    for (int i = 0; i < count; ++i) {
        const uintptr_t slot = address + static_cast<uintptr_t>(i) * 8;
        const uint64_t value = Q(process, slot);
        std::string name;
        const bool named = value >= 0x10000 && ReadName(process, static_cast<uintptr_t>(value), name);
        const bool isModule = IsModulePointer(process, value);
        std::printf("+0x%03X  0x%016llX%s%s\n", i * 8, static_cast<unsigned long long>(value),
                    isModule ? "  module" : "", named ? ("  [" + name + "]").c_str() : "");
    }
}

void CommandChildren(const Process& process, uintptr_t instance) {
    const uintptr_t first = static_cast<uintptr_t>(Q(process, instance + 0x70));
    const uintptr_t second = static_cast<uintptr_t>(Q(process, instance + 0x78));
    std::printf("+0x70=0x%llX +0x78=0x%llX delta=%lld\n",
                static_cast<unsigned long long>(first), static_cast<unsigned long long>(second),
                static_cast<long long>(second) - static_cast<long long>(first));

    auto dump = [&](uintptr_t begin, uintptr_t end, int stride) {
        if (begin < 0x10000 || end <= begin) return;
        const std::size_t bytes = static_cast<std::size_t>(end - begin);
        if (bytes > 0x4000 || bytes % static_cast<std::size_t>(stride) != 0) return;
        const std::size_t count = bytes / static_cast<std::size_t>(stride);
        std::printf("layout stride %d: %zu entries\n", stride, count);
        for (std::size_t i = 0; i < count && i < 80; ++i) {
            const uintptr_t entry = begin + i * static_cast<std::size_t>(stride);
            uint64_t value = Q(process, entry);
            std::string name;
            if (value >= 0x10000 && ReadName(process, static_cast<uintptr_t>(value), name)) {
                std::printf("  [%02zu] 0x%llX [%s]\n", i, static_cast<unsigned long long>(value), name.c_str());
            }
        }
    };

    dump(first, second, 8);
    dump(first, second, 16);
    dump(second, first, 8);
    dump(second, first, 16);
}

bool WriteBytes(const Process& process, uintptr_t address, const void* data, std::size_t size) {
    SIZE_T written = 0;
    const BOOL ok = WriteProcessMemory(process.handle, reinterpret_cast<LPVOID>(address), data, size, &written);
    return ok != FALSE && written == size;
}

void CommandWriteFloat(const Process& process, uintptr_t address, float value) {
    const bool ok = WriteBytes(process, address, &value, sizeof(value));
    std::printf("write float 0x%llX <- %g : %s\n", static_cast<unsigned long long>(address), value,
                ok ? "ok" : "failed");
}

void CommandWriteVec3(const Process& process, uintptr_t address, float x, float y, float z) {
    const float values[3] = {x, y, z};
    const bool ok = WriteBytes(process, address, values, sizeof(values));
    std::printf("write vec3 0x%llX <- %g %g %g : %s\n", static_cast<unsigned long long>(address), x, y, z,
                ok ? "ok" : "failed");
}

void CommandWriteByte(const Process& process, uintptr_t address, int value) {
    const unsigned char byte = static_cast<unsigned char>(value);
    const bool ok = WriteBytes(process, address, &byte, sizeof(byte));
    std::printf("write byte 0x%llX <- %d : %s\n", static_cast<unsigned long long>(address), value,
                ok ? "ok" : "failed");
}

void CommandDrive(const Process& process, uintptr_t humanoid, uintptr_t primitive,
                   float vx, float vy, float vz, int milliseconds, int intervalMs) {
    if (humanoid >= 0x10000) {
        const unsigned char stand = 1;
        WriteBytes(process, humanoid + 0x1D5, &stand, sizeof(stand));
    }
    const float velocity[3] = {vx, vy, vz};
    const float zeroAngular[3] = {0.0f, 0.0f, 0.0f};
    const ULONGLONG start = GetTickCount64();
    ULONGLONG nextPrint = start + 100;
    while (GetTickCount64() - start < static_cast<ULONGLONG>(milliseconds)) {
        WriteBytes(process, primitive + 0xE0, velocity, sizeof(velocity));
        WriteBytes(process, primitive + 0xEC, zeroAngular, sizeof(zeroAngular));
        if (GetTickCount64() >= nextPrint) {
            float live[3]{};
            ReadBytes(process, primitive + 0xD4, live, sizeof(live));
            std::printf("  t=%llums pos=%.2f %.2f %.2f\n",
                        static_cast<unsigned long long>(GetTickCount64() - start),
                        live[0], live[1], live[2]);
            nextPrint += 100;
        }
        Sleep(static_cast<DWORD>(intervalMs > 0 ? intervalMs : 4));
    }
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    WriteBytes(process, primitive + 0xE0, zero, sizeof(zero));
    if (humanoid >= 0x10000) {
        const unsigned char stand = 0;
        WriteBytes(process, humanoid + 0x1D5, &stand, sizeof(stand));
    }
    float position[3]{};
    ReadBytes(process, primitive + 0xD4, position, sizeof(position));
    std::printf("after drive pos=%.2f %.2f %.2f\n", position[0], position[1], position[2]);
}

void CommandJump(const Process& process, uintptr_t humanoid) {
    const unsigned char jump = 1;
    const bool ok = WriteBytes(process, humanoid + 0x1D4, &jump, sizeof(jump));
    std::printf("jump write 0x%llX <- 1 : %s\n",
                static_cast<unsigned long long>(humanoid + 0x1D4), ok ? "ok" : "failed");
}

std::string ReadNameObject(const Process& process, uintptr_t address) {
    std::string text;
    if (address >= 0x10000 && ReadStdStringAt(process, address, text)) return text;
    return {};
}

// Same read sequence the overlay uses (Game::ReadClassName): instance+0x18 -> ClassDescriptor,
// descriptor+0x08 -> std::string with the class name. Prints the base chain too.
void CommandClass(const Process& process, uintptr_t instance) {
    const uintptr_t descriptor = static_cast<uintptr_t>(Q(process, instance + 0x18));
    std::printf("instance 0x%llX descriptor 0x%llX%s\n",
                static_cast<unsigned long long>(instance),
                static_cast<unsigned long long>(descriptor),
                IsModulePointer(process, descriptor) ? " (module)" : " (NOT in module)");
    if (!IsModulePointer(process, descriptor)) return;

    const char* indent = "";
    uintptr_t walk = descriptor;
    for (int level = 0; level < 8; ++level) {
        const std::string name = ReadNameObject(process, static_cast<uintptr_t>(Q(process, walk + 0x08)));
        std::printf("%s[%s]\n", indent, name.empty() ? "?" : name.c_str());
        const uintptr_t base = static_cast<uintptr_t>(Q(process, walk + 0x1B8));
        if (!IsModulePointer(process, base) || base == walk) break;
        walk = base;
        indent = "  ";
    }
}

void CommandProps(const Process& process, uintptr_t instance) {
    const uintptr_t descriptor = static_cast<uintptr_t>(Q(process, instance + 0x18));
    std::printf("instance 0x%llX descriptor 0x%llX\n",
                static_cast<unsigned long long>(instance),
                static_cast<unsigned long long>(descriptor));
    if (!IsModulePointer(process, descriptor)) {
        std::printf("descriptor not inside the module; layout mismatch\n");
        return;
    }

    const std::string className = ReadNameObject(process, static_cast<uintptr_t>(Q(process, descriptor + 0x08)));
    std::printf("class [%s]\n", className.c_str());

    uintptr_t walk = descriptor;
    for (int level = 0; level < 8; ++level) {
        uint32_t lowFields[4]{};
        ReadBytes(process, walk + 0x1C, lowFields, sizeof(lowFields));
        std::printf("  chain[%d] 0x%llX [%s] +1C=%08X +20=%08X +24=%08X +28=%08X\n", level,
                    static_cast<unsigned long long>(walk),
                    ReadNameObject(process, static_cast<uintptr_t>(Q(process, walk + 0x08))).c_str(),
                    lowFields[0], lowFields[1], lowFields[2], lowFields[3]);
        const uintptr_t base = static_cast<uintptr_t>(Q(process, walk + 0x1B8));
        if (!IsModulePointer(process, base) || base == walk) break;
        walk = base;
    }

    for (uintptr_t listOffset : {0x40ULL, 0x88ULL}) {
        const uintptr_t begin = static_cast<uintptr_t>(Q(process, descriptor + listOffset));
        // Container is { T* data; uint32 size; uint32 capacity; } (8/4/4).
        uint32_t size = 0;
        uint32_t capacity = 0;
        ReadBytes(process, descriptor + listOffset + 8, &size, sizeof(size));
        ReadBytes(process, descriptor + listOffset + 12, &capacity, sizeof(capacity));
        std::printf("list +0x%llX begin 0x%llX size %u cap %u\n",
                    static_cast<unsigned long long>(listOffset),
                    static_cast<unsigned long long>(begin), size, capacity);
        if (begin < 0x10000 || size == 0 || size > 4096) continue;
        const std::size_t count = size;
        for (std::size_t i = 0; i < count && i < 256; ++i) {
            const uintptr_t entry = static_cast<uintptr_t>(Q(process, begin + i * 16));
            if (!IsModulePointer(process, entry)) continue;
            const std::string name = ReadNameObject(process, static_cast<uintptr_t>(Q(process, entry + 0x08)));
            const std::string owner = ReadNameObject(process, static_cast<uintptr_t>(Q(process, entry + 0x30)));
            uint32_t fields[10]{};
            ReadBytes(process, entry + 0x18, fields, sizeof(fields));
            std::printf("  [%3zu] %-28s owner=%-16s +18=%08X +1C=%08X +20=%08X +24=%08X"
                        " +28=%08X +2C=%08X +38=%08X +3C=%08X +40=%08X\n",
                        i, name.c_str(), owner.c_str(), fields[0], fields[1], fields[2], fields[3],
                        fields[4], fields[5], fields[6], fields[7], fields[8]);
        }
    }
}

bool ParseHexBytes(const char* text, std::vector<unsigned char>& out) {
    const std::string hex(text);
    if (hex.empty() || (hex.size() % 2) != 0) return false;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        unsigned int byte = 0;
        if (std::sscanf(hex.c_str() + i, "%2x", &byte) != 1) return false;
        out.push_back(static_cast<unsigned char>(byte));
    }
    return true;
}

void CommandSig(const Process& process, const std::string& hex, std::size_t limit) {
    std::vector<unsigned char> pattern;
    if (!ParseHexBytes(hex.c_str(), pattern)) {
        std::printf("bad hex pattern\n");
        return;
    }
    Scanner scanner{process};
    std::printf("scanning for %zu-byte pattern\n", pattern.size());
    std::size_t printed = 0;
    scanner.ForEachHit(pattern, [&](uintptr_t hit) {
        std::printf("0x%016llX\n", static_cast<unsigned long long>(hit));
        return ++printed < limit;
    });
    std::printf("regions scanned: %zu, raw hits: %zu, printed: %zu\n",
                scanner.regions, scanner.rawHits, printed);
}

uintptr_t ParseHex(const char* text) {
    uintptr_t value = 0;
    std::sscanf(text, "%llx", reinterpret_cast<unsigned long long*>(&value));
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: rbxscan <pid|exe> <command> [args]\n");
        std::printf("  regions\n");
        std::printf("  str <text> [limit]\n");
        std::printf("  dump <hexaddr> [size]\n");
        std::printf("  f32 <value> [limit]\n");
        std::printf("  ptrto <hexaddr> [limit]\n");
        std::printf("  chain <hexaddr> <count>\n");
        std::printf("  resolve\n");
        std::printf("  visual\n");
        std::printf("  jobs\n");
        std::printf("  q <hexaddr> [count]\n");
        std::printf("  children <hexaddr>\n");
        std::printf("  wf <hexaddr> <float>\n");
        std::printf("  wv <hexaddr> <x> <y> <z>\n");
        std::printf("  wb <hexaddr> <byte>\n");
        std::printf("  drive <humanoid> <primitive> <vx> <vy> <vz> <ms>\n");
        std::printf("  jump <humanoid>\n");
        std::printf("  sig <hexbytes> [limit]\n");
        std::printf("  props <hexinstance>\n");
        std::printf("  class <hexinstance>\n");
        return 1;
    }

    Process process;
    if (!Open(process, std::wstring(argv[1], argv[1] + std::strlen(argv[1])))) return 1;

    const std::string command = argv[2];
    if (command == "regions") {
        CommandRegions(process);
    } else if (command == "str" && argc >= 4) {
        CommandStr(process, argv[3], argc >= 5 ? static_cast<std::size_t>(std::atoi(argv[4])) : 40);
    } else if (command == "dump" && argc >= 4) {
        CommandDump(process, ParseHex(argv[3]), argc >= 5 ? static_cast<std::size_t>(std::atoi(argv[4])) : 256);
    } else if (command == "f32" && argc >= 4) {
        CommandFloat(process, static_cast<float>(std::atof(argv[3])),
                     argc >= 5 ? static_cast<std::size_t>(std::atoi(argv[4])) : 40);
    } else if (command == "ptrto" && argc >= 4) {
        CommandPtrTo(process, ParseHex(argv[3]), argc >= 5 ? static_cast<std::size_t>(std::atoi(argv[4])) : 40);
    } else if (command == "chain" && argc >= 5) {
        CommandChain(process, ParseHex(argv[3]), std::atoi(argv[4]));
    } else if (command == "resolve") {
        CommandResolve(process);
    } else if (command == "visual") {
        CommandVisual(process);
    } else if (command == "jobs") {
        CommandJobs(process);
    } else if (command == "q" && argc >= 4) {
        CommandQ(process, ParseHex(argv[3]), argc >= 5 ? std::atoi(argv[4]) : 48);
    } else if (command == "children" && argc >= 4) {
        CommandChildren(process, ParseHex(argv[3]));
    } else if (command == "wf" && argc >= 5) {
        CommandWriteFloat(process, ParseHex(argv[3]), static_cast<float>(std::atof(argv[4])));
    } else if (command == "wv" && argc >= 7) {
        CommandWriteVec3(process, ParseHex(argv[3]), static_cast<float>(std::atof(argv[4])),
                         static_cast<float>(std::atof(argv[5])), static_cast<float>(std::atof(argv[6])));
    } else if (command == "wb" && argc >= 5) {
        CommandWriteByte(process, ParseHex(argv[3]), std::atoi(argv[4]));
    } else if (command == "drive" && argc >= 9) {
        CommandDrive(process, ParseHex(argv[3]), ParseHex(argv[4]),
                     static_cast<float>(std::atof(argv[5])), static_cast<float>(std::atof(argv[6])),
                     static_cast<float>(std::atof(argv[7])), std::atoi(argv[8]),
                     argc >= 10 ? std::atoi(argv[9]) : 4);
    } else if (command == "jump" && argc >= 4) {
        CommandJump(process, ParseHex(argv[3]));
    } else if (command == "class" && argc >= 4) {
        CommandClass(process, ParseHex(argv[3]));
    } else if (command == "props" && argc >= 4) {
        CommandProps(process, ParseHex(argv[3]));
    } else if (command == "sig" && argc >= 4) {
        CommandSig(process, argv[3], argc >= 5 ? static_cast<std::size_t>(std::atoi(argv[4])) : 40);
    } else {
        std::printf("unknown command\n");
    }

    CloseHandle(process.handle);
    return 0;
}
