// rbxdump - rediscover the Roblox client offsets this overlay needs.
//
// The overlay ships with one client build's offset table. Roblox updates every week
// or two: the code moves, the static pointers move, and the compiled table stops
// resolving. This tool attaches read-only to the running client, finds the offsets
// again from the live process, verifies each one by reading it back, and writes
// `offsets.live.ini`, which the overlay loads at startup when the build id matches.
//
// Discovery is class-name driven for the object graph (Instance -> ClassDescriptor ->
// class name string) and value driven for the render object (a 4x4 view matrix at a
// slot's target). The compiled table is used only as a hint: every hint is checked
// against the live process before it is reported as verified.
//
// What it can rediscover on a changed build:
//   * the static RVAs (VisualEngine and the fake DataModel slot are found by scanning
//     the module's writable sections, not by a fixed address)
//   * the object-graph offsets: RealDataModel, Workspace, CurrentCamera, Camera
//     Subject, Players, LocalPlayer, Player.ModelInstance, Player.Team, the view
//     matrix and the viewport dimensions
//   * Workspace.World and World.Primitives: the part vector is recognised by its
//     entries pointing at Primitives whose Owner points back at the BasePart
// What it can only verify, not rediscover, and reports as "compiled" when the
// compiled values still read back correctly:
//   * Humanoid float/byte fields and the Primitive fields. These are struct layout,
//     so they change far less often; if one fails, the tool says so instead of
//     guessing a number.
//
// Usage:
//   rbxdump                       attach to RobloxPlayerBeta.exe, dump, write the ini
//   rbxdump --pid 1234            attach to a pid
//   rbxdump --out C:\path\dir     write offsets.live.ini there (default: exe dir)
//   rbxdump --deep                scan harder for the view matrix if the hint fails
//   rbxdump --check-ini <path>    parse and validate an ini, print the table
//
// Exit codes: 0 ok, 2 no client, 3 no module, 4 chain not resolved, 5 write failed.

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <winnt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "live_offsets.hpp"
#include "offsets_roblox.hpp"

namespace {

constexpr int kDumpApi = 1;

// ---------------------------------------------------------------- process

struct Proc {
    HANDLE handle = nullptr;
    DWORD pid = 0;
    uintptr_t base = 0;
    std::size_t size = 0;
    std::wstring path;
    std::string buildId;
};

bool Canonical(uint64_t value) {
    return value > 0x10000ULL && value < 0x00007FFFFFFFFFFFULL;
}

bool InModule(const Proc& process, uintptr_t value) {
    return value >= process.base && value < process.base + process.size;
}

std::size_t ReadPartial(const Proc& process, uintptr_t address, void* out, std::size_t want) {
    auto* target = static_cast<unsigned char*>(out);
    std::size_t done = 0;
    while (done < want) {
        const uintptr_t current = address + done;
        const std::size_t pageLeft = 0x1000 - (current & 0xFFF);
        const std::size_t chunk = std::min<std::size_t>(want - done, pageLeft);
        SIZE_T got = 0;
        if (!ReadProcessMemory(process.handle, reinterpret_cast<LPCVOID>(current),
                               target + done, chunk, &got)) {
            break;
        }
        done += got;
        if (got < chunk) break;
    }
    return done;
}

bool ReadBytes(const Proc& process, uintptr_t address, void* out, std::size_t size) {
    return ReadPartial(process, address, out, size) == size;
}

template <typename T>
bool Read(const Proc& process, uintptr_t address, T& value) {
    return ReadBytes(process, address, &value, sizeof(T));
}

bool ReadQ(const Proc& process, uintptr_t address, uintptr_t& value) {
    uint64_t raw = 0;
    if (!Read(process, address, raw)) return false;
    value = static_cast<uintptr_t>(raw);
    return true;
}

bool ReadF32(const Proc& process, uintptr_t address, float& value) {
    return Read(process, address, value);
}

std::wstring Widen(const char* text) {
    if (text == nullptr || *text == '\0') return {};
    const int size = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text, -1, out.data(), size);
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                            out.data(), size, nullptr, nullptr);
    }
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

std::string ExtractBuildId(const std::wstring& path) {
    const std::wstring marker = L"version-";
    const std::size_t start = path.find(marker);
    if (start == std::wstring::npos) return {};
    std::size_t end = start;
    while (end < path.size()) {
        const wchar_t c = path[end];
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-';
        if (!ok) break;
        ++end;
    }
    const std::wstring id = path.substr(start, end - start);
    std::string out;
    out.reserve(id.size());
    for (const wchar_t c : id) out.push_back(static_cast<char>(c));
    return out;
}

bool OpenTarget(Proc& process, const std::wstring& name, DWORD forcedPid) {
    process.pid = forcedPid != 0 ? forcedPid : FindPid(name);
    if (process.pid == 0) {
        std::printf("RobloxPlayerBeta.exe is not running. Start Roblox, join a place, then run this again.\n");
        return false;
    }
    process.handle = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, process.pid);
    if (process.handle == nullptr) {
        std::printf("OpenProcess failed (%lu). Run this from an elevated console.\n", GetLastError());
        return false;
    }

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, process.pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        std::printf("module snapshot failed (%lu)\n", GetLastError());
        return false;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szModule, L"RobloxPlayerBeta.exe") == 0) {
                process.base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
                process.size = static_cast<std::size_t>(entry.modBaseSize);
                process.path = entry.szExePath;
                found = true;
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (!found) {
        std::printf("RobloxPlayerBeta.exe module not found in pid %lu\n", process.pid);
        return false;
    }
    process.buildId = ExtractBuildId(process.path);
    return true;
}

// ---------------------------------------------------------------- PE sections

struct Section {
    std::string name;
    uintptr_t address = 0;
    std::size_t size = 0;
    DWORD characteristics = 0;
};

std::vector<Section> ReadSections(const Proc& process) {
    std::vector<Section> out;
    IMAGE_DOS_HEADER dos{};
    if (!ReadBytes(process, process.base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return out;
    }
    const uintptr_t ntAddress = process.base + static_cast<uintptr_t>(dos.e_lfanew);
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadBytes(process, ntAddress, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) {
        return out;
    }
    const uintptr_t sectionTable = ntAddress + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) +
                                   nt.FileHeader.SizeOfOptionalHeader;
    const unsigned count = nt.FileHeader.NumberOfSections;
    if (count == 0 || count > 96) return out;

    std::vector<IMAGE_SECTION_HEADER> headers(count);
    if (!ReadBytes(process, sectionTable, headers.data(),
                   headers.size() * sizeof(IMAGE_SECTION_HEADER))) {
        return out;
    }
    for (const IMAGE_SECTION_HEADER& header : headers) {
        Section section;
        char name[9]{};
        std::memcpy(name, header.Name, 8);
        section.name = name;
        section.address = process.base + header.VirtualAddress;
        section.size = header.Misc.VirtualSize != 0 ? header.Misc.VirtualSize
                                                    : header.SizeOfRawData;
        section.characteristics = header.Characteristics;
        if (section.size != 0) out.push_back(section);
    }
    return out;
}

// ---------------------------------------------------------------- instance reflection

struct Reader {
    const Proc& process;
    std::unordered_map<uintptr_t, std::string> classCache;
    std::size_t classReads = 0;

    explicit Reader(const Proc& p) : process(p) {}

    bool ReadStdString(uintptr_t address, std::string& text) {
        uint64_t size = 0;
        uint64_t capacity = 0;
        if (!Read(process, address + RbxOffsets::StdStringSize, size)) return false;
        if (!Read(process, address + RbxOffsets::StdStringCapacity, capacity)) return false;
        if (size == 0 || size > 64) return false;
        uintptr_t data = address;
        if (capacity > 15) {
            if (!Read(process, address, data) || !Canonical(data)) return false;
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

    const std::string& ClassOf(uintptr_t instance) {
        static const std::string kNone;
        if (instance == 0) return kNone;
        const auto cached = classCache.find(instance);
        if (cached != classCache.end()) return cached->second;

        ++classReads;
        std::string name;
        uintptr_t descriptor = 0;
        if (Read(process, instance + RbxOffsets::InstanceClassDescriptor, descriptor) &&
            Canonical(descriptor)) {
            uintptr_t nameObject = 0;
            if (Read(process, descriptor + RbxOffsets::ClassDescriptorName, nameObject) &&
                Canonical(nameObject) && ReadStdString(nameObject, name)) {
                // keep it
            } else {
                name.clear();
            }
        }
        return classCache.emplace(instance, name).first->second;
    }

    bool ClassIs(uintptr_t instance, const char* name) { return ClassOf(instance) == name; }

    bool ClassIn(uintptr_t instance, std::initializer_list<const char*> names) {
        const std::string& actual = ClassOf(instance);
        if (actual.empty()) return false;
        for (const char* name : names) {
            if (actual == name) return true;
        }
        return false;
    }

    bool InstanceName(uintptr_t instance, std::string& name) {
        uintptr_t container = 0;
        if (Read(process, instance + RbxOffsets::InstanceNameContainer, container) &&
            Canonical(container) && ReadStdString(container, name)) {
            return true;
        }
        return ReadStdString(instance + RbxOffsets::InstanceNameContainer, name);
    }

    bool Children(uintptr_t instance, std::vector<uintptr_t>& children) {
        children.clear();
        if (!Canonical(instance)) return false;
        uintptr_t container = 0;
        if (!Read(process, instance + RbxOffsets::InstanceChildrenStart, container) ||
            !Canonical(container)) {
            return false;
        }
        uintptr_t begin = 0;
        uintptr_t end = 0;
        if (!Read(process, container, begin) || !Read(process, container + 8, end)) return false;
        if (!Canonical(begin) || !Canonical(end) || end < begin) return false;
        const uint64_t bytes = end - begin;
        if (bytes == 0 || bytes > 0x10000) return false;
        if (bytes % RbxOffsets::ChildSlotStride != 0) return false;
        const std::size_t count = static_cast<std::size_t>(bytes / RbxOffsets::ChildSlotStride);
        std::vector<unsigned char> block(static_cast<std::size_t>(bytes));
        if (!ReadBytes(process, begin, block.data(), block.size())) return false;
        children.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            uintptr_t child = 0;
            std::memcpy(&child,
                        block.data() + i * RbxOffsets::ChildSlotStride + RbxOffsets::ChildSlotObject,
                        sizeof(child));
            if (Canonical(child)) children.push_back(child);
        }
        return true;
    }
};

// Returns every field of `object` (0..limit, 8-byte stride) whose pointer value passes
// `accept`. Reads in one block so a partially unmapped object still yields its readable
// prefix.
template <typename Accept>
std::vector<std::pair<uintptr_t, uintptr_t>> FindFields(const Proc& process, uintptr_t object,
                                                        uintptr_t limit, Accept accept) {
    std::vector<std::pair<uintptr_t, uintptr_t>> hits;
    std::vector<unsigned char> block(limit);
    const std::size_t got = ReadPartial(process, object, block.data(), block.size());
    for (std::size_t offset = 0; offset + 8 <= got; offset += 8) {
        uintptr_t value = 0;
        std::memcpy(&value, block.data() + offset, sizeof(value));
        if (!Canonical(value)) continue;
        if (accept(value)) hits.emplace_back(offset, value);
    }
    return hits;
}

// ---------------------------------------------------------------- view matrix

bool Unit(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    const float length = std::sqrt(x * x + y * y + z * z);
    return std::fabs(length - 1.0f) < 0.03f;
}

// The stored matrix mixes camera basis rows with projection scaling, so rows 0..2 are
// only required to be orthogonal after normalisation, and row 3 (the forward axis) must
// be unit. This is the check the overlay itself uses, plus the orthogonality test that
// makes a random 64-byte block all but impossible to accept.
bool IsViewMatrix(const float m[16]) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) return false;
    }
    auto normal = [](float x, float y, float z, float out[3]) {
        const float length = std::sqrt(x * x + y * y + z * z);
        if (!(length > 1.0e-4f) || length > 1.0e4f) return false;
        out[0] = x / length;
        out[1] = y / length;
        out[2] = z / length;
        return true;
    };
    float row0[3]{};
    float row1[3]{};
    if (!normal(m[0], m[1], m[2], row0)) return false;
    if (!normal(m[4], m[5], m[6], row1)) return false;
    const auto dot = [](const float a[3], const float b[3]) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    if (std::fabs(dot(row0, row1)) > 0.03f) return false;

    // Row 2 is the engine's third basis row. On version-70bb79 it is stored as (0,0,0) with a
    // scalar in m[11], so it cannot be normalised; only test it when it actually carries a
    // direction. Requiring it to be non-zero is what made the dumper miss the live client.
    const float row2Length =
        std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
    if (row2Length > 1.0e-3f) {
        float row2[3]{};
        if (!normal(m[8], m[9], m[10], row2)) return false;
        if (std::fabs(dot(row1, row2)) > 0.03f) return false;
        if (std::fabs(dot(row0, row2)) > 0.03f) return false;
    }
    if (!Unit(m[12], m[13], m[14])) return false;
    if (!(m[5] > 0.088f && m[5] < 22.9f)) return false;
    if (std::fabs(m[15]) > 1.0e7f) return false;
    return true;
}

