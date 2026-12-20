#include "game.hpp"

#include "kernel.hpp"
#include "live_offsets.hpp"
#include "offsets_roblox.hpp"
#include "syscall.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace {

// Wall-clock seconds from QueryPerformanceCounter. GetTickCount64 is 15.6 ms coarse, which is
// useless as a per-call work budget.
double NowQpcSeconds() {
    static const double frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart > 0 ? static_cast<double>(value.QuadPart) : 1.0;
    }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) / frequency;
}

// Per-call ceiling for the chunked world walks. The primitive count passed in from the loop is
// already a bound; this one keeps the time cost per frame flat no matter how slow a single read is
// for the client at that moment.
constexpr double kScanBudgetSeconds = 0.0015;

bool Canonical(uint64_t value) {
    return value > 0x10000ULL && value < 0x00007FFFFFFFFFFFULL;
}

bool Finite(float value) {
    return std::isfinite(value) != 0;
}

bool PlausiblePoint(const Vec3& point) {
    if (!Finite(point.x) || !Finite(point.y) || !Finite(point.z)) return false;
    return std::fabs(point.x) < 1.0e6f && std::fabs(point.y) < 1.0e6f && std::fabs(point.z) < 1.0e6f;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Occluder grid cell edge in studs. A part that fits in one cell is bucketed in every cell it
// overlaps; anything rotated or larger than a cell goes to the always list instead, so a ray
// never has to trust a single-cell lookup for a big wall.
constexpr float kOccluderCell = 16.0f;
constexpr float kRayInfinity = 1.0e30f;

int CellIndex(float value) {
    return static_cast<int>(std::floor(value / kOccluderCell));
}

std::uint64_t CellKey(int x, int y, int z) {
    return (static_cast<std::uint64_t>(x & 0x1FFFFF) << 42) |
           (static_cast<std::uint64_t>(y & 0x1FFFFF) << 21) |
           static_cast<std::uint64_t>(z & 0x1FFFFF);
}

float DistanceSquared(const Vec3& a, const Vec3& b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

Vec3 Normalize(const Vec3& value) {
    const float length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
    if (length < 1.0e-6f) return Vec3{};
    return Vec3{value.x / length, value.y / length, value.z / length};
}

Vec3 Cross(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Rejects anything that is not a rotation: a wrong field read gives a matrix that is not
// orthonormal, and flying along it moves the character in a fixed, arbitrary world direction.
bool IsRotation(const float m[9]) {
    const Vec3 row0{m[0], m[1], m[2]};
    const Vec3 row1{m[3], m[4], m[5]};
    const Vec3 row2{m[6], m[7], m[8]};
    auto unit = [](const Vec3& v) {
        const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        return std::fabs(length - 1.0f) < 0.02f;
    };
    auto orthogonal = [](const Vec3& a, const Vec3& b) {
        return std::fabs(a.x * b.x + a.y * b.y + a.z * b.z) < 0.02f;
    };
    return unit(row0) && unit(row1) && unit(row2) && orthogonal(row0, row1) &&
           orthogonal(row1, row2) && orthogonal(row0, row2);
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
    for (const wchar_t c : id) out.push_back(static_cast<char>(c));  // build ids are ASCII
    return out;
}

}  // namespace

void Game::Refresh() {
    const GameStatus previous = m_status;
    m_status = GameStatus{};
    // The character tier is written by RefreshCharacter's slow pass, which runs at 20 Hz. This
    // refresh runs at 2 Hz and resets the whole status first, so a refresh that lands inside the
    // slow pass's 50 ms fast window used to leave humanoid/walkSpeed/flyReady zeroed and gate
    // fly, speed and jump off until the next slow pass. Carry the last validated character state
    // across the reset; every writer re-checks HumanoidIsLive before touching it, so a pointer
    // kept here for one more frame cannot be written into a freed object.
    m_status.humanoid = previous.humanoid;
    m_status.humanoidValid = previous.humanoidValid;
    m_status.walkSpeed = previous.walkSpeed;
    m_status.health = previous.health;
    m_status.flyReady = previous.flyReady;
    m_status.rootPart = previous.rootPart;
    m_status.primitive = previous.primitive;
    m_status.position = previous.position;
    m_status.subjectName = previous.subjectName;
    m_status.subjectClass = previous.subjectClass;
    m_status.subjectIsHumanoid = previous.subjectIsHumanoid;
    m_status.subjectRejected = previous.subjectRejected;
    m_status.humanoidNote = previous.humanoidNote;

    // A refresh that loses one read must not read as "the game went away". Before this, a single
    // failed reflection read or child-list walk inside the 2 Hz refresh zeroed resolved and
    // viewUsable, and every ESP box, the radar and the aim assist stayed blank until the next
    // refresh succeeded: the "gone for a second, then back" the user reports. Liveness is decided
    // above by the process and transport checks; below that, keep the last validated render state
    // and only record why this pass failed. Every consumer validates the class of an address
    // before using it, so a stale-for-500 ms status can be refused but never dereferenced blind.
    auto transient = [&](const char* reason) {
        if (!previous.resolved) {
            m_status.failReason = reason;
            return;
        }
        GameStatus kept = previous;
        kept.failReason = reason;
        // Fields owned by the entity pass, not by this refresh, stay as they are now.
        kept.scanRunning = m_scanActive;
        kept.scanPhase = m_scanPhase;
        kept.primitiveCount = m_primitiveCount;
        kept.candidateModels = m_modelCount;
        kept.characterCount = static_cast<int>(m_entities.size());
        m_status = kept;
    };

    if (m_target == nullptr) {
        m_status.failReason = "no target";
        return;
    }
    const TargetStatus& target = m_target->Status();
    if (!target.processFound || target.pid == 0) {
        m_status.failReason = "client not running";
        return;
    }
    // Handle or driver: whichever transport is live. Kernel mode never opens the target at all
    // when the client refuses a handle, so this is the gate that has to know about it.
    if (!target.memoryAvailable) {
        m_status.failReason = target.kernelOpen ? "no memory transport (kernel lacks read or base)"
                                                : "no process handle";
        return;
    }

    m_status.buildId = ExtractBuildId(target.imagePath);
    m_status.buildKnown = !m_status.buildId.empty();
    // A client build newer than the compiled table can still be read: rbxdump writes the
    // running build's values to offsets.live.ini, which is applied only on an exact build
    // match. Without a match the compiled values stay in place and writes stay gated.
    LiveOffsets::EnsureLoaded(m_status.buildId);
    m_status.buildMatches = m_status.buildKnown && m_status.buildId == RbxOffsets::kActiveBuild;
    m_status.tableSource = LiveOffsets::Status();

    const uintptr_t base = ModuleBase();
    if (base == 0) {
        transient("module base unknown");
        return;
    }

    uintptr_t dataModel = 0;
    std::string workspaceName;
    bool found = false;

    // VisualEngine owns the place renderer; its FakeDataModel follows the game DataModel.
    const uintptr_t visual = [&] {
        uintptr_t value = 0;
        Read(base + RbxOffsets::VisualEnginePointer, value);
        return value;
    }();
    m_visual = visual != 0 && Canonical(visual) ? visual : 0;
    if (visual != 0 && Canonical(visual)) {
        uintptr_t fake = 0;
        if (Read(visual + RbxOffsets::VisualEngineFakeDataModel, fake) && Canonical(fake)) {
            found = TryDataModel(fake, dataModel, workspaceName);
            if (found) {
                m_status.staticPointer = base + RbxOffsets::VisualEnginePointer;
                m_status.fakeDataModel = fake;
            }
        }
    }

    // Fallback: the static FakeDataModel pointer (this is the LuaApp DataModel on the
    // home screen, so it is only accepted when nothing better resolved).
    if (!found) {
        uintptr_t first = 0;
        if (Read(base + RbxOffsets::FakeDataModelPointer, first) && Canonical(first)) {
            m_status.staticPointer = base + RbxOffsets::FakeDataModelPointer;
            m_status.fakeDataModel = first;
            found = TryDataModel(first, dataModel, workspaceName);
            if (!found) {
                uintptr_t second = 0;
                if (Read(first, second) && Canonical(second)) {
                    found = TryDataModel(second, dataModel, workspaceName);
                    if (found) m_status.fakeDataModel = second;
                }
            }
        }
    }

    if (!found) {
        transient("DataModel/Workspace did not validate (offsets do not match this build?)");
        return;
    }

    m_status.dataModel = dataModel;
    ReadInstanceName(dataModel, m_status.dataModelName);
    // Place identity from the DataModel (Skid-Hub dump 0.751.0.7511594). Only trusted when the
    // object's class descriptor says DataModel and both ids are positive; a wrong offset lands on
    // other fields and fails that check instead of showing a made-up place id.
    {
        std::string dataModelClass;
        int64_t gameId = 0;
        int64_t placeId = 0;
        int64_t creatorId = 0;
        int32_t placeVersion = 0;
        if (ReadClassName(dataModel, dataModelClass) && dataModelClass == "DataModel" &&
            Read(dataModel + RbxOffsets::DataModelGameId, gameId) &&
            Read(dataModel + RbxOffsets::DataModelPlaceId, placeId) &&
            Read(dataModel + RbxOffsets::DataModelCreatorId, creatorId) &&
            Read(dataModel + RbxOffsets::DataModelPlaceVersion, placeVersion) &&
            gameId > 0 && placeId > 0 && creatorId >= 0 && placeVersion >= 0 &&
            placeId < 9000000000000000LL && gameId < 9000000000000000LL) {
            m_status.gameId = gameId;
            m_status.placeId = placeId;
            m_status.creatorId = creatorId;
            m_status.placeVersion = placeVersion;
            m_status.placeKnown = true;
        }
    }
    m_status.workspace = [&] {
        uintptr_t value = 0;
        Read(dataModel + RbxOffsets::DataModelWorkspace, value);
        return value;
    }();
    m_status.workspaceName = workspaceName;

    m_status.reflectionOk = ReadClassName(m_status.workspace, m_status.workspaceClass);
    if (m_status.reflectionOk) ReadClassName(dataModel, m_status.dataModelClass);

    uintptr_t camera = 0;
    if (Read(m_status.workspace + RbxOffsets::WorkspaceCurrentCamera, camera) && Canonical(camera)) {
        m_status.camera = camera;
        ReadInstanceName(camera, m_status.cameraName);
        ReadClassName(camera, m_status.cameraClass);
    }

    // Players service and local player, through the instance child list. This supplies the
    // names, teams and the local flag for the entity source; the primitive scan stays as
    // the fallback for builds/games where the child layout does not validate.
    m_players = 0;
    m_localPlayer = 0;
    m_localModel = 0;
    // Re-resolved on every refresh, not only when still zero: after a place change or a rejoin
    // these point at objects the client has freed, and the WORLD page and silent aim would keep
    // writing into whatever the allocator reused them for.
    m_lighting = 0;
    m_mouseService = 0;
    m_terrain = 0;
    std::vector<uintptr_t> services;
    if (ReadChildren(m_status.dataModel, services)) {
        for (const uintptr_t child : services) {
            std::string className;
            if (ReadClassName(child, className) && className == "Players") {
                m_players = child;
                break;
            }
        }
        if (m_players == 0) {
            for (const uintptr_t child : services) {
                std::string name;
                if (ReadInstanceName(child, name) && name == "Players") {
                    m_players = child;
                    break;
                }
            }
        }
        if (m_players != 0) {
            uintptr_t local = 0;
            if (Read(m_players + RbxOffsets::PlayersLocalPlayer, local) && Canonical(local)) {
                m_localPlayer = local;
                uint64_t localTeam = 0;
                if (Read(local + RbxOffsets::PlayerTeam, localTeam)) {
                    m_status.localTeam = localTeam;
                    m_status.localTeamKnown = true;
                }
                // The character model is what the primitive scan can recognise; the Player object
                // itself never appears in that list.
                uintptr_t localModel = 0;
                if (Read(local + RbxOffsets::PlayerModelInstance, localModel) &&
                    Canonical(localModel)) {
                    m_localModel = localModel;
                }
            }
        }

        // Two more services share this list: Lighting drives the WORLD page, MouseService is the
        // silent-aim write target. Both are matched by class name and refused if absent, so the
        // features stay gated instead of writing into a guessed address.
        for (const uintptr_t child : services) {
            if (m_lighting != 0 && m_mouseService != 0) break;
            std::string className;
            if (!ReadClassName(child, className) || !Canonical(child)) continue;
            if (m_lighting == 0 && className == "Lighting") m_lighting = child;
            if (m_mouseService == 0 && className == "MouseService") m_mouseService = child;
        }
    }

    // Terrain is a child of Workspace, not a DataModel service. The wall-bang pass needs it by
    // identity so it can leave the terrain block out of the CanQuery clear.
    if (m_status.workspace != 0) {
        std::vector<uintptr_t> workspaceChildren;
        if (ReadChildren(m_status.workspace, workspaceChildren)) {
            for (const uintptr_t child : workspaceChildren) {
                std::string className;
                if (Canonical(child) && ReadClassName(child, className) && className == "Terrain") {
                    m_terrain = child;
                    break;
                }
            }
        }
    }

    m_status.resolved = true;
    RefreshCharacter();
}

bool Game::TryDataModel(uintptr_t holder, uintptr_t& dataModel, std::string& workspaceName) const {
    uintptr_t candidate = 0;
    if (!Read(holder + RbxOffsets::FakeDataModelRealDataModel, candidate) || !Canonical(candidate)) {
        return false;
    }
    uintptr_t workspace = 0;
    if (!Read(candidate + RbxOffsets::DataModelWorkspace, workspace) || !Canonical(workspace)) {
        return false;
    }
    // Prefer the class descriptor: it is the engine's own answer for what this object is, and it
    // does not depend on the instance still being named "Workspace".
    std::string className;
    if (ReadClassName(workspace, className)) {
        if (className != "Workspace") return false;
    } else {
        std::string name;
        if (!ReadInstanceName(workspace, name)) return false;
        if (Lower(name) != "workspace") return false;
    }

    ReadInstanceName(workspace, workspaceName);
    dataModel = candidate;
    return true;
}

void Game::ForceRescan() {
    // Everything cached about the client is thrown away: the next Refresh() re-walks the chain,
    // the next TickEntities() rebuilds the entity list, the next TickOccluders() rebuilds the
    // visibility geometry and the next RefreshCharacter() re-reads class names and the subject.
    m_entities.clear();
    m_entitiesFromPlayers = false;
    m_scanActive = false;
    m_scanPhase = 0;
    m_lastScanFinish = -1.0;
    m_lastCharacterSlow = -1.0;
    m_lastOccluderFinish = -1.0;
    m_occluderScanActive = false;
    m_scanOccluders.clear();
    m_occluderPrimitives.clear();
    m_occluders.clear();
    m_occluderGrid.clear();
    m_occluderAlways.clear();
    m_occludersReady = false;
    m_rootHumanoid = 0;
    m_rootPart = 0;
    m_unresolvedSince = -1.0;
    m_status = GameStatus{};
}

bool Game::RefreshCharacter() {
    if (!m_status.resolved) return false;

    // The render matrix is uploaded per frame, so it is read every frame, not every 500 ms.
    RefreshView();

    uintptr_t camera = 0;
    if (!Read(m_status.workspace + RbxOffsets::WorkspaceCurrentCamera, camera) || !Canonical(camera)) {
        m_status.humanoidValid = false;
        m_status.flyReady = false;
        m_status.humanoidNote = "Workspace.CurrentCamera unreadable";
        return false;
    }
    // Identity only: the address is re-read every call because silent aim writes through it and a
    // stale camera pointer after a respawn must never be used. Everything below it is class checks,
    // name strings and the subject walk, which cost a dozen reads apiece and change at most once a
    // frame, so it runs at 20 Hz instead of at the frame rate.
    m_status.camera = camera;

    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_lastCharacterSlow >= 0.0 && now - m_lastCharacterSlow < 0.05) {
        // Fast tier: the root part position feeds the movement solver every tick, so it stays at
        // full rate; it is two reads.
        ResolveRootPosition();
        return true;
    }
    m_lastCharacterSlow = now;

    ReadClassName(camera, m_status.cameraClass);

    uintptr_t humanoid = 0;
    bool subjectIsHumanoid = false;
    m_status.subjectRejected.clear();
    m_status.subjectIsHumanoid = false;
    if (Read(camera + RbxOffsets::CameraSubject, humanoid) && Canonical(humanoid)) {
        // Class gate before any write path is allowed near this object. CameraSubject is a
        // Humanoid while walking but can be a Seat / VehicleSeat BasePart while driving, or a
        // plain Part in games that run their own camera; writing the Humanoid field offsets into
        // such an object would corrupt it, so a readable class must say Humanoid.
        std::string subjectClass;
        const bool haveClass = ReadClassName(humanoid, subjectClass);
        m_status.subjectClass = subjectClass;
        subjectIsHumanoid = haveClass && subjectClass == "Humanoid";
        m_status.subjectIsHumanoid = subjectIsHumanoid;
        if (haveClass && !subjectIsHumanoid) {
            m_status.subjectRejected = subjectClass;
            ReadInstanceName(humanoid, m_status.subjectName);
        }
    } else {
        humanoid = 0;
        m_status.subjectClass.clear();
    }

    if (!subjectIsHumanoid) {
        // Fallback: the local character's own Humanoid, found through the Players chain instead
        // of the camera. Measured need (2026-12-11 dump): with CameraSubject pointing at a Part,
        // the subject path resolved no Humanoid at all, which gated fly, speed, noclip and
        // hide-self off even though the local entity scanned fine. The class is verified on the
        // way, so the offsets below are still only applied to an object that says Humanoid.
        uintptr_t localHumanoid = 0;
        if (!ResolveLocalHumanoid(localHumanoid)) {
            m_status.humanoid = 0;
            m_status.humanoidValid = false;
            m_status.flyReady = false;
            m_status.humanoidNote = m_localModel == 0
                                        ? "no local character model"
                                        : "local model has no readable Humanoid child";
            return false;
        }
        humanoid = localHumanoid;
        ReadInstanceName(humanoid, m_status.subjectName);
    }

    float walkSpeed = 0.0f;
    if (!Read(humanoid + RbxOffsets::HumanoidWalkSpeed, walkSpeed) ||
        !Finite(walkSpeed) || walkSpeed < 0.0f || walkSpeed > 1000.0f) {
        m_status.humanoidValid = false;
        m_status.flyReady = false;
        m_status.humanoidNote = "Humanoid.WalkSpeed rejected (offset " +
                               std::to_string(RbxOffsets::HumanoidWalkSpeed) + ")";
        return false;
    }
    m_status.humanoidNote.clear();

    m_status.humanoid = humanoid;
    m_status.walkSpeed = walkSpeed;
    m_status.humanoidValid = true;
    ReadInstanceName(humanoid, m_status.subjectName);
    ReadMoveDirection(humanoid);

    float health = 0.0f;
    if (Read(humanoid + RbxOffsets::HumanoidHealth, health)) m_status.health = health;

    m_status.flyReady = false;

    std::string rootName;
    if (m_rootHumanoid != humanoid || m_rootPart == 0 || !ReadInstanceName(m_rootPart, rootName) ||
        rootName != "HumanoidRootPart") {
        m_rootHumanoid = humanoid;
        m_rootPart = 0;
        FindRootPart(humanoid, m_rootPart);
    }

    uintptr_t rootPart = m_rootPart;
    if (rootPart != 0 && Canonical(rootPart)) {
        uintptr_t primitive = 0;
        if (Read(rootPart + RbxOffsets::BasePartPrimitive, primitive) && Canonical(primitive)) {
            Vec3 position;
            if (ReadVec3(primitive + RbxOffsets::PrimitivePosition, position) && PlausiblePoint(position)) {
                m_status.rootPart = rootPart;
                m_status.primitive = primitive;
                m_status.position = position;
                m_status.flyReady = true;
                ResolveCameraBasis();
            }
        }
    }
    return true;
}

void Game::ResolveRootPosition() {
    if (m_rootPart == 0 || !Canonical(m_rootPart)) return;
    uintptr_t primitive = 0;
    if (!Read(m_rootPart + RbxOffsets::BasePartPrimitive, primitive) || !Canonical(primitive)) return;
    Vec3 position;
    if (!ReadVec3(primitive + RbxOffsets::PrimitivePosition, position) || !PlausiblePoint(position)) {
        return;
    }
    m_status.rootPart = m_rootPart;
    m_status.primitive = primitive;
    m_status.position = position;
    m_status.flyReady = true;
}

void Game::RefreshView() {
    m_status.viewUsable = false;
    if (m_visual == 0) return;

    float matrix[16]{};
    if (!ReadBytes(m_visual + RbxOffsets::VisualEngineViewMatrix, matrix, sizeof(matrix))) return;
    for (const float value : matrix) {
        if (!Finite(value)) return;
    }

    // The fourth column carries the camera forward axis: it must be a unit vector. A stale or
    // unrelated 16-float block almost never satisfies this, so it doubles as a layout check.
    const float length = std::sqrt(matrix[12] * matrix[12] + matrix[13] * matrix[13] +
                                   matrix[14] * matrix[14]);
    if (std::fabs(length - 1.0f) > 0.05f) return;

    // Vertical projection scale is 1/tan(fov/2); a 5..170 degree field of view is the sane band.
    if (!(matrix[5] > 0.088f && matrix[5] < 22.9f)) return;

    std::memcpy(m_status.viewMatrix, matrix, sizeof(matrix));
    m_status.viewUsable = true;

    // Eye from the render matrix. Each of the three used rows is s*(axis, -axis.eye) with axis a
    // unit vector and s the row scale, so axis.eye = -m[offset] / s and eye is the sum of the three
    // axis projections. Taking -m15 * forward alone (the old formula) is NOT the eye: it is only
    // the point on the forward axis, and it was measured 106 studs away from the real camera on
    // the live client, which silently moved every distance, ray and silent-aim origin.
    const float* m = matrix;
    const float rowScaleX = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    const float rowScaleY = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
    Vec3 matrixEye{};
    bool matrixEyeOk = false;
    if (rowScaleX > 1.0e-3f && rowScaleY > 1.0e-3f) {
        const float rightX = m[0] / rowScaleX;
        const float rightY = m[1] / rowScaleX;
        const float rightZ = m[2] / rowScaleX;
        const float upX = m[4] / rowScaleY;
        const float upY = m[5] / rowScaleY;
        const float upZ = m[6] / rowScaleY;
        const float rightDotEye = -m[3] / rowScaleX;
        const float upDotEye = -m[7] / rowScaleY;
        const float forwardDotEye = -m[15];
        matrixEye = Vec3{rightX * rightDotEye + upX * upDotEye + m[12] * forwardDotEye,
                         rightY * rightDotEye + upY * upDotEye + m[13] * forwardDotEye,
                         rightZ * rightDotEye + upZ * upDotEye + m[14] * forwardDotEye};
        matrixEyeOk = PlausiblePoint(matrixEye) &&
                      (std::fabs(matrixEye.x) + std::fabs(matrixEye.y) + std::fabs(matrixEye.z) >
                       0.001f);
    }

    // The render matrix describes the frame that is being drawn, so its eye wins whenever it
    // validates. The CFrame at Camera+0xE4 is only the fallback for a frame where the matrix could
    // not be used: it comes from a pointer that may be one respawn old, and the matrix does not.
    if (matrixEyeOk) {
        m_status.cameraPosition = matrixEye;
    } else {
        Vec3 cameraPosition;
        if (ReadVec3(m_status.camera + RbxOffsets::CameraPosition, cameraPosition) &&
            PlausiblePoint(cameraPosition)) {
            m_status.cameraPosition = cameraPosition;
        }
    }
}

bool Game::WorldToScreen(const Vec3& world, float width, float height, float& screenX,
                         float& screenY) const {
    if (!m_status.viewUsable || width < 1.0f || height < 1.0f) return false;

    const float* m = m_status.viewMatrix;
    // Measured layout 2026-12-10 (this build): rows 0/1 are right/up folded with the projection
    // scale, row 2 is unused, row 3 is (forward, -forward.eye). Therefore row3.p is the POSITIVE
    // depth in front of the camera, and the translation terms reproduce Camera+0xE4 exactly
    // (m15 = -forward.eye verified to 4 decimals). No sign flip here.
    const float depth = m[12] * world.x + m[13] * world.y + m[14] * world.z + m[15];
    if (!(depth > 0.05f)) return false;

    float ndcX = (m[0] * world.x + m[1] * world.y + m[2] * world.z + m[3]) / depth;
    const float ndcY = (m[4] * world.x + m[5] * world.y + m[6] * world.z + m[7]) / depth;
    if (!Finite(ndcX) || !Finite(ndcY)) return false;

    // The engine folds the client aspect into row 0 (|row1| / |row0| == 1920/1080 on a 16:9
    // client). Rescale X when the overlay does not have that same aspect, so a windowed or
    // letterboxed client does not stretch the boxes sideways.
    const float sx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    const float sy = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
    if (sx > 1.0e-3f && sy > 1.0e-3f) {
        const float engineAspect = sy / sx;
        const float viewAspect = width / height;
        if (engineAspect > 0.2f && engineAspect < 5.0f && viewAspect > 0.2f && viewAspect < 5.0f) {
            ndcX *= engineAspect / viewAspect;
        }
    }

    screenX = (ndcX * 0.5f + 0.5f) * width;
    screenY = (0.5f - ndcY * 0.5f) * height;
    return true;
}

bool Game::ViewportSize(float& width, float& height) const {
    auto plausible = [](float w, float h) {
        return std::isfinite(w) && std::isfinite(h) && w >= 64.0f && h >= 64.0f && w <= 8192.0f &&
               h <= 8192.0f;
    };
    float dims[4]{};
    if (m_visual != 0 &&
        ReadBytes(m_visual + RbxOffsets::VisualEngineDimensions, dims, sizeof(dims)) &&
        plausible(dims[0], dims[1])) {
        width = dims[0];
        height = dims[1];
        return true;
    }
    float cameraDims[2]{};
    if (m_status.camera != 0 &&
        ReadBytes(m_status.camera + RbxOffsets::CameraViewportSize, cameraDims,
                  sizeof(cameraDims)) &&
        plausible(cameraDims[0], cameraDims[1])) {
        width = cameraDims[0];
        height = cameraDims[1];
        return true;
    }
    return false;
}

bool Game::ReadMoveDirection(uintptr_t humanoid) {
    m_status.moveDirection = Vec3{};
    m_status.moveDirectionLive = false;

    Vec3 value;
    if (!ReadVec3(humanoid + RbxOffsets::HumanoidMoveDirection, value)) return false;
    if (!Finite(value.x) || !Finite(value.y) || !Finite(value.z)) return false;

    const float horizontal = std::sqrt(value.x * value.x + value.z * value.z);
    if (horizontal < 0.05f) return true;  // idle: the engine zeroes it, nothing to steer by
    if (horizontal > 100.0f) return false;  // not a unit wish vector; wrong field or wrong class

    m_status.moveDirection = Vec3{value.x / horizontal, 0.0f, value.z / horizontal};
    m_status.moveDirectionLive = true;
    return true;
}

std::string Game::ProbeLivePaths() const {
    std::ostringstream out;
    const auto hex = [](uintptr_t value) {
        std::ostringstream s;
        s << "0x" << std::hex << value;
        return s.str();
    };

    // --- local humanoid fallback -------------------------------------------------
    out << "probe local  : model=" << hex(m_localModel);
    std::vector<uintptr_t> children;
    if (m_localModel == 0) {
        out << " (Players.LocalPlayer.ModelInstance did not resolve)\n";
    } else if (!ReadChildren(m_localModel, children)) {
        out << " children unreadable\n";
    } else {
        out << " children=" << children.size() << " classes:";
        std::size_t shown = 0;
        for (const uintptr_t child : children) {
            if (shown >= 12) break;
            std::string className;
            if (!ReadClassName(child, className)) className = "?";
            out << " [" << className << "]";
            ++shown;
        }
        out << "\n";
    }
    uintptr_t resolved = 0;
    const bool haveHumanoid = ResolveLocalHumanoid(resolved);
    {
        // HumanoidIsLive reads HumanoidRootPart at a fixed offset; if that slot is null on this
        // build every writer gated on it refuses, which reads as "fly does nothing". Compare the
        // raw slot against the name-scan result so the two cases are distinguishable.
        uintptr_t slotRoot = 0;
        std::string slotName = "<unreadable>";
        if (haveHumanoid && Read(resolved + RbxOffsets::HumanoidRootPart, slotRoot) && Canonical(slotRoot)) {
            if (!ReadInstanceName(slotRoot, slotName)) slotName = "<no name>";
        }
        uintptr_t scannedRoot = 0;
        const bool scanned = haveHumanoid && FindRootPart(resolved, scannedRoot);
        out << "probe rootpart: slot" << hex(RbxOffsets::HumanoidRootPart) << "=" << hex(slotRoot)
            << " (" << slotName << ")  scan=" << (scanned ? hex(scannedRoot) : "none") << "\n";
    }
    out << "probe humanoid: " << (haveHumanoid ? "resolved " : "not resolved ")
        << hex(resolved) << "\n";

    // Every plausible float inside the Humanoid, so the walk-speed / health offsets can be read
    // off live values (16 walk speed, 50 jump power, 100 health) instead of being trusted from a
    // table. Only small positives are printed; a layout dump of the whole object is not needed.
    if (haveHumanoid) {
        out << "probe hid fields:";
        for (uintptr_t offset = 0x100; offset <= 0x260; offset += 4) {
            float value = 0.0f;
            if (!Read(resolved + offset, value)) continue;
            if (!Finite(value) || value < 0.0f || value > 2000.0f) continue;
            if (value == 0.0f) continue;
            std::ostringstream field;
            field << " +0x" << std::hex << offset << std::dec << "=" << value;
            out << field.str();
        }
        out << "\n";
        out << "probe walk raw : ";
        float raw = 0.0f;
        if (Read(resolved + RbxOffsets::HumanoidWalkSpeed, raw)) out << raw;
        else out << "unreadable";
        out << " (offset " << hex(RbxOffsets::HumanoidWalkSpeed) << ")\n";
    }

    // --- world primitive vector --------------------------------------------------
    uintptr_t world = 0;
    if (!Read(m_status.workspace + RbxOffsets::WorkspaceWorld, world) || !Canonical(world)) {
        out << "probe world  : Workspace.World unreadable\n";
        return out.str();
    }
    out << "probe world  : world=" << hex(world) << "\n";

    int matches = 0;
    for (uintptr_t offset = 0x80; offset <= 0x600; offset += 8) {
        uintptr_t begin = 0;
        uintptr_t end = 0;
        if (!Read(world + offset, begin) || !Read(world + offset + 8, end)) continue;
        if (!Canonical(begin) || !Canonical(end) || end <= begin) continue;
        const std::uint64_t count = (end - begin) / 8;
        if (count < 1 || count > 200000) continue;
        uintptr_t first = 0;
        if (!Read(begin, first) || !Canonical(first)) continue;
        uintptr_t owner = 0;
        if (!Read(first + RbxOffsets::PrimitiveOwner, owner) || !Canonical(owner)) continue;
        std::string ownerClass;
        if (!ReadClassName(owner, ownerClass) || ownerClass.empty()) continue;
        std::ostringstream line;
        line << "probe vector : +0x" << std::hex << offset << std::dec << " entries=" << count
             << " first=>" << ownerClass << "\n";
        out << line.str();
        if (++matches >= 4) break;
    }
    if (matches == 0) out << "probe vector : no plausible primitive list in world+0x80..0x600\n";
    return out.str();
}

bool Game::ResolveLocalHumanoid(uintptr_t& humanoid) const {
    humanoid = 0;
    if (m_localModel == 0) return false;
    std::vector<uintptr_t> children;
    if (!ReadChildren(m_localModel, children)) return false;
    for (const uintptr_t child : children) {
        std::string className;
        if (!ReadClassName(child, className) || className != "Humanoid") continue;
        float walkSpeed = 0.0f;
        if (!Read(child + RbxOffsets::HumanoidWalkSpeed, walkSpeed) || !Finite(walkSpeed) ||
            walkSpeed < 0.0f || walkSpeed > 1000.0f) {
            continue;
        }
        humanoid = child;
        return true;
    }
    return false;
}

bool Game::FindRootPart(uintptr_t humanoid, uintptr_t& rootPart) const {
    // The dumped HumanoidRootPart offset (0x460) reads null in this build; the live
    // body-part table holds the pointer further in. Scan the humanoid object and take
    // the first readable instance actually named "HumanoidRootPart".
    for (uintptr_t offset = 0; offset < 0x800; offset += 8) {
        uintptr_t candidate = 0;
        if (!Read(humanoid + offset, candidate) || !Canonical(candidate)) continue;
        std::string name;
        if (!ReadInstanceName(candidate, name)) continue;
        if (name == "HumanoidRootPart") {
            rootPart = candidate;
            return true;
        }
    }
    return false;
}

void Game::ResolveCameraBasis() {
    m_status.cameraUsable = false;
    m_status.basis = "world";
    m_status.forward = Vec3{0.0f, 0.0f, -1.0f};
    m_status.right = Vec3{1.0f, 0.0f, 0.0f};

    if (m_status.primitive == 0) return;

    float rotation[9]{};
    if (!ReadBytes(m_status.primitive + RbxOffsets::PrimitiveRotation, rotation, sizeof(rotation))) return;
    if (!IsRotation(rotation)) return;

    // Roblox stores CFrames row-major: the look vector is the negated third column, the right
    // vector is the first column.
    const Vec3 characterForward = Normalize(Vec3{-rotation[2], 0.0f, -rotation[8]});
    const Vec3 characterRight = Normalize(Vec3{rotation[0], 0.0f, rotation[6]});
    if ((characterForward.x == 0.0f && characterForward.z == 0.0f) ||
        (characterRight.x == 0.0f && characterRight.z == 0.0f)) {
        return;
    }

    m_status.forward = characterForward;
    m_status.right = characterRight;
    m_status.cameraUsable = true;
    m_status.basis = "character";
}

bool Game::ReadClassName(uintptr_t instance, std::string& name) const {
    if (instance == 0) return false;
    uintptr_t descriptor = 0;
    if (!Read(instance + RbxOffsets::InstanceClassDescriptor, descriptor)) return false;
    if (!Canonical(descriptor)) return false;
    uintptr_t nameObject = 0;
    if (!Read(descriptor + RbxOffsets::ClassDescriptorName, nameObject)) return false;
    if (!Canonical(nameObject)) return false;
    // The name is a std::string object; ReadStdString bounds the length and rejects non-printables.
    return ReadStdString(nameObject, name);
}

bool Game::PrimitivePartName(uintptr_t primitive, std::string& name) const {
    uintptr_t owner = 0;
    if (primitive == 0 || !Read(primitive + RbxOffsets::PrimitiveOwner, owner)) return false;
    if (owner == 0 || !Canonical(owner)) return false;
    return ReadInstanceName(owner, name);
}

uintptr_t Game::CameraBasisPrimitive(std::string* note) const {
    auto fail = [&](const std::string& why) -> uintptr_t {
        if (note != nullptr) *note = why;
        return 0;
    };
    // The live camera, re-read from the Workspace when possible so a respawn cannot leave a
    // cached address in play; the status snapshot is only the fallback.
    uintptr_t camera = m_status.camera;
    if (m_status.workspace != 0 && Canonical(m_status.workspace)) {
        uintptr_t live = 0;
        if (Read(m_status.workspace + RbxOffsets::WorkspaceCurrentCamera, live) && Canonical(live))
            camera = live;
    }
    if (camera == 0 || !Canonical(camera)) return fail("camera not resolved");

    std::vector<uintptr_t> children;
    if (!ReadChildren(camera, children))
        return fail("camera child list unreadable or empty");

    // Bounded child listing for the note: a camera that has no Part child is the whole reason
    // this lookup exists, and the diagnostics showing what it does have is what turns the next
    // live run into an answer instead of another guess.
    std::string listing;
    int listed = 0;
    bool sawPart = false;
    const char* partProblem = nullptr;
    for (const uintptr_t child : children) {
        if (child == 0 || !Canonical(child)) continue;
        std::string name;
        const bool haveName = ReadInstanceName(child, name);
        if (listed < 8) {
            if (!listing.empty()) listing += ", ";
            listing += haveName ? name : "?";
            ++listed;
        }
        if (!haveName || name != "Part") continue;
        sawPart = true;
        uintptr_t primitive = 0;
        if (!Read(child + RbxOffsets::BasePartPrimitive, primitive) || !Canonical(primitive)) {
            partProblem = "camera child \"Part\" has no readable BasePart.Primitive";
            continue;
        }
        if (!PrimitiveIsLive(primitive)) {
            partProblem = "camera child \"Part\" Primitive does not point back at that part";
            continue;
        }
        if (note != nullptr) note->clear();
        return primitive;
    }
    if (sawPart) return fail(partProblem);
    return fail("camera has no child named \"Part\"" +
                (listing.empty() ? std::string() : " (children: " + listing + ")"));
}

bool Game::ReadInstanceName(uintptr_t instance, std::string& name) const {
    uintptr_t container = 0;
    if (Read(instance + RbxOffsets::InstanceNameContainer, container) && Canonical(container)) {
        if (ReadStdString(container, name)) return true;
    }
    // Some builds embed the std::string directly at the container offset.
    if (ReadStdString(instance + RbxOffsets::InstanceNameContainer, name)) return true;
    return false;
}

bool Game::ReadStdString(uintptr_t address, std::string& text) const {
    uint64_t size = 0;
    uint64_t capacity = 0;
    if (!Read(address + RbxOffsets::StdStringSize, size)) return false;
    if (!Read(address + RbxOffsets::StdStringCapacity, capacity)) return false;
    if (size == 0 || size > 64) return false;

    uintptr_t data = address;
    if (capacity > 15) {
        if (!Read(address, data) || !Canonical(data)) return false;
    }

    char buffer[65]{};
    if (!ReadBytes(data, buffer, static_cast<std::size_t>(size))) return false;
    for (uint64_t i = 0; i < size; ++i) {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (c < 32 || c > 126) return false;
    }
    text.assign(buffer, static_cast<std::size_t>(size));
    return true;
}

bool Game::ReadChildren(uintptr_t instance, std::vector<uintptr_t>& children) const {
    children.clear();
    if (!Canonical(instance)) return false;

    // +0x70 is a pointer to a shared_ptr vector block: {begin, end, capacity}.
    uintptr_t container = 0;
    if (!Read(instance + RbxOffsets::InstanceChildrenStart, container) || !Canonical(container)) {
        return false;
    }

    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (!Read(container, begin) || !Read(container + 8, end)) return false;
    if (!Canonical(begin) || !Canonical(end) || end < begin) return false;

    const uint64_t bytes = end - begin;
    if (bytes == 0 || bytes > 0x10000) return false;  // 4096 slots is the sane ceiling
    if (bytes % RbxOffsets::ChildSlotStride != 0) return false;

    const std::size_t count = static_cast<std::size_t>(bytes / RbxOffsets::ChildSlotStride);
    std::vector<unsigned char> block(static_cast<std::size_t>(bytes));
    if (!ReadBytes(begin, block.data(), block.size())) return false;

    children.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        uintptr_t object = 0;
        std::memcpy(&object,
                    block.data() + i * RbxOffsets::ChildSlotStride + RbxOffsets::ChildSlotObject,
                    sizeof(uintptr_t));
        if (Canonical(object)) children.push_back(object);
    }
    return !children.empty();
}