bool ReadViewMatrix(const Proc& process, uintptr_t address, float out[16]) {
    float matrix[16]{};
    if (!ReadBytes(process, address, matrix, sizeof(matrix))) return false;
    if (!IsViewMatrix(matrix)) return false;
    std::memcpy(out, matrix, sizeof(matrix));
    return true;
}

// ---------------------------------------------------------------- slot scan

struct Slot {
    uintptr_t address = 0;
    uintptr_t value = 0;
};

std::vector<Slot> ScanWritableSlots(const Proc& process, const std::vector<Section>& sections) {
    std::vector<Slot> slots;
    std::unordered_set<uintptr_t> seen;
    std::size_t examined = 0;
    for (const Section& section : sections) {
        if ((section.characteristics & IMAGE_SCN_MEM_WRITE) == 0) continue;
        if ((section.characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) continue;
        if (section.size < sizeof(uintptr_t)) continue;
        const std::size_t cap = std::min<std::size_t>(section.size, std::size_t{64} << 20);
        if (cap < section.size) {
            std::printf("  note: %s is %zu MB; scanning the first 64 MB\n", section.name.c_str(),
                        section.size >> 20);
        }
        std::vector<unsigned char> block(cap);
        const std::size_t got = ReadPartial(process, section.address, block.data(), block.size());
        for (std::size_t offset = 0; offset + 8 <= got; offset += 8) {
            uintptr_t value = 0;
            std::memcpy(&value, block.data() + offset, sizeof(value));
            ++examined;
            if (!Canonical(value) || InModule(process, value)) continue;
            if (!seen.insert(value).second) continue;
            slots.push_back({section.address + offset, value});
        }
        std::printf("  section %-8s %8zu KB  %8zu candidate slots so far\n", section.name.c_str(),
                    cap / 1024, slots.size());
    }
    std::printf("  %zu qwords examined, %zu unique candidate pointers\n", examined, slots.size());
    return slots;
}

// ---------------------------------------------------------------- scene

struct Holder {
    uintptr_t object = 0;      // what the static / VisualEngine points at
    uintptr_t dataModel = 0;   // the DataModel behind it
    uintptr_t offset = 0;      // field inside `object` that holds the DataModel
    bool identity = false;     // true when `object` itself is the DataModel
};

struct Scene {
    bool ok = false;
    uintptr_t visualSlot = 0;
    uintptr_t visual = 0;
    uintptr_t viewMatrixOffset = 0;

    Holder holder;
    uintptr_t workspace = 0;
    uintptr_t workspaceOffset = 0;
    uintptr_t camera = 0;
    uintptr_t cameraOffset = 0;
    uintptr_t subject = 0;
    uintptr_t subjectOffset = 0;
    bool subjectIsHumanoid = false;
    uintptr_t humanoid = 0;

    uintptr_t players = 0;
    uintptr_t localPlayer = 0;
    uintptr_t localOffset = 0;
    uintptr_t playerModel = 0;
    uintptr_t playerModelOffset = 0;
    uintptr_t playerTeam = 0;
    uintptr_t teamOffset = 0;

    uintptr_t fakeSlot = 0;    // writable slot whose value is holder.object, if any
    uintptr_t mouseService = 0;

    bool HaveWorkspace() const { return workspace != 0; }
    bool HaveCamera() const { return camera != 0; }
    bool HaveHumanoid() const { return humanoid != 0; }
};

struct WorkspaceHit {
    bool ok = false;
    uintptr_t workspace = 0;
    uintptr_t offset = 0;
};

// Where the Workspace lives inside a DataModel: the compiled hint first, then a search.
WorkspaceHit FindWorkspace(const Proc& process, Reader& reader,
                           std::unordered_map<uintptr_t, WorkspaceHit>& cache, uintptr_t dataModel) {
    const auto cached = cache.find(dataModel);
    if (cached != cache.end()) return cached->second;

    WorkspaceHit hit;
    uintptr_t workspace = 0;
    if (Read(process, dataModel + RbxOffsets::DataModelWorkspace, workspace) &&
        Canonical(workspace) && reader.ClassIs(workspace, "Workspace")) {
        hit.ok = true;
        hit.workspace = workspace;
        hit.offset = RbxOffsets::DataModelWorkspace;
    } else {
        const auto fields = FindFields(process, dataModel, 0x2000, [&](uintptr_t candidate) {
            return reader.ClassIs(candidate, "Workspace");
        });
        if (!fields.empty()) {
            hit.ok = true;
            hit.offset = fields.front().first;
            hit.workspace = fields.front().second;
        }
    }
    cache.emplace(dataModel, hit);
    return hit;
}

bool CouldBeDataModel(const Proc& process, Reader& reader, uintptr_t object) {
    if (reader.ClassIs(object, "DataModel")) return true;
    uintptr_t workspace = 0;
    return ReadQ(process, object + RbxOffsets::DataModelWorkspace, workspace) &&
           reader.ClassIs(workspace, "Workspace");
}

// True when `holder + offset` holds a DataModel (an object that owns a Workspace).
bool HolderAt(const Proc& process, Reader& reader,
              std::unordered_map<uintptr_t, WorkspaceHit>& workspaceCache, uintptr_t holder,
              uintptr_t offset, Holder& out) {
    uintptr_t dataModel = 0;
    if (!ReadQ(process, holder + offset, dataModel) || !Canonical(dataModel)) return false;
    if (!FindWorkspace(process, reader, workspaceCache, dataModel).ok) return false;
    out.object = holder;
    out.dataModel = dataModel;
    out.offset = offset;
    out.identity = false;
    return true;
}

// Resolve an object that is either a DataModel itself, a holder whose +hint field points at one
// (the static "fake DataModel" slot), or one field away from such a holder. The VisualEngine is
// the third case on current builds: VisualEngine + VisualEngineFakeDataModel is the holder and
// holder + FakeDataModelRealDataModel is the DataModel, so following only the hint on the
// VisualEngine itself never finds the DataModel. `out.object` is the holder that carries the
// DataModel pointer at `out.offset`.
bool ResolveHolder(const Proc& process, Reader& reader,
                   std::unordered_map<uintptr_t, WorkspaceHit>& workspaceCache, uintptr_t object,
                   uintptr_t dataModelHintOffset, Holder& out) {
    if (HolderAt(process, reader, workspaceCache, object, dataModelHintOffset, out)) return true;
    // One field down: object + field is a holder whose +hint points at a DataModel.
    const auto holders = FindFields(process, object, 0x2000, [&](uintptr_t field) {
        Holder probe;
        return HolderAt(process, reader, workspaceCache, field, dataModelHintOffset, probe);
    });
    if (!holders.empty()) {
        return HolderAt(process, reader, workspaceCache, holders.front().second,
                        dataModelHintOffset, out);
    }
    // One field down: object + field is the DataModel itself.
    const auto fields = FindFields(process, object, 0x2000, [&](uintptr_t field) {
        return CouldBeDataModel(process, reader, field) &&
               FindWorkspace(process, reader, workspaceCache, field).ok;
    });
    if (!fields.empty()) {
        out.object = fields.front().second;
        out.offset = 0;
        out.dataModel = fields.front().second;
        out.identity = true;
        return true;
    }
    // The object may itself be the DataModel.
    const WorkspaceHit self = FindWorkspace(process, reader, workspaceCache, object);
    if (self.ok) {
        out.object = object;
        out.dataModel = object;
        out.offset = 0;
        out.identity = true;
        return true;
    }
    return false;
}

bool PlausibleCamera(const Proc& process, uintptr_t camera) {
    float fov = 0.0f;
    if (ReadF32(process, camera + RbxOffsets::CameraFieldOfView, fov) && std::isfinite(fov) &&
        fov > 1.0f && fov < 180.0f) {
        return true;
    }
    return false;
}

bool FindCamera(const Proc& process, Reader& reader, Scene& scene) {
    uintptr_t camera = 0;
    if (Read(process, scene.workspace + RbxOffsets::WorkspaceCurrentCamera, camera) &&
        Canonical(camera) && reader.ClassIs(camera, "Camera")) {
        scene.camera = camera;
        scene.cameraOffset = RbxOffsets::WorkspaceCurrentCamera;
    } else {
        auto fields = FindFields(process, scene.workspace, 0x1000, [&](uintptr_t candidate) {
            return reader.ClassIs(candidate, "Camera") && PlausibleCamera(process, candidate);
        });
        if (fields.empty()) {
            fields = FindFields(process, scene.workspace, 0x1000, [&](uintptr_t candidate) {
                return reader.ClassIs(candidate, "Camera");
            });
        }
        if (fields.empty()) return false;
        scene.cameraOffset = fields.front().first;
        scene.camera = fields.front().second;
    }

    uintptr_t subject = 0;
    if (Read(process, scene.camera + RbxOffsets::CameraSubject, subject) && Canonical(subject) &&
        reader.ClassIn(subject, {"Humanoid", "Model"})) {
        scene.subject = subject;
        scene.subjectOffset = RbxOffsets::CameraSubject;
    } else if (Canonical(subject)) {
        // The hinted field holds a pointer, just not a Humanoid/Model: treat the slot as moved
        // and accept a rediscovery only when exactly one field fits.
        const auto fields = FindFields(process, scene.camera, 0x1000, [&](uintptr_t candidate) {
            return reader.ClassIn(candidate, {"Humanoid", "Model"});
        });
        if (fields.size() == 1) {
            scene.subjectOffset = fields.front().first;
            scene.subject = fields.front().second;
        }
    }
    // A null/zero field is a camera with no subject attached (not a moved offset): the hint
    // stays as it is and no other field is taken in its place.

    scene.subjectIsHumanoid = reader.ClassIs(scene.subject, "Humanoid");
    if (scene.subjectIsHumanoid) {
        scene.humanoid = scene.subject;
    } else if (reader.ClassIs(scene.subject, "Model")) {
        uintptr_t humanoid = 0;
        std::vector<uintptr_t> children;
        if (reader.Children(scene.subject, children)) {
            for (const uintptr_t child : children) {
                if (reader.ClassIs(child, "Humanoid")) {
                    humanoid = child;
                    break;
                }
            }
        }
        scene.humanoid = humanoid;
    }
    return true;
}

bool FindPlayers(const Proc& process, Reader& reader, Scene& scene) {
    std::vector<uintptr_t> children;
    if (reader.Children(scene.holder.dataModel, children)) {
        for (const uintptr_t child : children) {
            if (reader.ClassIs(child, "Players")) {
                scene.players = child;
                return true;
            }
        }
    }
    const auto fields = FindFields(process, scene.holder.dataModel, 0x3000, [&](uintptr_t candidate) {
        return reader.ClassIs(candidate, "Players");
    });
    if (fields.empty()) return false;
    scene.players = fields.front().second;
    return true;
}

bool FindMouseService(const Proc& process, Reader& reader, Scene& scene) {
    std::vector<uintptr_t> children;
    if (reader.Children(scene.holder.dataModel, children)) {
        for (const uintptr_t child : children) {
            if (reader.ClassIs(child, "MouseService")) {
                scene.mouseService = child;
                return true;
            }
        }
    }
    const auto fields = FindFields(process, scene.holder.dataModel, 0x3000, [&](uintptr_t candidate) {
        return reader.ClassIs(candidate, "MouseService");
    });
    if (fields.empty()) return false;
    scene.mouseService = fields.front().second;
    return true;
}

bool FindLocalPlayer(const Proc& process, Reader& reader, Scene& scene) {
    if (scene.players == 0) return false;
    uintptr_t local = 0;
    if (Read(process, scene.players + RbxOffsets::PlayersLocalPlayer, local) && Canonical(local) &&
        reader.ClassIs(local, "Player")) {
        scene.localPlayer = local;
        scene.localOffset = RbxOffsets::PlayersLocalPlayer;
    } else {
        const auto fields = FindFields(process, scene.players, 0x800, [&](uintptr_t candidate) {
            return reader.ClassIs(candidate, "Player");
        });
        if (fields.empty()) return false;
        scene.localOffset = fields.front().first;
        scene.localPlayer = fields.front().second;
    }

    if (scene.localPlayer == 0) return true;

    uintptr_t model = 0;
    if (Read(process, scene.localPlayer + RbxOffsets::PlayerModelInstance, model) &&
        Canonical(model) && reader.ClassIs(model, "Model")) {
        scene.playerModel = model;
        scene.playerModelOffset = RbxOffsets::PlayerModelInstance;
    } else if (Canonical(model)) {
        // A pointer of another class means the slot may have moved; only a unique field fits.
        const auto fields = FindFields(process, scene.localPlayer, 0x800, [&](uintptr_t candidate) {
            if (!reader.ClassIs(candidate, "Model")) return false;
            std::vector<uintptr_t> parts;
            if (!reader.Children(candidate, parts)) return false;
            for (const uintptr_t part : parts) {
                if (reader.ClassIs(part, "Humanoid")) return true;
            }
            return false;
        });
        if (fields.size() == 1) {
            scene.playerModelOffset = fields.front().first;
            scene.playerModel = fields.front().second;
        }
    }
    // A null field means the character is not spawned (or has no Model right now); that is not
    // a moved offset, so no substitute field is taken.

    uintptr_t team = 0;
    if (Read(process, scene.localPlayer + RbxOffsets::PlayerTeam, team) && Canonical(team) &&
        reader.ClassIs(team, "Team")) {
        scene.teamOffset = RbxOffsets::PlayerTeam;
        scene.playerTeam = team;
    } else if (Canonical(team)) {
        const auto fields = FindFields(process, scene.localPlayer, 0x800, [&](uintptr_t candidate) {
            return reader.ClassIs(candidate, "Team");
        });
        if (fields.size() == 1) {
            scene.teamOffset = fields.front().first;
            scene.playerTeam = fields.front().second;
        }
    }
    // Zero is the normal value in a game without teams; the hint stays and the report says so.
    return true;
}

// Pick the VisualEngine: an object whose +ViewMatrixOffset block is a 4x4 view matrix.
bool FindVisualEngine(const Proc& process, Reader& reader, const std::vector<Slot>& slots,
                      bool deep, Scene& scene) {
    std::size_t probed = 0;
    std::vector<std::pair<Slot, uintptr_t>> candidates;
    for (const Slot& slot : slots) {
        const uintptr_t address = slot.value + RbxOffsets::VisualEngineViewMatrix;
        float matrix[16]{};
        if (ReadViewMatrix(process, address, matrix)) {
            candidates.emplace_back(slot, RbxOffsets::VisualEngineViewMatrix);
        }
        if ((++probed % 50000) == 0) {
            std::printf("  view matrix probes: %zu\n", probed);
        }
    }

    if (candidates.empty() && deep) {
        std::printf("  deep scan: looking for a view matrix at any 4-byte offset\n");
        std::size_t visited = 0;
        for (const Slot& slot : slots) {
            if (++visited > 4000) {
                std::printf("  deep scan stopped after 4000 objects\n");
                break;
            }
            uintptr_t vtable = 0;
            if (!ReadQ(process, slot.value, vtable) || !InModule(process, vtable)) continue;
            std::vector<unsigned char> block(0x2000);
            const std::size_t got = ReadPartial(process, slot.value, block.data(), block.size());
            for (std::size_t offset = 0; offset + 64 <= got; offset += 4) {
                float matrix[16]{};
                std::memcpy(matrix, block.data() + offset, sizeof(matrix));
                if (!IsViewMatrix(matrix)) continue;
                candidates.emplace_back(slot, offset);
                break;
            }
            if (candidates.size() > 32) break;
        }
    }

    std::unordered_map<uintptr_t, WorkspaceHit> workspaceCache;
    for (const auto& [slot, matrixOffset] : candidates) {
        Holder holder;
        if (!ResolveHolder(process, reader, workspaceCache, slot.value,
                           RbxOffsets::FakeDataModelRealDataModel, holder)) {
            continue;
        }
        scene.visualSlot = slot.address;
        scene.visual = slot.value;
        scene.viewMatrixOffset = matrixOffset;
        scene.holder = holder;
        scene.ok = true;
        return true;
    }

    if (candidates.empty()) {
        std::printf("  no object with a view matrix found; the render object layout changed.\n");
        std::printf("  run with --deep to scan every candidate object, or report this build.\n");
    } else {
        std::printf("  %zu view matrix candidate(s) found, none owned a DataModel.\n",
                    candidates.size());
    }
    return false;
}

void FindFakeDataModelSlot(const Proc& process, const std::vector<Slot>& slots, Scene& scene) {
    for (const Slot& slot : slots) {
        if (slot.value == scene.holder.object) {
            scene.fakeSlot = slot.address;
            return;
        }
    }
}

// ---------------------------------------------------------------- report items

enum class State { Missing, Compiled, Verified, Rediscovered };

const char* StateName(State state) {
    switch (state) {
        case State::Missing: return "missing";
        case State::Compiled: return "compiled";
        case State::Verified: return "verified";
        case State::Rediscovered: return "rediscovered";
    }
    return "?";
}

struct Field {
    const char* key;
    const char* name;  // the variable name in offsets_roblox.hpp
    uintptr_t* target;
};

const Field kFields[] = {
    {"fake_data_model_pointer", "FakeDataModelPointer", &RbxOffsets::FakeDataModelPointer},
    {"visual_engine_pointer", "VisualEnginePointer", &RbxOffsets::VisualEnginePointer},
    {"task_scheduler_pointer", "TaskSchedulerPointer", &RbxOffsets::TaskSchedulerPointer},
    {"fake_data_model_real_data_model", "FakeDataModelRealDataModel",
     &RbxOffsets::FakeDataModelRealDataModel},
    {"visual_engine_fake_data_model", "VisualEngineFakeDataModel",
     &RbxOffsets::VisualEngineFakeDataModel},
    {"data_model_workspace", "DataModelWorkspace", &RbxOffsets::DataModelWorkspace},
    {"data_model_script_context", "DataModelScriptContext", &RbxOffsets::DataModelScriptContext},
    {"workspace_current_camera", "WorkspaceCurrentCamera", &RbxOffsets::WorkspaceCurrentCamera},
    {"camera_subject", "CameraSubject", &RbxOffsets::CameraSubject},
    {"camera_type", "CameraType", &RbxOffsets::CameraType},
    {"camera_field_of_view", "CameraFieldOfView", &RbxOffsets::CameraFieldOfView},
    {"camera_position", "CameraPosition", &RbxOffsets::CameraPosition},
    {"camera_rotation", "CameraRotation", &RbxOffsets::CameraRotation},
    {"camera_viewport", "CameraViewport", &RbxOffsets::CameraViewport},
    {"camera_viewport_size", "CameraViewportSize", &RbxOffsets::CameraViewportSize},
    {"mouse_service_mouse_position", "MouseServiceMousePosition",
     &RbxOffsets::MouseServiceMousePosition},
    {"mouse_service_input_object", "MouseServiceInputObject",
     &RbxOffsets::MouseServiceInputObject},
    {"mouse_service_input_object2", "MouseServiceInputObject2",
     &RbxOffsets::MouseServiceInputObject2},
    {"visual_engine_view_matrix", "VisualEngineViewMatrix", &RbxOffsets::VisualEngineViewMatrix},
    {"visual_engine_dimensions", "VisualEngineDimensions", &RbxOffsets::VisualEngineDimensions},
    {"instance_class_descriptor", "InstanceClassDescriptor", &RbxOffsets::InstanceClassDescriptor},
    {"class_descriptor_name", "ClassDescriptorName", &RbxOffsets::ClassDescriptorName},
    {"class_descriptor_base", "ClassDescriptorBase", &RbxOffsets::ClassDescriptorBase},
    {"class_descriptor_property_list", "ClassDescriptorPropertyList",
     &RbxOffsets::ClassDescriptorPropertyList},
    {"class_descriptor_property_count", "ClassDescriptorPropertyCount",
     &RbxOffsets::ClassDescriptorPropertyCount},
    {"instance_name_container", "InstanceNameContainer", &RbxOffsets::InstanceNameContainer},
    {"instance_parent", "InstanceParent", &RbxOffsets::InstanceParent},
    {"instance_children_start", "InstanceChildrenStart", &RbxOffsets::InstanceChildrenStart},
    {"child_slot_stride", "ChildSlotStride", &RbxOffsets::ChildSlotStride},
    {"child_slot_object", "ChildSlotObject", &RbxOffsets::ChildSlotObject},
    {"std_string_size", "StdStringSize", &RbxOffsets::StdStringSize},
    {"std_string_capacity", "StdStringCapacity", &RbxOffsets::StdStringCapacity},
    {"humanoid_health", "HumanoidHealth", &RbxOffsets::HumanoidHealth},
    {"humanoid_max_health", "HumanoidMaxHealth", &RbxOffsets::HumanoidMaxHealth},
    {"humanoid_walk_speed", "HumanoidWalkSpeed", &RbxOffsets::HumanoidWalkSpeed},
    {"humanoid_jump_power", "HumanoidJumpPower", &RbxOffsets::HumanoidJumpPower},
    {"humanoid_platform_stand", "HumanoidPlatformStand", &RbxOffsets::HumanoidPlatformStand},
    {"humanoid_evaluate_state_machine", "HumanoidEvaluateStateMachine",
     &RbxOffsets::HumanoidEvaluateStateMachine},
    {"humanoid_move_direction", "HumanoidMoveDirection", &RbxOffsets::HumanoidMoveDirection},
    {"humanoid_root_part", "HumanoidRootPart", &RbxOffsets::HumanoidRootPart},
    {"humanoid_walk_speed_check", "HumanoidWalkSpeedCheck", &RbxOffsets::HumanoidWalkSpeedCheck},
    {"workspace_world", "WorkspaceWorld", &RbxOffsets::WorkspaceWorld},
    {"world_primitives", "WorldPrimitives", &RbxOffsets::WorldPrimitives},
    {"primitive_size", "PrimitiveSize", &RbxOffsets::PrimitiveSize},
    {"primitive_owner", "PrimitiveOwner", &RbxOffsets::PrimitiveOwner},
    {"primitive_position", "PrimitivePosition", &RbxOffsets::PrimitivePosition},
    {"primitive_rotation", "PrimitiveRotation", &RbxOffsets::PrimitiveRotation},
    {"primitive_velocity", "PrimitiveVelocity", &RbxOffsets::PrimitiveVelocity},
    {"primitive_angular_velocity", "PrimitiveAngularVelocity",
     &RbxOffsets::PrimitiveAngularVelocity},
    {"primitive_assembly", "PrimitiveAssembly", &RbxOffsets::PrimitiveAssembly},
    {"base_part_primitive", "BasePartPrimitive", &RbxOffsets::BasePartPrimitive},
    {"players_local_player", "PlayersLocalPlayer", &RbxOffsets::PlayersLocalPlayer},
    {"player_model_instance", "PlayerModelInstance", &RbxOffsets::PlayerModelInstance},
    {"player_team", "PlayerTeam", &RbxOffsets::PlayerTeam},
};

struct Item {
    const Field* field = nullptr;
    uintptr_t value = 0;
    State state = State::Compiled;
    std::string note;
};

std::vector<Item> gItems;

Item* FindItem(const char* key) {
    for (Item& item : gItems) {
        if (std::strcmp(item.field->key, key) == 0) return &item;
    }
    return nullptr;
}

void SetItem(const char* key, uintptr_t value, State state, std::string note = {}) {
    Item* item = FindItem(key);
    if (item == nullptr) return;
    item->value = value;
    item->state = state;
    item->note = std::move(note);
}

// ---------------------------------------------------------------- verification

void VerifyPrimitive(const Proc& process, Reader& reader, uintptr_t rootPart);

bool FloatAt(const Proc& process, uintptr_t address, float& value) {
    return ReadF32(process, address, value) && std::isfinite(value);
}

void VerifyHumanoid(const Proc& process, Reader& reader, Scene& scene) {
    const uintptr_t humanoid = scene.humanoid;
    if (humanoid == 0) {
        SetItem("humanoid_health", RbxOffsets::HumanoidHealth, State::Missing,
                "no Humanoid (client not in a place?)");
        SetItem("humanoid_walk_speed", RbxOffsets::HumanoidWalkSpeed, State::Missing,
                "no Humanoid (client not in a place?)");
        return;
    }

    float health = 0.0f;
    float maxHealth = 0.0f;
    float walkSpeed = 0.0f;
    float jumpPower = 0.0f;
    float walkCheck = 0.0f;
    const bool healthOk = FloatAt(process, humanoid + RbxOffsets::HumanoidHealth, health);
    const bool maxOk = FloatAt(process, humanoid + RbxOffsets::HumanoidMaxHealth, maxHealth);
    const bool walkOk = FloatAt(process, humanoid + RbxOffsets::HumanoidWalkSpeed, walkSpeed);
    const bool jumpOk = FloatAt(process, humanoid + RbxOffsets::HumanoidJumpPower, jumpPower);
    const bool checkOk = FloatAt(process, humanoid + RbxOffsets::HumanoidWalkSpeedCheck, walkCheck);

    if (healthOk && maxOk && maxHealth > 0.0f && maxHealth < 1.0e6f && health >= 0.0f &&
        health <= maxHealth + 1.0f) {
        SetItem("humanoid_health", RbxOffsets::HumanoidHealth, State::Verified,
                "health " + std::to_string(health));
        SetItem("humanoid_max_health", RbxOffsets::HumanoidMaxHealth, State::Verified,
                "max " + std::to_string(maxHealth));
    } else {
        SetItem("humanoid_health", RbxOffsets::HumanoidHealth, State::Missing,
                "health/max did not read as sane floats");
        SetItem("humanoid_max_health", RbxOffsets::HumanoidMaxHealth, State::Missing,
                "health/max did not read as sane floats");
    }
    if (walkOk && walkSpeed >= 0.0f && walkSpeed <= 2000.0f) {
        SetItem("humanoid_walk_speed", RbxOffsets::HumanoidWalkSpeed, State::Verified,
                "saw " + std::to_string(walkSpeed));
        if (checkOk && std::fabs(walkCheck - walkSpeed) < 1.0f) {
            SetItem("humanoid_walk_speed_check", RbxOffsets::HumanoidWalkSpeedCheck,
                    State::Verified, "paired with walkspeed");
        } else if (checkOk) {
            SetItem("humanoid_walk_speed_check", RbxOffsets::HumanoidWalkSpeedCheck,
                    State::Compiled, "readable but not paired (" + std::to_string(walkCheck) + ")");
        } else {
            SetItem("humanoid_walk_speed_check", RbxOffsets::HumanoidWalkSpeedCheck,
                    State::Missing, "unreadable");
        }
    } else {
        SetItem("humanoid_walk_speed", RbxOffsets::HumanoidWalkSpeed, State::Missing,
                "not a sane float");
        SetItem("humanoid_walk_speed_check", RbxOffsets::HumanoidWalkSpeedCheck, State::Missing,
                "not a sane float");
    }
    if (jumpOk && jumpPower >= 0.0f && jumpPower <= 2000.0f) {
        SetItem("humanoid_jump_power", RbxOffsets::HumanoidJumpPower, State::Verified,
                "saw " + std::to_string(jumpPower));
    } else {
        SetItem("humanoid_jump_power", RbxOffsets::HumanoidJumpPower, State::Missing,
                "not a sane float");
    }

    unsigned char platformStand = 0;
    unsigned char evaluate = 0;
    if (Read(process, humanoid + RbxOffsets::HumanoidPlatformStand, platformStand) &&
        platformStand <= 1) {
        SetItem("humanoid_platform_stand", RbxOffsets::HumanoidPlatformStand, State::Verified,
                "flag " + std::to_string(platformStand));
    } else {
        SetItem("humanoid_platform_stand", RbxOffsets::HumanoidPlatformStand, State::Missing,
                "not a 0/1 byte");
    }
    if (Read(process, humanoid + RbxOffsets::HumanoidEvaluateStateMachine, evaluate) &&
        evaluate <= 1) {
        SetItem("humanoid_evaluate_state_machine", RbxOffsets::HumanoidEvaluateStateMachine,
                State::Verified, "flag " + std::to_string(evaluate));
    } else {
        SetItem("humanoid_evaluate_state_machine", RbxOffsets::HumanoidEvaluateStateMachine,
                State::Missing, "not a 0/1 byte");
    }

    float move[3]{};
    if (ReadBytes(process, humanoid + RbxOffsets::HumanoidMoveDirection, move, sizeof(move)) &&
        std::isfinite(move[0]) && std::isfinite(move[1]) && std::isfinite(move[2]) &&
        std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]) <= 100.0f) {
        SetItem("humanoid_move_direction", RbxOffsets::HumanoidMoveDirection, State::Verified,
                "wish vector readable");
    } else {
        SetItem("humanoid_move_direction", RbxOffsets::HumanoidMoveDirection, State::Missing,
                "not a sane vector");
    }

    // Root part by instance name, the same way the overlay finds it.
    uintptr_t root = 0;
    uintptr_t rootOffset = 0;
    for (uintptr_t offset = 0; offset < 0x800; offset += 8) {
        uintptr_t candidate = 0;
        if (!ReadQ(process, humanoid + offset, candidate) || !Canonical(candidate)) continue;
        std::string name;
        if (reader.InstanceName(candidate, name) && name == "HumanoidRootPart") {
            root = candidate;
            rootOffset = offset;
            break;
        }
    }
    if (root != 0) {
        SetItem("humanoid_root_part", rootOffset, State::Rediscovered,
                "field offset found by name scan");
        VerifyPrimitive(process, reader, root);
    } else {
        SetItem("humanoid_root_part", RbxOffsets::HumanoidRootPart, State::Missing,
                "no field named HumanoidRootPart");
        SetItem("base_part_primitive", RbxOffsets::BasePartPrimitive, State::Missing,
                "no root part");
    }
}

void VerifyPrimitive(const Proc& process, Reader& reader, uintptr_t rootPart) {
    uintptr_t primitive = 0;
    if (!ReadQ(process, rootPart + RbxOffsets::BasePartPrimitive, primitive) ||
        !Canonical(primitive)) {
        // Rediscover: a field of the part whose target has a size and points back at it.
        const auto fields = FindFields(process, rootPart, 0x600, [&](uintptr_t candidate) {
            float size[3]{};
            uintptr_t owner = 0;
            if (!ReadBytes(process, candidate + RbxOffsets::PrimitiveSize, size, sizeof(size))) {
                return false;
            }
            if (!(size[0] > 0.0f && size[1] > 0.0f && size[2] > 0.0f)) return false;
            if (!ReadQ(process, candidate + RbxOffsets::PrimitiveOwner, owner)) return false;
            return owner == rootPart;
        });
        if (fields.empty()) {
            SetItem("base_part_primitive", RbxOffsets::BasePartPrimitive, State::Missing,
                    "no field of the root part owns a Primitive");
            return;
        }
        SetItem("base_part_primitive", fields.front().first, State::Rediscovered,
                "owner link + size validated");
        primitive = fields.front().second;
    } else {
        SetItem("base_part_primitive", RbxOffsets::BasePartPrimitive, State::Verified, {});
    }

    float position[3]{};
    float size[3]{};
    float rotation[9]{};
    float velocity[3]{};
    uintptr_t owner = 0;
    const bool positionOk =
        ReadBytes(process, primitive + RbxOffsets::PrimitivePosition, position, sizeof(position)) &&
        std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]) &&
        std::fabs(position[0]) < 1.0e6f && std::fabs(position[1]) < 1.0e6f &&
        std::fabs(position[2]) < 1.0e6f;
    const bool sizeOk =
        ReadBytes(process, primitive + RbxOffsets::PrimitiveSize, size, sizeof(size)) &&
        size[0] > 0.0f && size[1] > 0.0f && size[2] > 0.0f && size[0] < 1.0e5f &&
        size[1] < 1.0e5f && size[2] < 1.0e5f;
    const bool rotationOk =
        ReadBytes(process, primitive + RbxOffsets::PrimitiveRotation, rotation, sizeof(rotation)) &&
        Unit(rotation[0], rotation[1], rotation[2]) && Unit(rotation[3], rotation[4], rotation[5]) &&
        Unit(rotation[6], rotation[7], rotation[8]) &&
        std::fabs(rotation[0] * rotation[3] + rotation[1] * rotation[4] + rotation[2] * rotation[5]) <
            0.03f;
    const bool ownerOk = ReadQ(process, primitive + RbxOffsets::PrimitiveOwner, owner) &&
                         owner == rootPart;
    const bool velocityOk =
        ReadBytes(process, primitive + RbxOffsets::PrimitiveVelocity, velocity, sizeof(velocity)) &&
        std::isfinite(velocity[0]) && std::isfinite(velocity[1]) && std::isfinite(velocity[2]) &&
        std::fabs(velocity[0]) < 1.0e5f && std::fabs(velocity[1]) < 1.0e5f &&
        std::fabs(velocity[2]) < 1.0e5f;

    struct Check {
        const char* key;
        bool ok;
        const char* why;
    } checks[] = {
        {"primitive_position", positionOk, "no plausible vec3"},
        {"primitive_size", sizeOk, "no positive vec3"},
        {"primitive_rotation", rotationOk, "not an orthonormal 3x3"},
        {"primitive_owner", ownerOk, "does not point back at the part"},
        {"primitive_velocity", velocityOk, "not a sane vec3"},
    };
    for (const Check& check : checks) {
        Item* item = FindItem(check.key);
        if (item == nullptr) continue;
        item->value = *item->field->target;
        item->state = check.ok ? State::Verified : State::Missing;
        item->note = check.ok ? std::string{} : std::string(check.why);
    }
    if (positionOk) {
        FindItem("primitive_position")->note =
            "root at " + std::to_string(position[0]) + ", " + std::to_string(position[1]) + ", " +
            std::to_string(position[2]);
    }
}