bool Game::BuildPlayersEntities() {
    if (m_players == 0) return false;

    std::vector<uintptr_t> players;
    if (!ReadChildren(m_players, players)) return false;

    std::vector<Entity> built;
    bool sawPlayerClass = false;

    for (const uintptr_t player : players) {
        std::string playerClass;
        if (!ReadClassName(player, playerClass)) continue;
        if (playerClass != "Player") continue;
        sawPlayerClass = true;

        uintptr_t character = 0;
        if (!Read(player + RbxOffsets::PlayerModelInstance, character) || !Canonical(character)) {
            continue;
        }

        std::vector<uintptr_t> parts;
        if (!ReadChildren(character, parts)) continue;

        uintptr_t humanoid = 0;
        uintptr_t rootPart = 0;
        for (const uintptr_t part : parts) {
            std::string partName;
            if (ReadInstanceName(part, partName) && partName == "HumanoidRootPart") rootPart = part;

            std::string partClass;
            if (ReadClassName(part, partClass) && partClass == "Humanoid") humanoid = part;
        }
        if (humanoid == 0 || rootPart == 0) continue;

        uintptr_t rootPrimitive = 0;
        if (!Read(rootPart + RbxOffsets::BasePartPrimitive, rootPrimitive) || !Canonical(rootPrimitive)) {
            continue;
        }

        // Parts of one character share a physics assembly; accessories and tools do not.
        uintptr_t rootAssembly = 0;
        if (!Read(rootPrimitive + RbxOffsets::PrimitiveAssembly, rootAssembly) ||
            !Canonical(rootAssembly)) {
            continue;
        }

        Vec3 rootPosition;
        if (!ReadVec3(rootPrimitive + RbxOffsets::PrimitivePosition, rootPosition) ||
            !PlausiblePoint(rootPosition)) {
            continue;
        }

        Vec3 low{};
        Vec3 high{};
        bool haveBounds = false;
        std::vector<Bone> bones;

        for (const uintptr_t part : parts) {
            std::string partClass;
            if (!ReadClassName(part, partClass)) continue;
            if (partClass != "Part" && partClass != "MeshPart") continue;

            uintptr_t primitive = 0;
            if (!Read(part + RbxOffsets::BasePartPrimitive, primitive) || !Canonical(primitive)) {
                continue;
            }

            uintptr_t assembly = 0;
            if (!Read(primitive + RbxOffsets::PrimitiveAssembly, assembly) ||
                assembly != rootAssembly) {
                continue;
            }

            Vec3 position;
            Vec3 size;
            if (!ReadVec3(primitive + RbxOffsets::PrimitivePosition, position) ||
                !PlausiblePoint(position)) {
                continue;
            }
            if (!ReadVec3(primitive + RbxOffsets::PrimitiveSize, size)) continue;
            if (!Finite(size.x) || !Finite(size.y) || !Finite(size.z)) continue;
            if (size.x < 0.0f || size.y < 0.0f || size.z < 0.0f) continue;
            if (size.x > 4096.0f || size.y > 4096.0f || size.z > 4096.0f) continue;

            Bone bone;
            ReadInstanceName(part, bone.name);
            bone.primitive = primitive;
            bone.position = position;
            bone.size = Vec3{size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
            bone.boxValid = size.x > 0.0f && size.y > 0.0f && size.z > 0.0f;
            float boneRotation[9]{};
            if (ReadBytes(primitive + RbxOffsets::PrimitiveRotation, boneRotation, sizeof(boneRotation)) &&
                IsRotation(boneRotation)) {
                std::memcpy(bone.rotation, boneRotation, sizeof(boneRotation));
            }
            bones.push_back(std::move(bone));

            // Character bounds only. A hat, a held tool or a stray part whose Primitive read is
            // stale can sit metres from the body and drag the whole AABB with it, which is what
            // pushed every box below the map. Parts are kept as bones regardless, because the
            // head dot and the skeleton still want them, but nothing far from the root or
            // larger than a body part is allowed to define the box.
            const bool nearRoot =
                std::fabs(position.x - rootPosition.x) <= 12.0f &&
                std::fabs(position.y - rootPosition.y) <= 12.0f &&
                std::fabs(position.z - rootPosition.z) <= 12.0f;
            const bool bodySized = size.x <= 12.0f && size.y <= 12.0f && size.z <= 12.0f;
            if (!nearRoot || !bodySized) continue;

            const Vec3 half{size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
            const Vec3 cornerLow = position - half;
            const Vec3 cornerHigh = position + half;
            if (!haveBounds) {
                low = cornerLow;
                high = cornerHigh;
                haveBounds = true;
            } else {
                low.x = std::min(low.x, cornerLow.x);
                low.y = std::min(low.y, cornerLow.y);
                low.z = std::min(low.z, cornerLow.z);
                high.x = std::max(high.x, cornerHigh.x);
                high.y = std::max(high.y, cornerHigh.y);
                high.z = std::max(high.z, cornerHigh.z);
            }
        }
        if (!haveBounds) continue;

        Entity entity;
        entity.model = character;
        entity.player = player;
        entity.humanoid = humanoid;
        entity.rootPart = rootPart;
        entity.rootPrimitive = rootPrimitive;
        entity.rootPosition = rootPosition;
        entity.center = Vec3{(low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f,
                             (low.z + high.z) * 0.5f};
        entity.halfExtent = Vec3{(high.x - low.x) * 0.5f, (high.y - low.y) * 0.5f,
                                 (high.z - low.z) * 0.5f};
        if (entity.halfExtent.y < 0.2f || entity.halfExtent.y > 50.0f) continue;
        entity.centerOffset = entity.center - rootPosition;
        // Three signals, because any one of them can be missing: the Player object, the character
        // model LocalPlayer points at, and the camera subject this build resolves to a Humanoid.
        entity.isLocal = (m_localPlayer != 0 && player == m_localPlayer) ||
                         (m_localModel != 0 && character == m_localModel) ||
                         (m_status.humanoid != 0 && humanoid == m_status.humanoid);
        entity.bones = std::move(bones);

        uint64_t team = 0;
        if (Read(player + RbxOffsets::PlayerTeam, team)) {
            entity.team = team;
            entity.teamKnown = true;
        }

        // Equipped tool: a Tool child of the character model (direct, or one level down inside a
        // Model/Folder), same search as Game::LocalToolName. Bounded to the model's children that
        // were already read for the bone pass.
        for (const uintptr_t part : parts) {
            std::string partClass;
            if (ReadClassName(part, partClass) && partClass == "Tool") {
                ReadInstanceName(part, entity.tool);
                if (!entity.tool.empty()) break;
            }
        }
        if (entity.tool.empty()) {
            for (const uintptr_t part : parts) {
                std::string partClass;
                if (!ReadClassName(part, partClass)) continue;
                if (partClass != "Model" && partClass != "Folder" && partClass != "Backpack") continue;
                std::vector<uintptr_t> nested;
                if (!ReadChildren(part, nested)) continue;
                for (const uintptr_t child : nested) {
                    std::string childClass;
                    if (ReadClassName(child, childClass) && childClass == "Tool") {
                        ReadInstanceName(child, entity.tool);
                        if (!entity.tool.empty()) break;
                    }
                }
                if (!entity.tool.empty()) break;
            }
        }

        ReadInstanceName(player, entity.name);
        if (entity.name.empty()) ReadInstanceName(character, entity.name);
        if (entity.name.empty()) entity.name = "?";

        float health = 0.0f;
        if (Read(humanoid + RbxOffsets::HumanoidHealth, health) && Finite(health) &&
            health >= 0.0f) {
            entity.health = health;
        }
        float maxHealth = 0.0f;
        if (Read(humanoid + RbxOffsets::HumanoidMaxHealth, maxHealth) && Finite(maxHealth) &&
            maxHealth > 0.0f) {
            entity.maxHealth = maxHealth;
        }

        entity.valid = true;
        built.push_back(std::move(entity));
    }

    // If the child list did not yield Player-class children, the layout is not validated on
    // this build/game; leave the primitive scanner in charge.
    if (!sawPlayerClass) return false;

    // An empty build only keeps the Players path in charge when the previously published list
    // also came from it (a transient read failure, or a one-frame name/layout glitch; the local
    // player is always present, so an empty pass is never an empty server). With no Players
    // list to hold, report failure so TickEntities starts the world scan: games whose character
    // models are not direct Humanoid+HumanoidRootPart children under Player used to validate
    // sawPlayerClass, publish an empty list and never fall back, leaving the ESP permanently
    // blank.
    if (built.empty()) {
        if (m_entitiesFromPlayers && !m_entities.empty()) {
            m_scanNote = "players: empty pass, holding last list";
            return true;
        }
        m_scanNote = "players: no characters, world scan fallback";
        m_entitiesFromPlayers = false;
        return false;
    }

    m_entities = std::move(built);
    m_entitiesFromPlayers = true;
    m_scanPrimitives.clear();
    m_scanModels.clear();
    m_scanActive = false;
    m_scanPhase = 0;
    m_primitiveCount = 0;
    m_modelCount = static_cast<int>(players.size());
    m_scanNote = "players: " + std::to_string(m_entities.size());
    return true;
}

void Game::SetScanDemand(bool entities, bool bones, bool visibility, bool partBoxes) {
    const bool visibilityCameBack = visibility && !m_demandVisibility;
    m_demandEntities = entities;
    m_demandBones = bones;
    m_demandVisibility = visibility;
    m_demandPartBoxes = partBoxes;

    // The occluder list is geometry, not state: after a long gap the map may have changed, so a
    // rebuild is forced rather than trusting a list that could be minutes old.
    if (visibilityCameBack && m_lastOccluderFinish >= 0.0 &&
        NowQpcSeconds() - m_lastOccluderFinish > 10.0) {
        m_lastOccluderFinish = -1.0;
    }
}

void Game::IdleOccluders(const char* note) {
    // An in-progress scan is abandoned; the published list is kept so re-enabling linesight does
    // not have to wait for a full world walk unless it went stale (see SetScanDemand).
    if (m_occluderScanActive) {
        m_occluderScanActive = false;
        m_scanOccluders.clear();
        m_occluderPrimitives.clear();
    }
    m_status.occluderScanRunning = false;
    m_status.occluderNote = note;
}

void Game::TickEntities(int maxPrimitives, double now) {
    if (!m_demandEntities) {
        // Nothing reads the entity list right now. Drop it so no consumer can act on stale data,
        // and force a fresh scan the moment a feature asks for it again.
        if (!m_entities.empty()) m_entities.clear();
        m_entitiesFromPlayers = false;
        m_scanActive = false;
        m_scanPhase = 0;
        m_lastScanFinish = -1.0;
        m_status.scanRunning = false;
        m_status.scanPhase = 0;
        m_status.characterCount = 0;
        m_status.entityNote = "idle (no consumer)";
        if (!m_demandVisibility) IdleOccluders("idle (no consumer)");
        else TickOccluders(maxPrimitives, now, NowQpcSeconds() + kScanBudgetSeconds);
        return;
    }

    const double deadline = NowQpcSeconds() + kScanBudgetSeconds;

    if (!m_status.resolved) {
        // Keep the last list briefly. One unresolved pass is a lost read, not an empty server, and
        // dropping the list here is what made every box blink out; only a chain that stays gone
        // for longer than a refresh interval clears it.
        if (m_unresolvedSince < 0.0) m_unresolvedSince = now;
        if (!m_entities.empty() && now - m_unresolvedSince < 1.5) {
            m_status.entityNote = "chain lost (holding last list)";
            m_status.scanRunning = m_scanActive;
            m_status.scanPhase = m_scanPhase;
            m_status.characterCount = static_cast<int>(m_entities.size());
            return;
        }
        m_unresolvedSince = -1.0;
        m_entities.clear();
        m_entitiesFromPlayers = false;
        m_scanActive = false;
        m_status.scanRunning = false;
        m_status.entityNote = "no DataModel";
        m_status.characterCount = 0;
        return;
    }
    m_unresolvedSince = -1.0;

    if (!m_scanActive && (m_lastScanFinish < 0.0 || now - m_lastScanFinish > 1.5)) {
        // Players service first: names, teams, the local flag and part boxes without walking
        // the whole physics list. The primitive scan only runs when that path fails to
        // validate, e.g. the child list layout changed in a client update.
        if (BuildPlayersEntities()) {
            m_lastScanFinish = now;
        } else {
            BeginEntityScan();
        }
    }

    if (m_scanActive) {
        if (m_scanPhase == 0) {
            if (ScanParts(maxPrimitives, deadline)) {
                m_scanPhase = 1;
                m_modelCursor = m_scanModels.cbegin();
            }
        }
        if (m_scanPhase == 1 && m_scanActive) {
            if (ScanModels(48)) {
                // Publish the completed scan in one step. The old list stayed live until now.
                m_entities = std::move(m_scanEntities);
                m_entitiesFromPlayers = false;
                m_scanActive = false;
                m_lastScanFinish = now;
            }
        }
    }

    RefreshEntityPositions();
    if (m_demandVisibility) {
        TickOccluders(maxPrimitives, now, deadline);
        RefreshVisibility(now);
    } else {
        IdleOccluders("idle (no consumer)");
    }

    // Republished every call: Game::Refresh() clears the whole status struct twice a second, and
    // without this the counters would read 0 between scans.
    m_status.scanRunning = m_scanActive;
    m_status.scanPhase = m_scanPhase;
    m_status.primitiveCount = m_primitiveCount;
    m_status.candidateModels = m_modelCount;
    m_status.characterCount = static_cast<int>(m_entities.size());
    m_status.occludersReady = m_occludersReady;
    m_status.occluderScanRunning = m_occluderScanActive;
    m_status.occluderCount = static_cast<int>(m_occluders.size());
    if (!m_scanNote.empty()) m_status.entityNote = m_scanNote;
}

void Game::BeginEntityScan() {
    m_scanActive = false;
    m_scanPhase = 0;
    m_scanIndex = 0;
    m_scanPrimitives.clear();
    m_scanModels.clear();
    m_scanEntities.clear();
    m_scanNote.clear();
    m_primitiveCount = 0;
    m_modelCount = 0;

    uintptr_t world = 0;
    if (!Read(m_status.workspace + RbxOffsets::WorkspaceWorld, world) || !Canonical(world)) {
        m_scanNote = "Workspace.World unreadable";
        return;
    }

    uintptr_t begin = 0;
    uintptr_t end = 0;
    if (!Read(world + RbxOffsets::WorldPrimitives, begin) ||
        !Read(world + RbxOffsets::WorldPrimitives + 8, end)) {
        m_scanNote = "World.Primitives unreadable";
        return;
    }
    if (!Canonical(begin) || !Canonical(end) || end <= begin) {
        m_scanNote = "World.Primitives empty";
        return;
    }

    const std::uint64_t count = (end - begin) / 8;
    if (count > 400000) {
        m_scanNote = "World.Primitives implausible (" + std::to_string(count) + " entries)";
        return;
    }

    m_scanPrimitives.resize(static_cast<std::size_t>(count));
    if (!ReadBytes(begin, m_scanPrimitives.data(), m_scanPrimitives.size() * sizeof(uintptr_t))) {
        m_scanPrimitives.clear();
        m_scanNote = "World.Primitives array unreadable";
        return;
    }

    m_primitiveCount = static_cast<int>(count);
    m_modelCount = 0;
    m_scanActive = true;
    m_scanNote = "scanning";
}

bool Game::ScanParts(int maxPrimitives, double deadline) {
    // The primitive record is large; read it in one call and parse locally instead of issuing a
    // read per field. Owner at +0x220 is the last field needed, so 0x230 bytes is enough.
    constexpr std::size_t kBlockSize = 0x230;
    unsigned char block[kBlockSize];

    const std::size_t limit = std::min(m_scanPrimitives.size(),
                                       m_scanIndex + static_cast<std::size_t>(std::max(1, maxPrimitives)));
    for (; m_scanIndex < limit; ++m_scanIndex) {
        // Checked every 32 parts: the clock call itself is not free, and 32 parts is well inside
        // one millisecond of work even on a cold read path.
        if ((m_scanIndex & 31u) == 0u && NowQpcSeconds() > deadline) break;
        const uintptr_t primitiveAddress = m_scanPrimitives[m_scanIndex];
        if (!Canonical(primitiveAddress)) continue;
        if (!ReadBytes(primitiveAddress, block, kBlockSize)) continue;

        Vec3 position;
        Vec3 size;
        std::memcpy(&position, block + RbxOffsets::PrimitivePosition, sizeof(Vec3));
        std::memcpy(&size, block + RbxOffsets::PrimitiveSize, sizeof(Vec3));
        if (!PlausiblePoint(position)) continue;
        if (!Finite(size.x) || !Finite(size.y) || !Finite(size.z)) continue;
        if (size.x < 0.0f || size.y < 0.0f || size.z < 0.0f) continue;
        if (size.x > 4096.0f || size.y > 4096.0f || size.z > 4096.0f) continue;

        uintptr_t owner = 0;
        std::memcpy(&owner, block + RbxOffsets::PrimitiveOwner, sizeof(uintptr_t));
        if (!Canonical(owner)) continue;

        uintptr_t parent = 0;
        if (!Read(owner + RbxOffsets::InstanceParent, parent) || !Canonical(parent)) continue;

        const Vec3 half{size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
        const Vec3 low = position - half;
        const Vec3 high = position + half;

        auto& bounds = m_scanModels[parent];  // zeroed on first touch
        if (bounds.parts == 0) {
            bounds.min = low;
            bounds.max = high;
        } else {
            bounds.min.x = std::min(bounds.min.x, low.x);
            bounds.min.y = std::min(bounds.min.y, low.y);
            bounds.min.z = std::min(bounds.min.z, low.z);
            bounds.max.x = std::max(bounds.max.x, high.x);
            bounds.max.y = std::max(bounds.max.y, high.y);
            bounds.max.z = std::max(bounds.max.z, high.z);
        }
        ++bounds.parts;
    }

    return m_scanIndex >= m_scanPrimitives.size();
}

bool Game::ScanModels(int maxModels) {
    if (m_scanModels.empty()) {
        m_scanNote = "no parented parts in the world";
        return true;
    }

    // A character model is small and has several parts. Props are usually one part, wedges a
    // handful, so this only keeps the scan away from map geometry chunks.
    constexpr int kMinimumParts = 4;
    constexpr std::size_t kBlockSize = 0x400;
    unsigned char block[kBlockSize];

    int examined = 0;
    while (m_modelCursor != m_scanModels.cend() && examined < std::max(1, maxModels)) {
        const auto& [modelAddress, bounds] = *m_modelCursor;
        ++m_modelCursor;
        if (bounds.parts < kMinimumParts) continue;
        ++examined;

        std::string className;
        if (!ReadClassName(modelAddress, className) || className != "Model") continue;
        if (!ReadBytes(modelAddress, block, kBlockSize)) continue;

        uintptr_t humanoid = 0;
        for (std::size_t offset = 0; offset + sizeof(uintptr_t) <= kBlockSize; offset += 8) {
            uintptr_t candidate = 0;
            std::memcpy(&candidate, block + offset, sizeof(uintptr_t));
            if (!Canonical(candidate) || candidate == modelAddress) continue;
            std::string candidateClass;
            if (!ReadClassName(candidate, candidateClass)) continue;
            if (candidateClass != "Humanoid") continue;
            humanoid = candidate;
            break;
        }
        if (humanoid == 0) continue;

        uintptr_t rootPart = 0;
        if (!FindRootPart(humanoid, rootPart)) continue;

        uintptr_t primitive = 0;
        if (!Read(rootPart + RbxOffsets::BasePartPrimitive, primitive) || !Canonical(primitive)) continue;

        Vec3 rootPosition;
        if (!ReadVec3(primitive + RbxOffsets::PrimitivePosition, rootPosition) ||
            !PlausiblePoint(rootPosition)) {
            continue;
        }

        Entity entity;
        entity.model = modelAddress;
        entity.humanoid = humanoid;
        entity.rootPart = rootPart;
        entity.rootPrimitive = primitive;
        entity.rootPosition = rootPosition;
        entity.center = Vec3{(bounds.min.x + bounds.max.x) * 0.5f, (bounds.min.y + bounds.max.y) * 0.5f,
                             (bounds.min.z + bounds.max.z) * 0.5f};
        entity.halfExtent = Vec3{(bounds.max.x - bounds.min.x) * 0.5f,
                                 (bounds.max.y - bounds.min.y) * 0.5f,
                                 (bounds.max.z - bounds.min.z) * 0.5f};
        // A model that swallowed a huge part (Terrain-sized) is not a character.
        if (entity.halfExtent.y < 0.2f || entity.halfExtent.y > 50.0f) continue;
        entity.centerOffset = entity.center - rootPosition;
        entity.isLocal = (m_status.humanoid != 0 && humanoid == m_status.humanoid) ||
                         (m_localModel != 0 && modelAddress == m_localModel);
        ReadInstanceName(modelAddress, entity.name);
        if (entity.name.empty()) entity.name = "?";

        float health = 0.0f;
        if (Read(humanoid + RbxOffsets::HumanoidHealth, health) && Finite(health) && health >= 0.0f) {
            entity.health = health;
        }
        float maxHealth = 0.0f;
        if (Read(humanoid + RbxOffsets::HumanoidMaxHealth, maxHealth) && Finite(maxHealth) &&
            maxHealth > 0.0f) {
            entity.maxHealth = maxHealth;
        }
        entity.valid = true;
        m_scanEntities.push_back(std::move(entity));
    }

    m_modelCount = static_cast<int>(m_scanModels.size());
    if (m_modelCursor == m_scanModels.cend()) {
        m_scanNote = m_scanEntities.empty() ? "no characters in the world" : "ok";
        return true;
    }
    return false;
}

void Game::RefreshEntityPositions() {
    // The root part of every entity is read every call: it is one read per entity and both the ESP
    // box and the aim point follow it, so at a low rate they would swim. Health and the R15 bone
    // table are an order of magnitude more reads (up to 16 per entity), and 60 Hz is already more
    // than the eye or the aimbot can use.
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    const bool refreshBones =
        m_demandBones && (m_lastBoneRefresh < 0.0 || now - m_lastBoneRefresh >= 0.016);
    if (refreshBones) m_lastBoneRefresh = now;

    for (Entity& entity : m_entities) {
        Vec3 position;
        if (!ReadVec3(entity.rootPrimitive + RbxOffsets::PrimitivePosition, position) ||
            !PlausiblePoint(position)) {
            // Hold the last good position through a short run of failed reads instead of blanking
            // the entity on the first miss. Only a streak (about a third of a second at 60 Hz)
            // means the character is really gone, e.g. it despawned.
            if (entity.valid && ++entity.missStreak <= 20) continue;
            entity.valid = false;
            continue;
        }
        entity.missStreak = 0;
        entity.rootPosition = position;
        entity.center = position + entity.centerOffset;
        entity.valid = true;

        if (!refreshBones) continue;

        float health = 0.0f;
        if (Read(entity.humanoid + RbxOffsets::HumanoidHealth, health) && Finite(health) &&
            health >= 0.0f) {
            entity.health = health;
        }

        for (Bone& bone : entity.bones) {
            Vec3 bonePosition;
            if (ReadVec3(bone.primitive + RbxOffsets::PrimitivePosition, bonePosition) &&
                PlausiblePoint(bonePosition)) {
                bone.position = bonePosition;
            }
            if (bone.boxValid && m_demandPartBoxes) {
                float boneRotation[9]{};
                if (ReadBytes(bone.primitive + RbxOffsets::PrimitiveRotation, boneRotation,
                              sizeof(boneRotation)) &&
                    IsRotation(boneRotation)) {
                    std::memcpy(bone.rotation, boneRotation, sizeof(boneRotation));
                }
            }
        }
    }
}

// ---- visibility (occluder cache + line of sight) ---------------------------------

void Game::TickOccluders(int maxPrimitives, double now, double deadline) {
    if (!m_status.resolved) {
        m_occludersReady = false;
        m_occluderScanActive = false;
        m_occluders.clear();
        m_occluderGrid.clear();
        m_occluderAlways.clear();
        m_status.occluderNote = "no DataModel";
        return;
    }

    // Rebuild every few seconds: props move, doors open, and a stale part list would keep
    // reporting a character visible through a wall that has since been placed. The published
    // list stays live for the whole rebuild, so visibility never flickers.
    if (!m_occluderScanActive && (m_lastOccluderFinish < 0.0 || now - m_lastOccluderFinish > 4.0)) {
        m_occluderScanActive = false;
        m_occluderIndex = 0;
        m_scanOccluders.clear();
        m_occluderPrimitives.clear();

        uintptr_t world = 0;
        if (!Read(m_status.workspace + RbxOffsets::WorkspaceWorld, world) || !Canonical(world)) {
            m_status.occluderNote = "Workspace.World unreadable";
            return;
        }

        uintptr_t begin = 0;
        uintptr_t end = 0;
        if (!Read(world + RbxOffsets::WorldPrimitives, begin) ||
            !Read(world + RbxOffsets::WorldPrimitives + 8, end) || !Canonical(begin) ||
            !Canonical(end) || end <= begin) {
            m_status.occluderNote = "World.Primitives empty";
            return;
        }

        const std::uint64_t count = (end - begin) / 8;
        if (count > 400000) {
            m_status.occluderNote = "World.Primitives implausible";
            return;
        }
        m_occluderPrimitives.resize(static_cast<std::size_t>(count));
        if (!ReadBytes(begin, m_occluderPrimitives.data(),
                       m_occluderPrimitives.size() * sizeof(uintptr_t))) {
            m_occluderPrimitives.clear();
            m_status.occluderNote = "World.Primitives array unreadable";
            return;
        }
        m_occluderScanActive = true;
        m_status.occluderNote = "scanning";
    }

    if (!m_occluderScanActive) return;

    constexpr std::size_t kBlockSize = 0x230;
    unsigned char block[kBlockSize];
    constexpr std::size_t kMaxOccluders = 60000;

    const std::size_t budget = static_cast<std::size_t>(std::max(1, maxPrimitives));
    const std::size_t limit = std::min(m_occluderPrimitives.size(), m_occluderIndex + budget);
    for (; m_occluderIndex < limit && m_scanOccluders.size() < kMaxOccluders; ++m_occluderIndex) {
        if ((m_occluderIndex & 31u) == 0u && NowQpcSeconds() > deadline) break;
        const uintptr_t primitiveAddress = m_occluderPrimitives[m_occluderIndex];
        if (!Canonical(primitiveAddress)) continue;
        if (!ReadBytes(primitiveAddress, block, kBlockSize)) continue;

        Vec3 position;
        Vec3 size;
        std::memcpy(&position, block + RbxOffsets::PrimitivePosition, sizeof(Vec3));
        std::memcpy(&size, block + RbxOffsets::PrimitiveSize, sizeof(Vec3));
        if (!PlausiblePoint(position)) continue;
        if (!Finite(size.x) || !Finite(size.y) || !Finite(size.z)) continue;
        if (size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f) continue;
        if (size.x > 4096.0f || size.y > 4096.0f || size.z > 4096.0f) continue;
        // A zero-thickness part (decals, surface-only collision) cannot stop a ray in any way
        // that matters, and a very thin sliver would only add false occlusions.
        if (size.x < 0.05f || size.y < 0.05f || size.z < 0.05f) continue;

        uintptr_t owner = 0;
        std::memcpy(&owner, block + RbxOffsets::PrimitiveOwner, sizeof(uintptr_t));
        if (!Canonical(owner)) continue;

        float transparency = 0.0f;
        if (Read(owner + RbxOffsets::BasePartTransparency, transparency) && Finite(transparency) &&
            transparency > 0.85f) {
            continue;  // glass / force field: you can see through it
        }

        uintptr_t model = 0;
        if (!Read(owner + RbxOffsets::InstanceParent, model) || !Canonical(model)) continue;

        Occluder occluder;
        occluder.center = position;
        occluder.half = Vec3{size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
        occluder.primitive = primitiveAddress;
        occluder.model = model;

        float rotation[9]{};
        if (ReadBytes(primitiveAddress + RbxOffsets::PrimitiveRotation, rotation, sizeof(rotation)) &&
            IsRotation(rotation)) {
            std::memcpy(occluder.rotation, rotation, sizeof(rotation));
            occluder.rotated = true;
        }
        m_scanOccluders.push_back(occluder);
    }

    if (m_occluderIndex < m_occluderPrimitives.size()) return;

    // Publish.
    m_occluderScanActive = false;
    m_lastOccluderFinish = now;
    m_occluders = std::move(m_scanOccluders);
    m_scanOccluders.clear();
    m_occluderPrimitives.clear();

    m_occluderGrid.clear();
    m_occluderAlways.clear();
    for (std::size_t index = 0; index < m_occluders.size(); ++index) {
        const Occluder& occluder = m_occluders[index];
        const float largest = std::max({occluder.half.x, occluder.half.y, occluder.half.z});
        if (occluder.rotated || largest > kOccluderCell * 0.5f) {
            m_occluderAlways.push_back(static_cast<std::uint32_t>(index));
            continue;
        }
        const int x0 = CellIndex(occluder.center.x - occluder.half.x);
        const int x1 = CellIndex(occluder.center.x + occluder.half.x);
        const int y0 = CellIndex(occluder.center.y - occluder.half.y);
        const int y1 = CellIndex(occluder.center.y + occluder.half.y);
        const int z0 = CellIndex(occluder.center.z - occluder.half.z);
        const int z1 = CellIndex(occluder.center.z + occluder.half.z);
        for (int x = x0; x <= x1; ++x) {
            for (int y = y0; y <= y1; ++y) {
                for (int z = z0; z <= z1; ++z) {
                    m_occluderGrid[CellKey(x, y, z)].push_back(static_cast<std::uint32_t>(index));
                }
            }
        }
    }

    m_occluderVisited.assign(m_occluders.size(), 0);
    m_occluderStamp = 0;
    m_occludersReady = !m_occluders.empty();
    m_status.occluderNote = m_occludersReady
                                ? "ready: " + std::to_string(m_occluders.size()) + " parts, " +
                                      std::to_string(m_occluderGrid.size()) + " cells"
                                : "no world parts";
}

void Game::RefreshVisibility(double now) {
    if (!m_occludersReady || !m_status.viewUsable) return;
    // 12 checks a second is enough for a colour change and keeps the cost off the render path.
    if (m_lastVisibility >= 0.0 && now - m_lastVisibility < 0.08) return;
    m_lastVisibility = now;

    if (!PlausiblePoint(m_status.cameraPosition)) return;

    for (Entity& entity : m_entities) {
        if (!entity.valid || entity.isLocal || !PlausiblePoint(entity.center)) {
            entity.visibilityKnown = false;
            entity.visible = true;
            continue;
        }

        // Head, centre and feet: a character is visible when any of them is reachable, which is
        // what the eye does when an arm or a head pokes out from behind cover. Probing a single
        // centre point would report a peeking player as fully hidden.
        const Vec3 probes[3] = {
            Vec3{entity.center.x, entity.center.y + entity.halfExtent.y * 0.85f, entity.center.z},
            entity.center,
            Vec3{entity.center.x, entity.center.y - entity.halfExtent.y * 0.85f, entity.center.z},
        };
        bool clear = false;
        for (const Vec3& probe : probes) {
            if (SegmentClear(m_status.cameraPosition, probe, entity.model)) {
                clear = true;
                break;
            }
        }
        entity.visible = clear;
        entity.visibilityKnown = true;
        entity.visibilityTime = now;
    }
}

bool Game::SegmentClear(const Vec3& from, const Vec3& to, uintptr_t skipModel) const {
    if (!m_occludersReady) return true;
    if (!PlausiblePoint(from) || !PlausiblePoint(to)) return false;

    // Bump the stamp once per test so every occluder is examined at most once even though it is
    // bucketed in several cells.
    if (++m_occluderStamp == 0) {
        std::fill(m_occluderVisited.begin(), m_occluderVisited.end(), 0);
        m_occluderStamp = 1;
    }

    auto firstVisit = [&](std::uint32_t index) -> bool {
        if (index >= m_occluderVisited.size()) return false;
        if (m_occluderVisited[index] == m_occluderStamp) return false;
        m_occluderVisited[index] = m_occluderStamp;
        return true;
    };

    // Slab test against the box in its own frame: the rotation is orthonormal, so its transpose
    // is the inverse and the segment is moved into the box frame instead of the box into world.
    auto blocks = [&](const Occluder& occluder) -> bool {
        if (skipModel != 0 && occluder.model == skipModel) return false;
        Vec3 a = from - occluder.center;
        Vec3 b = to - occluder.center;
        if (occluder.rotated) {
            const float* m = occluder.rotation;
            auto local = [m](const Vec3& v) {
                return Vec3{m[0] * v.x + m[3] * v.y + m[6] * v.z,
                            m[1] * v.x + m[4] * v.y + m[7] * v.z,
                            m[2] * v.x + m[5] * v.y + m[8] * v.z};
            };
            a = local(a);
            b = local(b);
        }

        const float origin[3] = {a.x, a.y, a.z};
        const float direction[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
        const float half[3] = {occluder.half.x, occluder.half.y, occluder.half.z};
        float tMin = 0.0f;
        float tMax = 1.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float o = origin[axis];
            const float d = direction[axis];
            if (std::fabs(d) < 1.0e-6f) {
                if (o < -half[axis] || o > half[axis]) return false;
                continue;
            }
            float t1 = (-half[axis] - o) / d;
            float t2 = (half[axis] - o) / d;
            if (t1 > t2) std::swap(t1, t2);
            tMin = std::max(tMin, t1);
            tMax = std::min(tMax, t2);
            if (tMin > tMax) return false;
        }
        return true;
    };

    auto testCell = [&](int x, int y, int z) -> bool {
        const auto it = m_occluderGrid.find(CellKey(x, y, z));
        if (it == m_occluderGrid.end()) return false;
        for (const std::uint32_t index : it->second) {
            if (index >= m_occluders.size()) continue;
            if (!firstVisit(index)) continue;
            if (blocks(m_occluders[index])) return true;
        }
        return false;
    };

    const Vec3 delta = to - from;
    const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    if (length < 1.0e-3f) return true;
    const Vec3 dirn{delta.x / length, delta.y / length, delta.z / length};

    int cellX = CellIndex(from.x);
    int cellY = CellIndex(from.y);
    int cellZ = CellIndex(from.z);
    const int endX = CellIndex(to.x);
    const int endY = CellIndex(to.y);
    const int endZ = CellIndex(to.z);

    if (testCell(cellX, cellY, cellZ)) return false;

    const int stepX = dirn.x > 0.0f ? 1 : (dirn.x < 0.0f ? -1 : 0);
    const int stepY = dirn.y > 0.0f ? 1 : (dirn.y < 0.0f ? -1 : 0);
    const int stepZ = dirn.z > 0.0f ? 1 : (dirn.z < 0.0f ? -1 : 0);

    auto boundaryT = [](float start, float direction, int step, int cell) {
        if (step == 0) return kRayInfinity;
        const float boundary = static_cast<float>(step > 0 ? cell + 1 : cell) * kOccluderCell;
        return (boundary - start) / direction;
    };

    float tMaxX = boundaryT(from.x, dirn.x, stepX, cellX);
    float tMaxY = boundaryT(from.y, dirn.y, stepY, cellY);
    float tMaxZ = boundaryT(from.z, dirn.z, stepZ, cellZ);
    const float tDeltaX = stepX == 0 ? kRayInfinity : kOccluderCell / std::fabs(dirn.x);
    const float tDeltaY = stepY == 0 ? kRayInfinity : kOccluderCell / std::fabs(dirn.y);
    const float tDeltaZ = stepZ == 0 ? kRayInfinity : kOccluderCell / std::fabs(dirn.z);

    // Bounded: at 16 studs per cell this covers a ray of 16 * 2048 studs, far beyond any map.
    for (int guard = 0; guard < 2048; ++guard) {
        if (cellX == endX && cellY == endY && cellZ == endZ) break;
        if (tMaxX <= tMaxY && tMaxX <= tMaxZ) {
            if (tMaxX > length) break;
            cellX += stepX;
            tMaxX += tDeltaX;
        } else if (tMaxY <= tMaxZ) {
            if (tMaxY > length) break;
            cellY += stepY;
            tMaxY += tDeltaY;
        } else {
            if (tMaxZ > length) break;
            cellZ += stepZ;
            tMaxZ += tDeltaZ;
        }
        if (testCell(cellX, cellY, cellZ)) return false;
    }

    // Parts too large or too rotated to bucket. Bounded so one huge terrain chunk list cannot
    // stall a frame; the grid above already covered every small part.
    const std::size_t alwaysLimit = std::min<std::size_t>(m_occluderAlways.size(), 4096);
    for (std::size_t i = 0; i < alwaysLimit; ++i) {
        const std::uint32_t index = m_occluderAlways[i];
        if (index >= m_occluders.size()) continue;
        if (!firstVisit(index)) continue;
        if (blocks(m_occluders[index])) return false;
    }
    return true;
}

bool Game::LineOfSight(const Vec3& point, const Entity& target) const {
    // While the occluder list is building there is no evidence of occlusion, so the point counts
    // as clear instead of hiding every target for the first seconds.
    if (!m_occludersReady) return true;
    if (!PlausiblePoint(m_status.cameraPosition) || !PlausiblePoint(point)) return true;

    const Vec3 delta = point - m_status.cameraPosition;
    const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    // The segment stops 1 stud short of the point so standing against a wall does not count as
    // being behind it; a point closer than that is never occluded.
    if (!(length > 1.0f)) return true;
    const float scale = (length - 1.0f) / length;
    const Vec3 end{m_status.cameraPosition.x + delta.x * scale,
                   m_status.cameraPosition.y + delta.y * scale,
                   m_status.cameraPosition.z + delta.z * scale};
    return SegmentClear(m_status.cameraPosition, end, target.model);
}

bool Game::CanRead() const {
    return m_target != nullptr && m_target->CanReadProcess();
}

bool Game::CanWrite() const {
    return m_target != nullptr && m_target->CanWriteProcess();
}

bool Game::IsSelf(const Entity& entity) const {
    if (entity.isLocal) return true;
    if (m_localModel != 0 && entity.model == m_localModel) return true;
    if (m_status.humanoid != 0 && entity.humanoid == m_status.humanoid) return true;
    // The root primitive is read from the camera subject every refresh; a duplicate entry for the
    // local character always shares it.
    if (m_status.primitive != 0 && entity.rootPrimitive == m_status.primitive) return true;
    return false;
}

uintptr_t Game::ModuleBase() const {
    return m_target != nullptr ? m_target->ModuleBase() : 0;
}

bool Game::SyscallsActive() const {
    return m_syscallsOn && m_syscalls != nullptr && m_syscalls->Ready();
}

std::string Game::SyscallStatus() const {
    if (m_syscalls == nullptr) return "not initialised";
    if (!m_syscallsOn) {
        return m_syscalls->Ready() ? "resolved, switched off in the panel"
                                   : m_syscalls->Status();
    }
    return m_syscalls->Status();
}

unsigned long Game::SyscallWrites() const {
    if (!SyscallsActive()) return 0;
    return m_syscalls->Writes();
}

// The equipped Tool is a direct child of the character model on every rig this client produces,
// but a game can nest it inside a Model or a folder, so two levels are walked. Only the class name
// is compared, and the instance name is read with the same reader the ESP uses for player names.
const std::string& Game::LocalToolName() const {
    if (m_localModel == 0) {
        m_toolName.clear();
        m_toolNameModel = 0;
        return m_toolName;
    }
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_toolNameModel == m_localModel && m_toolNameAt >= 0.0 && now - m_toolNameAt < 0.25)
        return m_toolName;
    m_toolNameAt = now;
    m_toolNameModel = m_localModel;
    m_toolName.clear();

    std::vector<uintptr_t> levelOne;
    if (!ReadChildren(m_localModel, levelOne)) return m_toolName;
    for (const uintptr_t child : levelOne) {
        if (child == 0) continue;
        std::string className;
        if (ReadClassName(child, className) && className == "Tool") {
            std::string name;
            if (ReadInstanceName(child, name)) m_toolName = name;
            return m_toolName;
        }
    }
    for (const uintptr_t child : levelOne) {
        if (child == 0) continue;
        std::string className;
        if (!ReadClassName(child, className)) continue;
        if (className != "Model" && className != "Folder" && className != "Backpack") continue;
        std::vector<uintptr_t> levelTwo;
        if (!ReadChildren(child, levelTwo)) continue;
        for (const uintptr_t grandChild : levelTwo) {
            if (grandChild == 0) continue;
            std::string innerClass;
            if (!ReadClassName(grandChild, innerClass) || innerClass != "Tool") continue;
            std::string name;
            if (ReadInstanceName(grandChild, name)) m_toolName = name;
            return m_toolName;
        }
    }
    return m_toolName;
}

AvatarColors Game::LocalAvatarColors() const {
    AvatarColors result;
    if (m_localModel == 0) return result;
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_avatarColorsModel == m_localModel && m_avatarColorsAt >= 0.0 &&
        now - m_avatarColorsAt < 0.25) {
        return m_avatarColors;
    }
    m_avatarColorsAt = now;
    m_avatarColorsModel = m_localModel;
    m_avatarColors = AvatarColors{};

    std::vector<uintptr_t> children;
    if (!ReadChildren(m_localModel, children)) return m_avatarColors;
    for (const uintptr_t child : children) {
        if (child == 0) continue;
        std::string className;
        if (!ReadClassName(child, className) || className != "BodyColors") continue;

        uint32_t rgb[6]{};
        bool ok = true;
        for (int i = 0; i < 6 && ok; ++i) {
            const uintptr_t record =
                child + RbxOffsets::BodyColorsFirstColor +
                static_cast<uintptr_t>(i) * RbxOffsets::BodyColorRecordStride;
            uint32_t brickId = 0;
            float c[3]{};
            if (!Read(record, brickId) || !Read(record + 4, c)) {
                ok = false;
                break;
            }
            if (brickId < 1 || brickId > 4096) ok = false;
            for (float channel : c) {
                if (!std::isfinite(channel) || channel < -0.001f || channel > 1.001f) ok = false;
            }
            if (!ok) break;
            const auto byte = [](float v) {
                return static_cast<uint32_t>(
                    std::clamp(static_cast<int>(std::lround(v * 255.0f)), 0, 255));
            };
            rgb[i] = (byte(c[0]) << 16) | (byte(c[1]) << 8) | byte(c[2]);
        }
        if (!ok) continue;
        result.head = rgb[0];
        result.torso = rgb[1];
        result.leftArm = rgb[2];
        result.rightArm = rgb[3];
        result.leftLeg = rgb[4];
        result.rightLeg = rgb[5];
        result.known = true;
        break;
    }
    m_avatarColors = result;
    return m_avatarColors;
}

AvatarRig Game::LocalAvatarRig() const {
    if (m_localModel == 0) return AvatarRig::Unknown;
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_avatarRigModel == m_localModel && m_avatarRigAt >= 0.0 && now - m_avatarRigAt < 0.25) {
        return m_avatarRig;
    }
    m_avatarRigAt = now;
    m_avatarRigModel = m_localModel;
    m_avatarRig = AvatarRig::Unknown;

    std::vector<uintptr_t> children;
    if (!ReadChildren(m_localModel, children)) return m_avatarRig;
    bool r15 = false;
    bool r6 = false;
    for (const uintptr_t child : children) {
        if (child == 0) continue;
        std::string name;
        if (!ReadInstanceName(child, name)) continue;
        if (name == "UpperTorso" || name == "LowerTorso" || name == "LeftUpperArm" ||
            name == "RightUpperArm") {
            r15 = true;
        } else if (name == "Torso" || name == "Left Arm" || name == "Right Arm" ||
                   name == "Left Leg" || name == "Right Leg") {
            r6 = true;
        }
    }
    if (r15) m_avatarRig = AvatarRig::R15;
    else if (r6) m_avatarRig = AvatarRig::R6;
    return m_avatarRig;
}

bool Game::ReadBytes(uintptr_t address, void* out, std::size_t size) const {
    if (!CanRead() || address == 0 || out == nullptr || size == 0) return false;
    ++m_readCalls;
    if (m_kernel != nullptr && m_kernel->IsOpen() && m_kernel->CanRead()) {
        return m_kernel->Read(m_target->Status().pid, address, out, size);
    }
    if (SyscallsActive()) {
        if (m_syscalls->Read(m_target->ProcessHandle(), address, out, size)) return true;
        // fall through: a syscall that the kernel refused must not black out the feature
    }
    SIZE_T read = 0;
    const BOOL ok = ReadProcessMemory(m_target->ProcessHandle(), reinterpret_cast<LPCVOID>(address), out, size, &read);
    return ok != FALSE && read == size;
}

bool Game::WriteBytes(uintptr_t address, const void* data, std::size_t size) const {
    if (!CanWrite() || address == 0 || data == nullptr || size == 0) return false;
    // Canonical, the same gate every read uses: a wrapped or truncated address must never reach
    // WriteProcessMemory.
    if (address < 0x10000ull || address > 0x00007FFFFFFFFFFFull) return false;
    if (m_kernel != nullptr && m_kernel->IsOpen() && m_kernel->CanWrite()) {
        return m_kernel->Write(m_target->Status().pid, address, data, size);
    }
    if (SyscallsActive()) {
        if (m_syscalls->Write(m_target->ProcessHandle(), address, data, size)) return true;
        // fall through to the Win32 call for this one operation
    }
    SIZE_T written = 0;
    const BOOL ok = WriteProcessMemory(m_target->ProcessHandle(), reinterpret_cast<LPVOID>(address), data, size, &written);
    return ok != FALSE && written == size;
}

bool Game::LightingIsLive() const {
    if (m_lighting == 0) return false;
    std::string className;
    return ReadClassName(m_lighting, className) && className == "Lighting";
}

bool Game::MouseServiceIsLive() const {
    if (m_mouseService == 0) return false;
    std::string className;
    return ReadClassName(m_mouseService, className) && className == "MouseService";
}

uintptr_t Game::MouseInputObject() const {
    if (m_mouseService == 0) return 0;
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_mouseInputAt >= 0.0 && now - m_mouseInputAt < 0.1) return m_mouseInput;
    m_mouseInputAt = now;
    m_mouseInput = 0;
    // Two slots are published for this pointer; the primary is used unless it is null. A candidate
    // is accepted only when it is a canonical, aligned pointer that is not inside the service
    // itself, so a shifted layout cannot make us write into the service's own bytes.
    for (const uintptr_t slot : {RbxOffsets::MouseServiceInputObject,
                                 RbxOffsets::MouseServiceInputObject2}) {
        uintptr_t candidate = 0;
        if (!Read(m_mouseService + slot, candidate)) continue;
        if (candidate < 0x10000ull || candidate > 0x00007FFFFFFFFFFFull) continue;
        if ((candidate & 0x7) != 0) continue;
        if (candidate >= m_mouseService && candidate < m_mouseService + 0x1000) continue;
        m_mouseInput = candidate;
        break;
    }
    return m_mouseInput;
}

bool Game::MouseInputObjectIsLive() const {
    if (m_mouseService == 0) return false;
    if (!MouseServiceIsLive()) return false;
    const uintptr_t cached = MouseInputObject();
    if (cached == 0) return false;
    // Re-read the slot without the cache window: the object is only live while the service still
    // points at it, and a re-created MouseService swaps the pointer.
    uintptr_t current = 0;
    if (!Read(m_mouseService + RbxOffsets::MouseServiceInputObject, current) ||
        (current < 0x10000ull || current > 0x00007FFFFFFFFFFFull) || (current & 0x7) != 0) {
        if (!Read(m_mouseService + RbxOffsets::MouseServiceInputObject2, current)) return false;
    }
    return current == cached;
}

bool Game::PrimitiveIsLive(uintptr_t primitive, uintptr_t* owner) const {
    if (primitive < 0x10000ull || primitive > 0x00007FFFFFFFFFFFull) return false;
    uintptr_t part = 0;
    if (!Read(primitive + RbxOffsets::PrimitiveOwner, part)) return false;
    if (part < 0x10000ull || part > 0x00007FFFFFFFFFFFull) return false;
    uintptr_t back = 0;
    if (!Read(part + RbxOffsets::BasePartPrimitive, back)) return false;
    if (back != primitive) return false;
    if (owner != nullptr) *owner = part;
    return true;
}

bool Game::HumanoidIsLive(uintptr_t humanoid) const {
    if (humanoid < 0x10000ull || humanoid > 0x00007FFFFFFFFFFFull) return false;
    float walkSpeed = 0.0f;
    if (!Read(humanoid + RbxOffsets::HumanoidWalkSpeed, walkSpeed)) return false;
    if (!Finite(walkSpeed) || walkSpeed < 0.0f || walkSpeed > 1000.0f) return false;
    float health = 0.0f;
    if (!Read(humanoid + RbxOffsets::HumanoidHealth, health)) return false;
    if (!Finite(health) || health < -1.0f || health > 100000.0f) return false;
    uintptr_t rootPart = 0;
    if (!Read(humanoid + RbxOffsets::HumanoidRootPart, rootPart) || rootPart < 0x10000ull ||
        rootPart > 0x00007FFFFFFFFFFFull) {
        // The dumped HumanoidRootPart slot (0x460) is null on the live client, so requiring it
        // made this whole function return false and every fly/speed/jump/noclip write was
        // refused with an object-changed error. FindRootPart is the same name scan the character
        // refresh already uses; the result is cached per humanoid so the 0x800-byte field walk
        // costs nothing per call.
        if (m_rootHumanoid == humanoid && m_rootPart != 0) {
            rootPart = m_rootPart;
        } else if (FindRootPart(humanoid, rootPart)) {
            m_rootHumanoid = humanoid;
            m_rootPart = rootPart;
        } else {
            return false;
        }
    }

    // Identity, not only plausibility. A Humanoid released by a respawn keeps its old WalkSpeed,
    // Health and RootPart in the page until the allocator reuses it, so the three reads above
    // — the whole previous check — passed on a dead object and let a feature write into it.
    // The parent pair is what a recycled page cannot reproduce: the Humanoid's Parent must be a
    // model, and the RootPart's Parent must be that same model.
    uintptr_t model = 0;
    if (!Read(humanoid + RbxOffsets::InstanceParent, model) || !Canonical(model)) return false;
    uintptr_t rootParent = 0;
    if (!Read(rootPart + RbxOffsets::InstanceParent, rootParent)) return false;
    return rootParent == model;
}

bool Game::PartIsLive(uintptr_t part) const {
    if (part < 0x10000ull || part > 0x00007FFFFFFFFFFFull) return false;
    uintptr_t primitive = 0;
    if (!Read(part + RbxOffsets::BasePartPrimitive, primitive) || !Canonical(primitive)) return false;
    uintptr_t owner = 0;
    if (!Read(primitive + RbxOffsets::PrimitiveOwner, owner)) return false;
    return owner == part;
}

bool Game::ModelIsCharacter(uintptr_t model) const {
    if (!Canonical(model)) return false;
    for (const Entity& entity : m_entities) {
        if (entity.model == model) return true;
    }
    return false;
}

namespace {

bool WithinObject(uintptr_t base, std::size_t span, uintptr_t address, std::size_t size) {
    if (base == 0 || span == 0 || size == 0 || size > span) return false;
    if (address < base) return false;
    const std::size_t offset = static_cast<std::size_t>(address - base);
    if (offset >= span) return false;
    return size <= span - offset;
}

}  // namespace

bool Game::CameraStillCurrent() const {
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    // 5 ms, not 15: the camera writer runs at 200 Hz, so a 15 ms cache let up to three writes land
    // after the camera object had already been replaced by a respawn.
    if (m_writeCameraAt >= 0.0 && now - m_writeCameraAt < 0.005) return m_writeCameraOk;
    m_writeCameraAt = now;
    uintptr_t camera = 0;
    m_writeCameraOk = m_status.workspace != 0 &&
                      Read(m_status.workspace + RbxOffsets::WorkspaceCurrentCamera, camera) &&
                      Canonical(camera) && camera == m_status.camera;
    return m_writeCameraOk;
}

bool Game::LightingStillCurrent() const {
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_writeLightingAt >= 0.0 && now - m_writeLightingAt < 0.1) return m_writeLightingOk;
    m_writeLightingAt = now;
    m_writeLightingOk = LightingIsLive();
    return m_writeLightingOk;
}