// A Primitive is accepted only when its size and position are sane and its Owner points at a
// BasePart whose BasePart.Primitive points straight back at it. That round trip is what makes
// a random heap vector look nothing like the world part list.
bool PrimitiveLooksValid(const Proc& process, uintptr_t primitive) {
    float size[3]{};
    float position[3]{};
    uintptr_t owner = 0;
    uintptr_t back = 0;
    if (!ReadBytes(process, primitive + RbxOffsets::PrimitiveSize, size, sizeof(size))) return false;
    if (!(size[0] > 0.0f && size[1] > 0.0f && size[2] > 0.0f && size[0] < 1.0e5f &&
          size[1] < 1.0e5f && size[2] < 1.0e5f)) {
        return false;
    }
    if (!ReadBytes(process, primitive + RbxOffsets::PrimitivePosition, position, sizeof(position))) {
        return false;
    }
    if (!std::isfinite(position[0]) || !std::isfinite(position[1]) ||
        !std::isfinite(position[2]) || std::fabs(position[0]) > 1.0e6f ||
        std::fabs(position[1]) > 1.0e6f || std::fabs(position[2]) > 1.0e6f) {
        return false;
    }
    if (!ReadQ(process, primitive + RbxOffsets::PrimitiveOwner, owner) || !Canonical(owner)) {
        return false;
    }
    if (!ReadQ(process, owner + RbxOffsets::BasePartPrimitive, back)) return false;
    return back == primitive;
}

struct WorldVector {
    uintptr_t offset = 0;  // field inside World holding { begin, end, capacity }
    std::size_t count = 0;
    std::size_t valid = 0;
    std::size_t sampled = 0;
};

bool ProbeWorldVector(const Proc& process, uintptr_t world, uintptr_t offset, WorldVector& out) {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (!ReadQ(process, world + offset, begin) || !ReadQ(process, world + offset + 8, end)) {
        return false;
    }
    if (!Canonical(begin) || !Canonical(end) || end <= begin) return false;
    const uint64_t bytes = end - begin;
    if (bytes % 8 != 0) return false;
    const uint64_t count = bytes / 8;
    if (count == 0 || count > 400000) return false;

    const std::size_t sample = static_cast<std::size_t>(std::min<uint64_t>(count, 32));
    std::vector<uintptr_t> entries(sample);
    const std::size_t got = ReadPartial(process, begin, entries.data(), sample * 8);
    const std::size_t read = got / 8;
    if (read == 0) return false;
    std::size_t valid = 0;
    for (std::size_t i = 0; i < read; ++i) {
        if (Canonical(entries[i]) && !InModule(process, entries[i]) &&
            PrimitiveLooksValid(process, entries[i])) {
            ++valid;
        }
    }
    // The first entries can include primitives that are not BaseParts; the vector is the
    // real one when at least half of the sampled entries pass the round-trip check.
    if (valid == 0 || valid * 2 < read) return false;
    out.offset = offset;
    out.count = static_cast<std::size_t>(count);
    out.valid = valid;
    out.sampled = read;
    return true;
}

bool RediscoverWorldVector(const Proc& process, uintptr_t world, WorldVector& out) {
    std::vector<unsigned char> block(0x2000);
    const std::size_t got = ReadPartial(process, world, block.data(), block.size());
    for (std::size_t offset = 0; offset + 16 <= got; offset += 8) {
        if (ProbeWorldVector(process, world, offset, out)) return true;
    }
    return false;
}

void VerifyWorld(const Proc& process, Scene& scene) {
    if (!scene.HaveWorkspace()) {
        SetItem("workspace_world", RbxOffsets::WorkspaceWorld, State::Missing, "no Workspace");
        SetItem("world_primitives", RbxOffsets::WorldPrimitives, State::Missing, "no Workspace");
        return;
    }

    uintptr_t world = 0;
    uintptr_t worldOffset = RbxOffsets::WorkspaceWorld;
    bool worldRediscovered = false;
    if (!ReadQ(process, scene.workspace + worldOffset, world) || !Canonical(world) ||
        InModule(process, world)) {
        world = 0;
    }
    WorldVector vector;
    if (world != 0 && RediscoverWorldVector(process, world, vector)) {
        // The hinted World is good; the vector may have moved inside it, which the scan
        // above already handles.
    } else {
        // The World pointer itself moved. Look through the Workspace's pointer fields for an
        // object that carries the validated primitive vector.
        world = 0;
        std::vector<unsigned char> block(0x2000);
        const std::size_t got = ReadPartial(process, scene.workspace, block.data(), block.size());
        for (std::size_t offset = 0; offset + 8 <= got; offset += 8) {
            uintptr_t candidate = 0;
            std::memcpy(&candidate, block.data() + offset, sizeof(candidate));
            if (!Canonical(candidate) || InModule(process, candidate)) continue;
            WorldVector probe;
            if (!RediscoverWorldVector(process, candidate, probe)) continue;
            world = candidate;
            worldOffset = offset;
            vector = probe;
            worldRediscovered = true;
            break;
        }
    }

    if (world == 0) {
        SetItem("workspace_world", RbxOffsets::WorkspaceWorld, State::Missing,
                "no field of the Workspace leads to a validated primitive vector");
        SetItem("world_primitives", RbxOffsets::WorldPrimitives, State::Missing, "no World");
        return;
    }

    SetItem("workspace_world", worldOffset, worldRediscovered ? State::Rediscovered : State::Verified,
            std::to_string(vector.count) + " parts" +
                (worldRediscovered ? " (World found by primitive-vector scan)" : ""));
    SetItem("world_primitives", vector.offset,
            vector.offset == RbxOffsets::WorldPrimitives ? State::Verified : State::Rediscovered,
            std::to_string(vector.valid) + "/" + std::to_string(vector.sampled) +
                " sampled parts valid (owner round trip)");
}

// ---------------------------------------------------------------- silent aim fields

// The client's own window, used only to turn the desktop cursor into client pixels so the
// cursor field can be checked the same way the overlay checks it (GetCursorPos + ScreenToClient).
struct WindowSearch {
    DWORD pid = 0;
    HWND best = nullptr;
    long bestArea = 0;
};

BOOL CALLBACK FindClientWindow(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<WindowSearch*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search->pid || !IsWindowVisible(window)) return TRUE;
    RECT client{};
    if (!GetClientRect(window, &client)) return TRUE;
    const long width = client.right - client.left;
    const long height = client.bottom - client.top;
    const long area = width > 0 && height > 0 ? width * height : 0;
    if (area > search->bestArea) {
        search->bestArea = area;
        search->best = window;
    }
    return TRUE;
}

// Cursor position in the client area of the Roblox window. False when the window is not found
// or the cursor is not over the client area (the field can only be checked while it is).
bool ClientCursor(DWORD pid, float& x, float& y, bool& focused) {
    WindowSearch search;
    search.pid = pid;
    EnumWindows(FindClientWindow, reinterpret_cast<LPARAM>(&search));
    if (search.best == nullptr) return false;
    const HWND foreground = GetForegroundWindow();
    focused = foreground != nullptr &&
              GetAncestor(foreground, GA_ROOT) == GetAncestor(search.best, GA_ROOT);
    POINT point{};
    if (!GetCursorPos(&point)) return false;
    if (!ScreenToClient(search.best, &point)) return false;
    RECT client{};
    if (!GetClientRect(search.best, &client)) return false;
    if (point.x < 0 || point.y < 0 || point.x > client.right || point.y > client.bottom) {
        return false;
    }
    x = static_cast<float>(point.x);
    y = static_cast<float>(point.y);
    return true;
}