bool Game::InputObjectStillCurrent() const {
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_writeInputAt >= 0.0 && now - m_writeInputAt < 0.1) return m_writeInputOk;
    m_writeInputAt = now;
    m_writeInputOk = MouseInputObjectIsLive();
    return m_writeInputOk;
}

bool Game::MouseServiceStillCurrent() const {
    // Same freshness budget as Lighting: the class-name read is a handful of ReadProcessMemory
    // calls and the silent writer runs at kilohertz, so it is cached briefly rather than per write.
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    if (m_writeMouseAt >= 0.0 && now - m_writeMouseAt < 0.1) return m_writeMouseOk;
    m_writeMouseAt = now;
    m_writeMouseOk = MouseServiceIsLive();
    return m_writeMouseOk;
}

bool Game::WriteAddressAllowed(WriteTag tag, uintptr_t address, std::size_t size) const {
    if (address < 0x10000ull || address > 0x00007FFFFFFFFFFFull) return false;
    if (size == 0 || size > 0x1000) return false;
    switch (tag) {
        case WriteTag::Camera:
            return WithinObject(m_status.camera, 0x400, address, size) && CameraStillCurrent();
        case WriteTag::Freecam:
            // The detached camera CFrame (rotation + position) and its detach fields, or the local
            // root primitive's translation for Lock Character / teleport.
            return (WithinObject(m_status.camera, 0x400, address, size) && CameraStillCurrent()) ||
                   (m_status.primitive != 0 && WithinObject(m_status.primitive, 0x200, address, size) &&
                    PrimitiveIsLive(m_status.primitive));
        case WriteTag::Silent:
            // Three legitimate targets: the camera (redirection), the service itself (the dumped
            // MousePosition), and the service's InputObject (where published externals write the
            // cursor). The input-object case re-proves the owner pointer on every write, so a
            // service that swapped or freed its InputObject cannot take a write into freed memory.
            return (WithinObject(m_status.camera, 0x400, address, size) && CameraStillCurrent()) ||
                   (WithinObject(m_mouseService, 0x100, address, size) &&
                    MouseServiceStillCurrent()) ||
                   (WithinObject(MouseInputObject(), 0x400, address, size) &&
                    InputObjectStillCurrent());
        case WriteTag::SilentRotation: {
            // The target primitive is re-proved live on every write, and the address has to sit
            // inside that primitive's own span. A part freed by a respawn fails both.
            const uintptr_t primitive = m_silentRotationTarget.load(std::memory_order_relaxed);
            return primitive != 0 && WithinObject(primitive, 0x400, address, size) &&
                   PrimitiveIsLive(primitive);
        }
        case WriteTag::World:
            return WithinObject(m_lighting, 0x400, address, size) && LightingStillCurrent();
        case WriteTag::Speed:
        case WriteTag::Jump:
            return WithinObject(m_status.humanoid, 0x1000, address, size);
        case WriteTag::Fly:
            return WithinObject(m_status.humanoid, 0x1000, address, size) ||
                   WithinObject(m_status.primitive, 0x200, address, size);
        case WriteTag::Noclip:
        case WriteTag::Wallbang:
        case WriteTag::Hitbox:
        case WriteTag::HideSelf:
        case WriteTag::Other:
        default:
            // The caller confirmed the object this tick through PrimitiveIsLive / PartIsLive; the
            // canonical-address check above is the only thing this layer can add cheaply.
            return true;
    }
}