// Scans `object` for the one aligned float pair that sits on the cursor (same 4 px match and
// unique-match rule the overlay's Experimental mouse method uses).
bool FindCursorPair(const Proc& process, uintptr_t object, float cursorX, float cursorY,
                    uintptr_t& offset) {
    if (object == 0) return false;
    unsigned char block[0x200]{};
    const std::size_t got = ReadPartial(process, object, block, sizeof(block));
    uintptr_t found = 0;
    int matches = 0;
    for (std::size_t at = 0; at + sizeof(float) * 2 <= got; at += sizeof(float)) {
        float pair[2];
        std::memcpy(pair, block + at, sizeof(pair));
        if (!std::isfinite(pair[0]) || !std::isfinite(pair[1])) continue;
        if (std::fabs(pair[0] - cursorX) > 4.0f || std::fabs(pair[1] - cursorY) > 4.0f) continue;
        found = at;
        ++matches;
    }
    if (matches != 1) return false;
    offset = found;
    return true;
}

std::string PairText(const float pair[2]) {
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%.0f, %.0f", static_cast<double>(pair[0]),
                  static_cast<double>(pair[1]));
    return buffer;
}

std::string PairText(float x, float y) {
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%.0f, %.0f", static_cast<double>(x),
                  static_cast<double>(y));
    return buffer;
}

std::string SizeText(float width, float height) {
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%.0f x %.0f", static_cast<double>(width),
                  static_cast<double>(height));
    return buffer;
}

std::string HexText(uintptr_t value) {
    char buffer[24]{};
    std::snprintf(buffer, sizeof(buffer), "%llX", static_cast<unsigned long long>(value));
    return buffer;
}

void VerifyAim(const Proc& process, Reader& reader, const Scene& scene) {
    const uintptr_t camera = scene.camera;
    if (camera == 0) {
        for (const char* key : {"camera_type", "camera_rotation", "camera_viewport",
                                "camera_viewport_size"}) {
            SetItem(key, *FindItem(key)->field->target, State::Missing, "no camera resolved");
        }
    } else {
        // CameraType: small enum (0=Eye .. 7=Orbital, 6=Scriptable seen live).
        uint32_t type = 0;
        if (Read(process, camera + RbxOffsets::CameraType, type) && type <= 8) {
            SetItem("camera_type", RbxOffsets::CameraType, State::Verified,
                    "type " + std::to_string(type));
        } else {
            SetItem("camera_type", RbxOffsets::CameraType, State::Missing,
                    "not a CameraType value in 0..8");
        }

        // Camera CFrame: 9 rotation floats (row-major, orthonormal rows) and the translation
        // 0x24 bytes later, which is CameraPosition when the two offsets are paired.
        float frame[12]{};
        float position[3]{};
        bool rotationOk = ReadBytes(process, camera + RbxOffsets::CameraRotation, frame, sizeof(frame));
        if (rotationOk) {
            for (int i = 0; i < 12 && rotationOk; ++i) rotationOk = std::isfinite(frame[i]);
        }
        if (rotationOk) {
            for (int row = 0; row < 3 && rotationOk; ++row) {
                const float* r = frame + row * 3;
                const float length = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                rotationOk = std::isfinite(length) && std::fabs(length - 1.0f) < 0.03f;
            }
            for (int a = 0; a < 3 && rotationOk; ++a) {
                for (int b = a + 1; b < 3 && rotationOk; ++b) {
                    const float* ra = frame + a * 3;
                    const float* rb = frame + b * 3;
                    rotationOk =
                        std::fabs(ra[0] * rb[0] + ra[1] * rb[1] + ra[2] * rb[2]) < 0.03f;
                }
            }
        }
        const bool positionOk =
            ReadBytes(process, camera + RbxOffsets::CameraPosition, position, sizeof(position)) &&
            std::isfinite(position[0]) && std::isfinite(position[1]) &&
            std::isfinite(position[2]) && std::fabs(position[0]) < 1.0e6f &&
            std::fabs(position[1]) < 1.0e6f && std::fabs(position[2]) < 1.0e6f;
        if (rotationOk) {
            std::string note = "orthonormal 3x3 rows";
            if (RbxOffsets::CameraPosition == RbxOffsets::CameraRotation + 0x24 && positionOk &&
                std::fabs(frame[9] - position[0]) <= 1.0e-2f &&
                std::fabs(frame[10] - position[1]) <= 1.0e-2f &&
                std::fabs(frame[11] - position[2]) <= 1.0e-2f) {
                note += ", translation equals CameraPosition";
            }
            SetItem("camera_rotation", RbxOffsets::CameraRotation, State::Verified, note);
        } else {
            SetItem("camera_rotation", RbxOffsets::CameraRotation, State::Missing,
                    "12 floats are not an orthonormal CFrame");
        }

        // The two coordinate spaces the silent-aim encodings read:
        //   CameraViewportSize - float pair (W, H) right behind the packed field
        //   CameraViewport     - packed int16 pair {x, y} that reads (W, H) while not spoofed
        float dims[2]{};
        const bool dimsOk =
            ReadBytes(process, camera + RbxOffsets::CameraViewportSize, dims, sizeof(dims)) &&
            std::isfinite(dims[0]) && std::isfinite(dims[1]) && dims[0] >= 320.0f &&
            dims[1] >= 240.0f && dims[0] <= 8192.0f && dims[1] <= 8192.0f;
        if (dimsOk) {
            SetItem("camera_viewport_size", RbxOffsets::CameraViewportSize, State::Verified,
                    PairText(dims));
        } else {
            SetItem("camera_viewport_size", RbxOffsets::CameraViewportSize, State::Missing,
                    "not a viewport-sized float pair");
        }

        float engineDims[4]{};
        const bool engineDimsOk =
            ReadBytes(process, scene.visual + RbxOffsets::VisualEngineDimensions, engineDims,
                      sizeof(engineDims)) &&
            std::isfinite(engineDims[0]) && std::isfinite(engineDims[1]) &&
            engineDims[0] >= 320.0f && engineDims[1] >= 240.0f && engineDims[0] <= 8192.0f &&
            engineDims[1] <= 8192.0f;
        if (engineDimsOk) {
            SetItem("visual_engine_dimensions", RbxOffsets::VisualEngineDimensions, State::Verified,
                    PairText(engineDims));
        } else {
            SetItem("visual_engine_dimensions", RbxOffsets::VisualEngineDimensions, State::Missing,
                    "not a viewport-sized float pair");
        }

        const bool haveDims = dimsOk || engineDimsOk;
        const float viewW = dimsOk ? dims[0] : engineDims[0];
        const float viewH = dimsOk ? dims[1] : engineDims[1];
        unsigned char raw[4]{};
        int fieldX = 0;
        int fieldY = 0;
        bool pairRead =
            ReadBytes(process, camera + RbxOffsets::CameraViewport, raw, sizeof(raw));
        if (pairRead) {
            uint32_t word = 0;
            std::memcpy(&word, raw, sizeof(word));
            const int low = static_cast<int>(word & 0xFFFFu);
            const int high = static_cast<int>((word >> 16) & 0xFFFFu);
            fieldX = low >= 0x8000 ? low - 0x10000 : low;
            fieldY = high >= 0x8000 ? high - 0x10000 : high;
        }
        const bool atRest = pairRead && haveDims &&
                            std::fabs(static_cast<float>(fieldX) - viewW) <= 8.0f &&
                            std::fabs(static_cast<float>(fieldY) - viewH) <= 8.0f;
        if (atRest) {
            SetItem("camera_viewport", RbxOffsets::CameraViewport, State::Verified,
                    "rest pair " + std::to_string(fieldX) + ", " + std::to_string(fieldY) +
                        " equals viewport " + SizeText(viewW, viewH));
        } else if (pairRead) {
            // Rediscover: the rest pair equals the viewport size, so scan the camera object for a
            // unique aligned packed pair that matches it. Nothing is changed on the client, and the
            // mouse does not need to move for this identity to hold.
            uintptr_t foundAt = 0;
            int matches = 0;
            if (haveDims) {
                std::vector<unsigned char> block(0x1000);
                const std::size_t got = ReadPartial(process, camera, block.data(), block.size());
                for (std::size_t at = 0; at + 4 <= got; at += 2) {
                    const uint16_t x = static_cast<uint16_t>(block[at]) |
                                       (static_cast<uint16_t>(block[at + 1]) << 8);
                    const uint16_t y = static_cast<uint16_t>(block[at + 2]) |
                                       (static_cast<uint16_t>(block[at + 3]) << 8);
                    const int px = x >= 0x8000 ? static_cast<int>(x) - 0x10000 : x;
                    const int py = y >= 0x8000 ? static_cast<int>(y) - 0x10000 : y;
                    if (std::fabs(static_cast<float>(px) - viewW) > 8.0f ||
                        std::fabs(static_cast<float>(py) - viewH) > 8.0f) {
                        continue;
                    }
                    foundAt = at;
                    ++matches;
                }
            }
            if (matches == 1) {
                SetItem("camera_viewport", foundAt, State::Rediscovered,
                        "unique rest pair in the camera (hint +0x" +
                            HexText(RbxOffsets::CameraViewport) + " read " +
                            std::to_string(fieldX) + ", " + std::to_string(fieldY) + ")");
            } else {
                SetItem("camera_viewport", RbxOffsets::CameraViewport, State::Missing,
                        "reads " + std::to_string(fieldX) + ", " + std::to_string(fieldY) +
                            " not viewport " + SizeText(viewW, viewH) + " (" +
                            std::to_string(matches) + " other candidates in the camera)");
            }
        } else {
            SetItem("camera_viewport", RbxOffsets::CameraViewport, State::Missing, "unreadable");
        }
    }

    // MouseService: the cursor field the mouse-position silent methods write.
    const uintptr_t service = scene.mouseService;
    if (service == 0) {
        for (const char* key : {"mouse_service_mouse_position", "mouse_service_input_object",
                                "mouse_service_input_object2"}) {
            SetItem(key, *FindItem(key)->field->target, State::Missing,
                    "no MouseService in the DataModel children");
        }
        return;
    }

    float cursorX = 0.0f;
    float cursorY = 0.0f;
    bool focused = false;
    const bool cursorKnown = ClientCursor(process.pid, cursorX, cursorY, focused);

    // InputObject: the object MouseService points at that actually holds the cursor.
    uintptr_t input = 0;
    uintptr_t inputSlot = RbxOffsets::MouseServiceInputObject;
    auto slotPointer = [&](uintptr_t slot, uintptr_t& value) {
        return ReadQ(process, service + slot, value) && Canonical(value) &&
               (value & 7) == 0 && !(value >= service && value < service + 0x1000);
    };
    uintptr_t candidate = 0;
    if (slotPointer(inputSlot, candidate) && reader.ClassIs(candidate, "InputObject")) {
        input = candidate;
        SetItem("mouse_service_input_object", inputSlot, State::Verified,
                "-> class InputObject");
    } else {
        const auto fields = FindFields(process, service, 0x1000, [&](uintptr_t field) {
            return reader.ClassIs(field, "InputObject");
        });
        if (!fields.empty()) {
            inputSlot = fields.front().first;
            input = fields.front().second;
            SetItem("mouse_service_input_object", inputSlot, State::Rediscovered,
                    "field whose target is class InputObject");
        }
    }
    if (input == 0) {
        SetItem("mouse_service_input_object", RbxOffsets::MouseServiceInputObject, State::Missing,
                "no field of MouseService points at an InputObject");
    }

    // The secondary slot is optional: published externals name 2 slots, but a build may keep a
    // non-pointer there. Only a pointer to another InputObject counts as verified.
    uintptr_t second = 0;
    const uintptr_t secondSlot = RbxOffsets::MouseServiceInputObject2;
    if (slotPointer(secondSlot, second) && second != input &&
        reader.ClassIs(second, "InputObject")) {
        SetItem("mouse_service_input_object2", secondSlot, State::Verified,
                "-> class InputObject");
    } else {
        uintptr_t rawValue = 0;
        ReadQ(process, service + secondSlot, rawValue);
        const auto fields = FindFields(process, service, 0x1000, [&](uintptr_t field) {
            return field != input && reader.ClassIs(field, "InputObject");
        });
        if (!fields.empty()) {
            SetItem("mouse_service_input_object2", fields.front().first, State::Rediscovered,
                    "second InputObject field");
        } else {
            char rawHex[32]{};
            std::snprintf(rawHex, sizeof(rawHex), "0x%llX",
                          static_cast<unsigned long long>(rawValue));
            SetItem("mouse_service_input_object2", secondSlot, State::Missing,
                    std::string("reads ") + rawHex + ", not an InputObject pointer on this build");
        }
    }

    // MousePosition offset: the cursor pair. Checked against the desktop cursor when it is over
    // the client; otherwise its readable value is reported without claiming it is the cursor.
    const uintptr_t positionOffset = RbxOffsets::MouseServiceMousePosition;
    float onInput[2]{0.0f, 0.0f};
    float onService[2]{0.0f, 0.0f};
    const bool inputReadable =
        input != 0 && ReadBytes(process, input + positionOffset, onInput, sizeof(onInput));
    const bool serviceReadable =
        ReadBytes(process, service + positionOffset, onService, sizeof(onService));
    const auto tracks = [&](const float pair[2], float x, float y) {
        return std::isfinite(pair[0]) && std::isfinite(pair[1]) &&
               std::fabs(pair[0] - x) <= 4.0f && std::fabs(pair[1] - y) <= 4.0f;
    };
    // The client only refreshes this field while its window receives input, so the cursor can be
    // compared with it reliably only while Roblox is the foreground window and the cursor is over
    // the client area. Otherwise a readable cursor-like pair is reported as "compiled" (not proven)
    // and the report says what to do to prove it.
    const bool plausible = inputReadable && std::isfinite(onInput[0]) && std::isfinite(onInput[1]) &&
                           onInput[0] >= -4096.0f && onInput[1] >= -4096.0f &&
                           onInput[0] <= 32768.0f && onInput[1] <= 32768.0f;
    if (cursorKnown && focused && inputReadable && tracks(onInput, cursorX, cursorY)) {
        SetItem("mouse_service_mouse_position", positionOffset, State::Verified,
                "InputObject+0x" + HexText(positionOffset) + " holds the cursor (" +
                    PairText(onInput) + ")");
    } else if (cursorKnown && focused) {
        uintptr_t foundAt = 0;
        if (FindCursorPair(process, input, cursorX, cursorY, foundAt)) {
            SetItem("mouse_service_mouse_position", foundAt, State::Rediscovered,
                    "unique cursor pair at InputObject+0x" + HexText(foundAt) +
                        " (hint read " + PairText(inputReadable ? onInput : onService) + ")");
        } else if (plausible) {
            SetItem("mouse_service_mouse_position", positionOffset, State::Missing,
                    "InputObject holds " + PairText(inputReadable ? onInput : onService) +
                        ", cursor is " + PairText(cursorX, cursorY) +
                        " - no unique pair in the InputObject matches (move the mouse over the "
                        "viewport while Roblox is focused and rerun)");
        } else {
            SetItem("mouse_service_mouse_position", positionOffset, State::Missing,
                    "InputObject does not hold a cursor-like float pair");
        }
    } else if (plausible) {
        std::string why = cursorKnown ? "the Roblox window is not focused" : "cursor outside the client";
        SetItem("mouse_service_mouse_position", positionOffset, State::Compiled,
                why + "; InputObject reads " + PairText(onInput) +
                    (serviceReadable ? ", MouseService reads " + PairText(onService) : "") +
                    " - focus the game with the cursor over the viewport and rerun to prove it");
    } else {
        SetItem("mouse_service_mouse_position", positionOffset, State::Missing,
                "InputObject unreadable or does not hold a cursor-like float pair");
    }
}

// ---------------------------------------------------------------- output

void PrintReport() {
    std::printf("\n%-34s %-12s %-16s %s\n", "key", "value", "state", "note");
    std::printf("%-34s %-12s %-16s %s\n", "---", "-----", "-----", "----");
    for (const Item& item : gItems) {
        std::printf("%-34s 0x%-10llX %-16s %s\n", item.field->key,
                    static_cast<unsigned long long>(item.value), StateName(item.state),
                    item.note.c_str());
    }
}

const char* BuildText(const Proc& process) {
    return process.buildId.empty() ? RbxOffsets::kBuild : process.buildId.c_str();
}

bool WriteIni(const std::wstring& path, const Scene& scene, const Proc& process) {
    std::ofstream file(path);
    if (!file) return false;
    file << "# rbxdump " << kDumpApi << " - offsets rediscovered from the running client\n";
    file << "# states: verified = read back from the live client, rediscovered = found by\n";
    file << "# search, compiled = table value that still read back, missing = could not confirm.\n";
    file << "build=" << BuildText(process) << "\n";
    for (const Item& item : gItems) {
        file << item.field->key << "=0x" << std::hex << std::uppercase << item.value << std::dec
             << "  # " << StateName(item.state);
        if (!item.note.empty()) file << " - " << item.note;
        file << "\n";
    }
    file << "# resolved: open 0x" << std::hex << scene.visual << " dm 0x" << scene.holder.dataModel
         << " ws 0x" << scene.workspace << " cam 0x" << scene.camera << " humanoid 0x"
         << scene.humanoid << std::dec << "\n";
    return true;
}

bool WriteHeader(const std::wstring& path, const Proc& process) {
    std::ofstream file(path);
    if (!file) return false;
    file << "#pragma once\n\n#include <cstdint>\n#include <string>\n\n";
    file << "// Generated by rbxdump " << kDumpApi << " from " << BuildText(process) << ".\n";
    file << "// Drop-in replacement for src/offsets_roblox.hpp when you prefer compiling the\n";
    file << "// table in instead of loading offsets.live.ini at startup.\n";
    file << "namespace RbxOffsets {\n\n";
    file << "inline constexpr char kBuild[] = \"" << BuildText(process) << "\";\n\n";
    file << "inline std::string kActiveBuild = kBuild;\n";
    file << "inline std::string kTableSource = \"compiled\";\n\n";
    for (const Item& item : gItems) {
        file << "inline uintptr_t " << item.field->name << " = 0x" << std::hex << std::uppercase
             << item.value << std::dec << ";  // " << StateName(item.state);
        if (!item.note.empty()) file << " - " << item.note;
        file << "\n";
    }
    file << "\n}  // namespace RbxOffsets\n";
    return true;
}

// ---------------------------------------------------------------- check-ini mode

int CheckIni(const std::wstring& path, const std::string& buildId) {
    std::string detail;
    const bool ok = LiveOffsets::LoadFrom(path, buildId, detail);
    std::printf("ini %s\n", ok ? "applied" : "ignored");
    std::printf("detail: %s\n", detail.c_str());
    std::printf("active build: %s\n", RbxOffsets::kActiveBuild.c_str());
    std::printf("source: %s\n\n", RbxOffsets::kTableSource.c_str());
    std::printf("%-34s %s\n", "key", "value");
    std::printf("%-34s %s\n", "---", "-----");
    for (const Field& field : kFields) {
        std::printf("%-34s 0x%llX\n", field.key,
                    static_cast<unsigned long long>(*field.target));
    }
    return ok ? 0 : 1;
}

std::wstring ExeDirectory() {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return {};
    std::wstring file(path, length);
    const std::size_t slash = file.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return file.substr(0, slash + 1);
}

// A console program started by double-click dies with its console, taking the report with
// it. Detect that case (parent is explorer.exe) and hold the window open.
bool LaunchedFromExplorer() {
    const DWORD self = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD parent = 0;
    std::wstring parentName;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == self) {
                parent = entry.th32ParentProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    if (parent != 0) {
        PROCESSENTRY32W parentEntry{};
        parentEntry.dwSize = sizeof(parentEntry);
        if (Process32FirstW(snapshot, &parentEntry)) {
            do {
                if (parentEntry.th32ProcessID == parent) {
                    parentName = parentEntry.szExeFile;
                    break;
                }
            } while (Process32NextW(snapshot, &parentEntry));
        }
    }
    CloseHandle(snapshot);
    return _wcsicmp(parentName.c_str(), L"explorer.exe") == 0;
}

}  // namespace