const char* Game::WriteTagName(WriteTag tag) {
    switch (tag) {
        case WriteTag::Speed: return "speed";
        case WriteTag::Jump: return "jump";
        case WriteTag::Fly: return "fly";
        case WriteTag::Noclip: return "noclip";
        case WriteTag::HideSelf: return "hide-self";
        case WriteTag::Hitbox: return "hitbox";
        case WriteTag::Wallbang: return "wallbang";
        case WriteTag::World: return "world";
        case WriteTag::Camera: return "camera-aim";
        case WriteTag::Freecam: return "freecam";
        case WriteTag::Silent: return "silent-aim";
        case WriteTag::SilentRotation: return "silent-rot";
        default: return "other";
    }
}

bool Game::WritePrimitiveField(WriteTag tag, uintptr_t primitive, uintptr_t fieldOffset,
                               const void* data, std::size_t size) const {
    if (primitive == 0 || data == nullptr || size == 0 || size > 0x400) return false;
    if (fieldOffset > 0x400) return false;
    // Proven here so the gate that runs inside WriteTagged checks the same object this call was
    // computed for, instead of trusting a pointer from an earlier tick.
    if (!PrimitiveIsLive(primitive)) {
        m_writeRefused.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    m_silentRotationTarget.store(primitive, std::memory_order_relaxed);
    const bool ok = WriteTagged(tag, primitive + fieldOffset, data, size);
    m_silentRotationTarget.store(0, std::memory_order_relaxed);
    return ok;
}

bool Game::WriteTagged(WriteTag tag, uintptr_t address, const void* data, std::size_t size) const {
    // The object gate runs first: a write that no longer belongs to the object it was computed for
    // is refused here instead of being handed to WriteProcessMemory.
    const bool allowed = WriteAddressAllowed(tag, address, size);
    const bool ok = allowed && WriteBytes(address, data, size);
    // Recorded whether or not it succeeded: a refusal right before the client dies is evidence too.
    if (!allowed) m_writeRefused.fetch_add(1, std::memory_order_relaxed);
    const unsigned index = m_writeCursor.fetch_add(1, std::memory_order_relaxed) % kWriteJournalSize;
    WriteRecord& record = m_writeJournal[index];
    record.address = address;
    record.size = size;
    record.tag = tag;
    record.tick = GetTickCount64();
    record.allowed = allowed;
    return ok;
}

std::string Game::WriteJournal() const {
    std::string text;
    const unsigned cursor = m_writeCursor.load(std::memory_order_relaxed);
    const unsigned count = std::min(cursor, kWriteJournalSize);
    if (count == 0) return "(no writes)\n";
    char line[160];
    for (unsigned i = 1; i <= count; ++i) {
        const unsigned index = (cursor - i) % kWriteJournalSize;
        const WriteRecord& record = m_writeJournal[index];
        if (record.address == 0) continue;
        std::snprintf(line, sizeof(line), "  %-11s 0x%llX  %zu bytes  t=%llu ms%s\n",
                      WriteTagName(record.tag),
                      static_cast<unsigned long long>(record.address), record.size,
                      static_cast<unsigned long long>(record.tick),
                      record.allowed ? "" : "  REFUSED (object changed)");
        text += line;
    }
    return text.empty() ? "(no writes)\n" : text;
}

bool Game::WriteFloat(uintptr_t address, float value) const {
    return Write(address, value);
}

bool Game::WriteByte(uintptr_t address, unsigned char value) const {
    return Write(address, value);
}

bool Game::ReadVec3(uintptr_t address, Vec3& value) const {
    return ReadBytes(address, &value, sizeof(value));
}

bool Game::WriteVec3(uintptr_t address, const Vec3& value) const {
    return WriteBytes(address, &value, sizeof(value));
}

std::vector<uintptr_t> Game::ModelPartPrimitives(uintptr_t model, int maxDepth) const {
    std::vector<uintptr_t> parts;
    if (!Canonical(model) || maxDepth < 0) return parts;

    std::vector<uintptr_t> level{model};
    for (int depth = 0; depth <= maxDepth && !level.empty() && parts.size() < 256; ++depth) {
        std::vector<uintptr_t> next;
        for (const uintptr_t instance : level) {
            std::vector<uintptr_t> children;
            if (!ReadChildren(instance, children)) continue;
            for (const uintptr_t child : children) {
                if (!Canonical(child)) continue;
                uintptr_t primitive = 0;
                if (Read(child + RbxOffsets::BasePartPrimitive, primitive) && Canonical(primitive)) {
                    uintptr_t owner = 0;
                    if (Read(primitive + RbxOffsets::PrimitiveOwner, owner) && owner == child) {
                        parts.push_back(primitive);
                        continue;  // a BasePart's children are attachments/decorations, not parts
                    }
                }
                if (next.size() < 128) next.push_back(child);
            }
        }
        level.swap(next);
    }
    return parts;
}

std::vector<uintptr_t> Game::CharacterPrimitives(const Entity& entity) const {
    std::vector<uintptr_t> primitives;
    primitives.reserve(entity.bones.size() + 2);
    auto push = [&primitives](uintptr_t value) {
        if (value == 0) return;
        for (uintptr_t existing : primitives) {
            if (existing == value) return;
        }
        primitives.push_back(value);
    };
    push(entity.rootPrimitive);
    // RootPart -> BasePart.Primitive, for the case where the primitive scan fallback left
    // rootPrimitive at zero but the part object is known.
    if (entity.rootPart != 0) {
        uintptr_t primitive = 0;
        if (Read(entity.rootPart + RbxOffsets::BasePartPrimitive, primitive)) push(primitive);
    }
    for (const Bone& bone : entity.bones) push(bone.primitive);
    return primitives;
}