int RunDump(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    std::wstring outputDirectory;
    std::wstring checkPath;
    std::string checkBuild;
    std::wstring processName = L"RobloxPlayerBeta.exe";
    DWORD pid = 0;
    bool deep = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = Widen(argv[i]);
        if (arg == L"--out" && i + 1 < argc) {
            outputDirectory = Widen(argv[++i]);
        } else if (arg == L"--pid" && i + 1 < argc) {
            pid = static_cast<DWORD>(std::atoi(argv[++i]));
        } else if (arg == L"--process" && i + 1 < argc) {
            processName = Widen(argv[++i]);
        } else if (arg == L"--deep") {
            deep = true;
        } else if (arg == L"--check-ini" && i + 1 < argc) {
            checkPath = Widen(argv[++i]);
        } else if (arg == L"--help" || arg == L"-h") {
            std::printf("rbxdump: rediscover Roblox client offsets for the overlay\n"
                        "  rbxdump [--pid N] [--process name.exe] [--out dir] [--deep]\n"
                        "  rbxdump --check-ini <file> [build]\n");
            return 0;
        } else if (!arg.empty() && arg[0] != L'-' && !checkPath.empty() && checkBuild.empty()) {
            checkBuild = Narrow(arg);
        }
    }

    if (!checkPath.empty()) {
        if (checkBuild.empty()) {
            std::ifstream file(checkPath);
            std::string line;
            while (std::getline(file, line)) {
                if (line.rfind("build=", 0) == 0) {
                    checkBuild = line.substr(6);
                    while (!checkBuild.empty() &&
                           (checkBuild.back() == '\r' || checkBuild.back() == ' ')) {
                        checkBuild.pop_back();
                    }
                    break;
                }
            }
        }
        if (checkBuild.empty()) {
            std::printf("no build= line in %s\n", Narrow(checkPath).c_str());
            return 1;
        }
        return CheckIni(checkPath, checkBuild);
    }

    Proc process;
    std::printf("rbxdump %d\n", kDumpApi);
    if (!OpenTarget(process, processName, pid)) return 2;

    std::printf("pid           : %lu\n", process.pid);
    std::printf("module base   : 0x%llX\n", static_cast<unsigned long long>(process.base));
    std::printf("module size   : %zu\n", process.size);
    std::printf("module path   : %s\n", Narrow(process.path).c_str());
    if (process.buildId.empty()) {
        std::printf("WARNING: the image path carries no version-* directory, so the overlay\n"
                    "         cannot match this build id and will not load the table.\n");
    } else {
        std::printf("build id      : %s\n", process.buildId.c_str());
        if (process.buildId != RbxOffsets::kBuild) {
            std::printf("note          : compiled table is %s; its values are used as hints and\n"
                        "                are re-verified before they are reported.\n",
                        RbxOffsets::kBuild);
        }
    }

    for (const Field& field : kFields) {
        gItems.push_back({&field, *field.target, State::Compiled, {}});
    }

    Reader reader(process);
    Scene scene;

    std::printf("[1/5] module sections\n");
    const std::vector<Section> sections = ReadSections(process);
    if (sections.empty()) {
        std::printf("could not read the PE headers\n");
        return 3;
    }

    std::printf("[2/5] scanning writable sections for the static pointers\n");
    const std::vector<Slot> slots = ScanWritableSlots(process, sections);

    std::printf("[3/5] locating the VisualEngine\n");
    if (!FindVisualEngine(process, reader, slots, deep, scene)) {
        std::printf("the render object could not be located. Nothing was written.\n");
        return 4;
    }
    std::printf("      visual engine 0x%llX (slot +0x%llX)\n",
                static_cast<unsigned long long>(scene.visual),
                static_cast<unsigned long long>(scene.visualSlot - process.base));
    FindFakeDataModelSlot(process, slots, scene);

    std::printf("[4/5] object graph\n");
    std::printf("      holder 0x%llX -> data model 0x%llX (field +0x%llX)\n",
                static_cast<unsigned long long>(scene.holder.object),
                static_cast<unsigned long long>(scene.holder.dataModel),
                static_cast<unsigned long long>(scene.holder.offset));

    std::unordered_map<uintptr_t, WorkspaceHit> workspaceCache;
    const WorkspaceHit workspace =
        FindWorkspace(process, reader, workspaceCache, scene.holder.dataModel);
    if (!workspace.ok) {
        std::printf("      no Workspace behind the DataModel; the class-name layout changed.\n");
        return 4;
    }
    scene.workspace = workspace.workspace;
    scene.workspaceOffset = workspace.offset;
    std::printf("      workspace 0x%llX (field +0x%llX)\n",
                static_cast<unsigned long long>(scene.workspace),
                static_cast<unsigned long long>(scene.workspaceOffset));

    FindCamera(process, reader, scene);
    FindPlayers(process, reader, scene);
    FindMouseService(process, reader, scene);
    FindLocalPlayer(process, reader, scene);
    std::printf("      camera 0x%llX subject 0x%llX (%s) players 0x%llX local 0x%llX mouse 0x%llX\n",
                static_cast<unsigned long long>(scene.camera),
                static_cast<unsigned long long>(scene.subject),
                reader.ClassOf(scene.subject).c_str(),
                static_cast<unsigned long long>(scene.players),
                static_cast<unsigned long long>(scene.localPlayer),
                static_cast<unsigned long long>(scene.mouseService));

    // Static pointers and object-graph fields that were rediscovered.
    if (scene.visualSlot != 0) {
        SetItem("visual_engine_pointer", scene.visualSlot - process.base, State::Rediscovered,
                "slot of the object holding the view matrix");
    }
    if (scene.fakeSlot != 0) {
        SetItem("fake_data_model_pointer", scene.fakeSlot - process.base, State::Rediscovered,
                "slot pointing at the DataModel holder");
    } else {
        FindItem("fake_data_model_pointer")->note =
            "no writable slot holds the holder; the VisualEngine path is used";
    }
    SetItem("visual_engine_view_matrix", scene.viewMatrixOffset, State::Rediscovered, {});
    SetItem("data_model_workspace", scene.workspaceOffset, State::Rediscovered, {});
    if (scene.cameraOffset != 0) {
        SetItem("workspace_current_camera", scene.cameraOffset, State::Rediscovered, {});
    } else {
        SetItem("workspace_current_camera", RbxOffsets::WorkspaceCurrentCamera, State::Missing,
                "no camera pointer in the Workspace");
    }
    if (scene.subjectOffset != 0) {
        SetItem("camera_subject", scene.subjectOffset, State::Rediscovered, {});
    } else {
        SetItem("camera_subject", RbxOffsets::CameraSubject, State::Missing,
                "camera has no subject (client not in a place?)");
    }

    if (scene.holder.identity) {
        SetItem("fake_data_model_real_data_model", RbxOffsets::FakeDataModelRealDataModel,
                State::Compiled, "VisualEngine holds the DataModel itself; this field is unused");
    } else {
        SetItem("fake_data_model_real_data_model", scene.holder.offset, State::Rediscovered, {});
    }

    {
        uintptr_t value = 0;
        if (ReadQ(process, scene.visual + RbxOffsets::VisualEngineFakeDataModel, value) &&
            value == scene.holder.object) {
            SetItem("visual_engine_fake_data_model", RbxOffsets::VisualEngineFakeDataModel,
                    State::Verified, {});
        } else {
            const auto fields = FindFields(process, scene.visual, 0x4000, [&](uintptr_t candidate) {
                return candidate == scene.holder.object;
            });
            if (!fields.empty()) {
                SetItem("visual_engine_fake_data_model", fields.front().first,
                        State::Rediscovered, {});
            } else {
                SetItem("visual_engine_fake_data_model", RbxOffsets::VisualEngineFakeDataModel,
                        State::Missing, "VisualEngine -> DataModel holder not found");
            }
        }
    }

    if (scene.localPlayer != 0 && scene.localOffset != 0) {
        SetItem("players_local_player", scene.localOffset, State::Rediscovered, {});
    } else {
        SetItem("players_local_player", RbxOffsets::PlayersLocalPlayer, State::Missing,
                "no local Player (client not in a place?)");
    }
    if (scene.playerModelOffset != 0) {
        SetItem("player_model_instance", scene.playerModelOffset, State::Rediscovered, {});
    } else {
        SetItem("player_model_instance", RbxOffsets::PlayerModelInstance, State::Missing,
                "no character Model on the local Player");
    }
    if (scene.teamOffset != 0) {
        SetItem("player_team", scene.teamOffset, State::Rediscovered, {});
    } else {
        SetItem("player_team", RbxOffsets::PlayerTeam, State::Missing,
                "no Team on the local Player (game without teams?)");
    }

    // Reflection offsets are proven by every successful class/name read above.
    if (reader.classCache.size() > 0) {
        for (const char* key : {"instance_class_descriptor", "class_descriptor_name",
                                "instance_name_container", "std_string_size", "std_string_capacity",
                                "instance_children_start", "child_slot_stride"}) {
            SetItem(key, *FindItem(key)->field->target, State::Verified, {});
        }
    }

    std::printf("[5/5] verifying field offsets\n");
    VerifyHumanoid(process, reader, scene);
    VerifyWorld(process, scene);

    {
        float xyz[3]{};
        if (ReadBytes(process, scene.camera + RbxOffsets::CameraPosition, xyz, sizeof(xyz)) &&
            std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2]) &&
            std::fabs(xyz[0]) < 1.0e6f && std::fabs(xyz[1]) < 1.0e6f &&
            std::fabs(xyz[2]) < 1.0e6f) {
            SetItem("camera_position", RbxOffsets::CameraPosition, State::Verified, {});
        } else {
            SetItem("camera_position", RbxOffsets::CameraPosition, State::Missing,
                    "no plausible vec3");
        }
        // Camera.FieldOfView is stored in radians on the live client (0.8727 = 50 deg on
        // version-70bb79661b974de9), so the sane range is radians, not degrees.
        float fov = 0.0f;
        if (ReadF32(process, scene.camera + RbxOffsets::CameraFieldOfView, fov) &&
            std::isfinite(fov) && fov > 0.1f && fov < 3.2f) {
            SetItem("camera_field_of_view", RbxOffsets::CameraFieldOfView, State::Verified,
                    std::to_string(fov) + " rad (" + std::to_string(fov * 57.29578f) + " deg)");
        } else {
            SetItem("camera_field_of_view", RbxOffsets::CameraFieldOfView, State::Missing,
                    "no plausible field of view in radians");
        }
    }
    VerifyAim(process, reader, scene);

    PrintReport();

    const std::wstring directory = outputDirectory.empty() ? ExeDirectory() : outputDirectory;
    if (directory.empty()) {
        std::printf("\ncannot resolve the output directory; pass --out\n");
        return 5;
    }
    std::wstring prefix = directory;
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/') prefix += L'\\';
    const std::wstring iniPath = prefix + L"offsets.live.ini";
    const std::wstring headerPath = prefix + L"offsets.dumped.hpp";

    if (!WriteIni(iniPath, scene, process)) {
        std::printf("\ncould not write %s\n", Narrow(iniPath).c_str());
        return 5;
    }
    WriteHeader(headerPath, process);
    std::printf("\nwrote %s\n", Narrow(iniPath).c_str());
    std::printf("wrote %s\n", Narrow(headerPath).c_str());
    std::printf("\nRestart the overlay: it loads offsets.live.ini when build=%s matches.\n",
                BuildText(process));

    CloseHandle(process.handle);
    return 0;
}

// Console entry: run the dump, then keep the window open when it was double-clicked,
// because otherwise the report scrolls away with the console.
int main(int argc, char** argv) {
    const int code = RunDump(argc, argv);
    if (LaunchedFromExplorer()) {
        std::printf("\npress Enter to close this window");
        std::fflush(stdout);
        (void)std::getchar();
    }
    return code;
}
