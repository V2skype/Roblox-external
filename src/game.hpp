#pragma once

#include "target.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return Vec3{a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float scale) { return Vec3{a.x * scale, a.y * scale, a.z * scale}; }

// One body part of a character, kept addressable so the skeleton can follow animation frames.
struct Bone {
    std::string name;
    uintptr_t primitive = 0;
    Vec3 position;
    // The part's oriented box (Primitive.Size, half-extents; Primitive.Rotation, row-major 3x3).
    // Size is read once at entity scan time, rotation refreshes with the bone so the chams and the
    // wireframe skeleton follow limb animation. boxValid is false when the reads were rejected,
    // in which case the part is drawn as a point/line only.
    Vec3 size;
    float rotation[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    bool boxValid = false;
};

// One drawn / aimed-at character. Found through the Players service when the child layout
// validates, otherwise by walking World.Primitives and grouping the parts by parent Model.
struct Entity {
    uintptr_t model = 0;
    uintptr_t player = 0;
    uintptr_t humanoid = 0;
    uintptr_t rootPart = 0;
    uintptr_t rootPrimitive = 0;
    std::string name;
    // Name of an equipped Tool child of the character model (empty when none is held). Read at
    // entity-scan time from the model's direct children, with a one-level search inside
    // Model/Folder children like Game::LocalToolName.
    std::string tool;

    // Player.Team, when the entity came from the Players service.
    uint64_t team = 0;
    bool teamKnown = false;

    bool isLocal = false;
    bool valid = false;

    // Consecutive failed root-position reads. A single transient read failure used to clear `valid`
    // for one frame, which is exactly the "box blinks out for a moment" glitch. The entity is only
    // marked invalid after a short streak, using its last good position in the meantime.
    int missStreak = 0;

    float health = 0.0f;
    float maxHealth = 100.0f;

    // World AABB of the whole character, measured across all of its parts at scan time.
    Vec3 center;
    Vec3 halfExtent;
    Vec3 centerOffset;  // center - rootPosition, so the box follows the root between scans
    Vec3 rootPosition;

    // Character-assembly parts, refreshed every frame. Empty on the primitive-scan fallback.
    std::vector<Bone> bones;

    // Geometric line of sight against the cached world part list (Game::OccludersReady).
    // `visible` is meaningful only once a test has run for this model; before that the ESP
    // draws the configured normal colour instead of claiming an occluded state.
    bool visible = true;
    bool visibilityKnown = false;
    double visibilityTime = -1.0;
};

struct GameStatus {
    bool resolved = false;
    std::string failReason;

    bool buildKnown = false;
    bool buildMatches = false;
    std::string buildId;
    // Which table the values below come from: "compiled / offsets.live.ini (...)".
    std::string tableSource;

    uintptr_t staticPointer = 0;
    uintptr_t fakeDataModel = 0;
    uintptr_t dataModel = 0;
    // DataModel identity (DataModel + 0x198/0x1A0/0x1A8/0x1C4; Skid-Hub dump 0.751.0.7511594,
    // read live on version-c1f9d027352b4852). placeKnown is true only when PlaceId and GameId both
    // read as positive values on the object whose class is DataModel.
    bool placeKnown = false;
    int64_t creatorId = 0;
    int64_t gameId = 0;
    int64_t placeId = 0;
    int32_t placeVersion = 0;
    uintptr_t workspace = 0;
    uintptr_t camera = 0;
    uintptr_t humanoid = 0;
    uintptr_t rootPart = 0;
    uintptr_t primitive = 0;

    std::string dataModelName;
    std::string workspaceName;
    std::string cameraName;
    std::string subjectName;

    // Reflection: read straight from the engine's ClassDescriptor chain. Independent of the
    // RVA table, so it is what tells us the offset table still describes the right object.
    bool reflectionOk = false;
    std::string dataModelClass;
    std::string workspaceClass;
    std::string cameraClass;
    std::string subjectClass;
    bool subjectIsHumanoid = false;
    std::string subjectRejected;  // non-empty => CameraSubject is not a Humanoid

    bool humanoidValid = false;
    float walkSpeed = 0.0f;
    float health = 0.0f;
    // Why the humanoid is 0 on this pass (empty when it resolved). Every gate in RefreshCharacter
    // writes one, so "fly does nothing" is answerable from the diagnostics instead of guessed.
    std::string humanoidNote;

    // Local player's Team (Players service), for the ESP team filter. Unknown in games that do
    // not assign teams; both fields stay zero/empty then.
    uint64_t localTeam = 0;
    bool localTeamKnown = false;

    bool flyReady = false;
    Vec3 position;
    bool cameraUsable = false;
    std::string basis = "world";
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};

    // Humanoid.MoveDirection: the engine's own world-space wish direction from WASD + camera.
    Vec3 moveDirection;
    bool moveDirectionLive = false;

    // Render projection. Read from VisualEngine every frame; validated before use.
    bool viewUsable = false;
    float viewMatrix[16]{};
    Vec3 cameraPosition;

    // Entity scan diagnostics.
    bool scanRunning = false;
    int scanPhase = 0;
    int primitiveCount = 0;
    int candidateModels = 0;
    int characterCount = 0;
    std::string entityNote;

    // Visibility check diagnostics. The occluder list is built from Workspace.World.Primitives
    // and refreshed in the background; until it is ready nothing is reported as occluded.
    bool occludersReady = false;
    bool occluderScanRunning = false;
    int occluderCount = 0;
    std::string occluderNote;
};

class KernelMemory;
class DirectSyscall;

// Local avatar's six body-part colours read from the character's BodyColors child (memory order:
// assumed Head, Torso, LeftArm, RightArm, LeftLeg, RightLeg). `known` is false when the child
// is missing, unreadable, or any record fails the plausibility check; callers then fall back to
// a default palette instead of painting a garbage colour.
struct AvatarColors {
    bool known = false;
    uint32_t head = 0;
    uint32_t torso = 0;
    uint32_t leftArm = 0;
    uint32_t rightArm = 0;
    uint32_t leftLeg = 0;
    uint32_t rightLeg = 0;
};

// Rig type of the local character, read from its body-part names: R15 when UpperTorso /
// LowerTorso / LeftUpperArm exist, R6 when Torso / "Left Arm" / "Left Leg" exist. Unknown when
// the character is not resolved or carries neither set.
enum class AvatarRig { Unknown, R15, R6 };

class Game {
public:
    void Bind(Target* target) { m_target = target; }

    // Direct-syscall transport, the mechanism the reference client uses for the same writes. It
    // sits between the kernel driver and the ordinary Win32 call: kernel > syscalls > Win32. Every
    // read and write in this class goes through whichever of the three is active, so enabling it
    // changes the transport only, never the address checks above it. A failure inside a syscall
    // write falls back to WriteProcessMemory for that one operation instead of losing the write.
    void SetSyscalls(DirectSyscall* syscalls) { m_syscalls = syscalls; }
    void EnableSyscalls(bool enable) { m_syscallsOn = enable; }
    bool SyscallsActive() const;
    std::string SyscallStatus() const;
    // Writes that went through the syscall stubs since start-up (0 when the transport is off).
    unsigned long SyscallWrites() const;

    // Name of the local character's currently equipped Tool, empty when nothing is held or the
    // child list cannot be walked. Read from the live character each call (cached 250 ms) and
    // used by the silent-aim projectile filter, which is the one thing the reference client does
    // with the tool's name (`Bow` / `Crossbow` are compared in its silent-aim tick).

    // Optional kernel transport. When set and open, every read and write goes through the driver
    // instead of ReadProcessMemory/WriteProcessMemory; the address checks and pacing above it are
    // unchanged. Process discovery and the module base still come from Target, which needs a
    // handle, so a driver that blocks every handle is not enough on its own.
    void SetKernel(KernelMemory* kernel) { m_kernel = kernel; }

    void Refresh();
    bool RefreshCharacter();
    // Drops the cached entity list, occluder list, character slow-pass timer and scan timers so
    // the next ticks read everything again from the live client (Session card -> Rescan).
    void ForceRescan();

    // Scans the world part list and rebuilds the entity list. Chunked: each call does a bounded
    // amount of work, so a 20k-part map never stalls a frame.
    void TickEntities(int maxPrimitives, double now);

    // What the current feature set actually needs from the scan. When nothing reads entities the
    // world walk is skipped entirely and the published list is dropped, so a closed menu with ESP
    // and aim off costs no reads at all. `bones` covers the per-bone position reads (skeleton, head
    // dot, aim points), which are the single largest recurring read cost and are pointless when
    // only the box and the name are drawn. `visibility` covers the occluder cache that only the
    // line-of-sight colour and wall bang read. Defaults are all true so a caller that never sets
    // them keeps the old behaviour.
    // partBoxes: also refresh each bone's Primitive.Rotation so the chams / wireframe skeleton
    // follow limb animation. That is one extra read per bone per bone tick, so it is only paid
    // while a consumer of the part boxes is on.
    void SetScanDemand(bool entities, bool bones, bool visibility, bool partBoxes = false);

    const GameStatus& Status() const { return m_status; }
    const std::vector<Entity>& Entities() const { return m_entities; }

    // True when this entity is the local player's own character, even if the scan that produced it
    // could not tag it (the primitive fallback path has no Player object to compare). Checked by
    // every consumer that must never draw or target yourself.
    bool IsSelf(const Entity& entity) const;

    // Players.LocalPlayer.ModelInstance: the local character model, 0 until it is resolved.
    uintptr_t LocalModel() const { return m_localModel; }

    // The name of the BasePart that owns `primitive`, resolved through Primitive.Owner. Public
    // because the silent-aim rotation method has to pick the character's root part out of
    // ModelPartPrimitives, and the name is the only discriminator the tool already trusts. False
    // when the owner does not describe itself or its name cannot be read.
    bool PrimitivePartName(uintptr_t primitive, std::string& name) const;

    // The destination Matcha's rotation write resolves: the Camera instance's child whose name is
    // "Part", then that part's Primitive (BasePart.Primitive, 0x178). This is the same two-step
    // lookup published externals use for camera-basis silent aim, and the same shape Matcha's own
    // chain has (`ReadPtr(instance_named_Part + 0x178) + 0xB0`). Returns 0 - with the reason in
    // `note` when it is non-null - when the camera has no such child, when its child list cannot
    // be read, or when the primitive does not point back at the part that owns it. 0 is never
    // turned into an address by the caller: it falls back to the camera CFrame block instead.
    uintptr_t CameraBasisPrimitive(std::string* note = nullptr) const;

    // Every BasePart.Primitive under `model`, including accessories and tools, found by walking the
    // instance child list up to `maxDepth` levels. Each candidate is accepted only when the part at
    // BasePart.Primitive points back at the instance (Primitive.Owner == instance), so a child that
    // is not a BasePart cannot contribute a garbage address. Bounded: 256 parts, 128 children per
    // level. Empty when the model is 0 or the child layout does not validate.
    std::vector<uintptr_t> ModelPartPrimitives(uintptr_t model, int maxDepth) const;

    // Lighting service, resolved from the DataModel child list. 0 until the service list validates.
    uintptr_t LightingAddress() const { return m_lighting; }

    // True when the cached Lighting object still answers with its own class name. The WORLD write
    // path checks this: after a place change the cached address belongs to a freed object, and a
    // fog/ambient write into it corrupts whatever the allocator put there.
    bool LightingIsLive() const;

    // MouseService, resolved the same way. 0 when the client does not expose it as a DataModel
    // child; the silent-aim mouse path is gated on this rather than guessing an address.
    uintptr_t MouseServiceAddress() const { return m_mouseService; }

    // True when the cached MouseService still answers with its own class name. Silent aim's mouse
    // path writes an 8-byte Vector2 into that object every tick; after a place change the cached
    // address is a freed page and the write lands in whatever the allocator reused it for, which
    // is the blind-write case that ends with the client hard-asserting on a corrupt refcount.
    bool MouseServiceIsLive() const;

    // MouseService.InputObject (dumped +0xE8, +0xF8 fallback): the object that, on published
    // external implementations of this feature, carries the live MousePosition Vector2 at +0xBC.
    // The dumped MouseService.MousePosition (+0xBC) on the service itself reads (0, 0) on this
    // build, which is what that field being on the input object looks like from outside. Resolved
    // from the live pointer each time (cached 100 ms), never guessed: 0 means the slot is null or
    // does not hold a canonical pointer.
    uintptr_t MouseInputObject() const;

    // The same object still being the one the live MouseService points at, and the service still
    // being a MouseService. Silent-aim writes into the input object are gated on this.
    bool MouseInputObjectIsLive() const;

    // The primitives the line-of-sight test treats as occluders. Read-only view so the wall-bang
    // path can clear Primitive.Flags.CanQuery on exactly the parts the ESP considers solid.
    const std::vector<uintptr_t>& OccluderPrimitives() const { return m_occluderPrimitives; }
    bool OccludersReady() const { return m_occludersReady; }

    // Diagnostics only: why the local-humanoid fallback and the world primitive list do or do not
    // resolve. It reports the local model's child classes and every `world + offset` slot that
    // looks like a primitive vector, verified through Primitive.Owner back to a readable BasePart
    // class. Read-only, no state changes; the --diag report prints it.
    std::string ProbeLivePaths() const;

    bool CanRead() const;
    bool CanWrite() const;

    // ---- write safety ----------------------------------------------------
    // An address kept from an earlier tick is only written when the object still describes
    // itself. A respawn or a despawn frees the old object and the client's allocator reuses that
    // page almost immediately; a Vector3 or a Size written into whatever object now lives there
    // corrupts it, and the client dies with "Reference count corrupt" (seen in its own log).
    //
    // PrimitiveIsLive: Primitive.Owner is canonical and that BasePart still points back at this
    // primitive. This is the same back-pointer the part walk trusts, so a recycled page fails it.
    // HumanoidIsLive: WalkSpeed and Health are in range and HumanoidRootPart is canonical.
    // Both cost two or three reads; call them on the write path only, never per entity per frame.
    bool PrimitiveIsLive(uintptr_t primitive, uintptr_t* owner = nullptr) const;
    bool HumanoidIsLive(uintptr_t humanoid) const;
    // BasePart identity: BasePart.Primitive is canonical and that Primitive.Owner still points
    // back at the part. Used by the hide-self restore, which writes into a BasePart field and
    // used to write into a part that had already been released.
    bool PartIsLive(uintptr_t part) const;
    // Workspace.Terrain, resolved by class name with the other services. The wall-bang pass skips
    // its primitive: clearing CanQuery on the terrain block is not a wall removal, and it is the
    // one world primitive whose query path the engine does not expect to be disabled.
    uintptr_t TerrainAddress() const { return m_terrain; }
    // True when `model` is one of the tracked character models. The wall-bang pass uses it to
    // leave player parts alone: they are in the world primitive list too, and disabling their
    // queries only breaks the client's own character raycasts.
    bool ModelIsCharacter(uintptr_t model) const;

    // Feature tag for the write journal below.
    enum class WriteTag : int {
        Other = 0,
        Speed,
        Jump,
        Fly,
        Noclip,
        HideSelf,
        Hitbox,
        Wallbang,
        World,
        Camera,
        // Freecam: the camera CFrame / CameraType / CameraSubject while detached, and the local
        // root primitive for Lock Character / teleport. Kept apart from Camera (camera aim) so the
        // journal names the feature that wrote.
        Freecam,
        Silent,
        // The silent-aim rotation write: a 36-byte block inside a live primitive, the destination
        // Matcha's own consumer uses (BasePart.Primitive then +0xB0). It is kept apart from Silent
        // so the mouse/camera gate above cannot be widened to admit an arbitrary object.
        SilentRotation,
    };
    static const char* WriteTagName(WriteTag tag);

    // WriteBytes with the feature recorded. Every exploit write goes through this so a client
    // crash can be attributed to the write that preceded it instead of guessed at.
    bool WriteTagged(WriteTag tag, uintptr_t address, const void* data, std::size_t size) const;

    // ---- object identity --------------------------------------------------
    // An address kept from an earlier tick only proves it was an object once. Every Roblox
    // Instance carries a pointer to its ClassDescriptor at +0x18, and every ClassDescriptor is a
    // static inside the client module image. A page that was freed and handed to the allocator
    // (which is what a respawn or a despawn does) does not have that pointer, so this check fails
    // for exactly the writes that kill the client with "Reference count corrupt".
    bool DescriptorInModule(uintptr_t descriptor) const;
    bool InstanceLooksLive(uintptr_t instance) const;

    // PrimitiveIsLive plus the descriptor proof on the owning BasePart.
    bool PrimitiveIsLiveStrict(uintptr_t primitive, uintptr_t* owner = nullptr) const;

    // Object-scoped writes. The caller names the object and the offset of the field inside it, so
    // the object's identity is re-proven at the moment of the write instead of being trusted from
    // the tick that resolved it. All of these refuse (and record the refusal in the journal) when
    // the object no longer describes itself.
    bool WritePrimitiveField(WriteTag tag, uintptr_t primitive, uintptr_t fieldOffset,
                             const void* data, std::size_t size) const;
    bool WritePartField(WriteTag tag, uintptr_t part, uintptr_t fieldOffset, const void* data,
                        std::size_t size) const;
    bool WriteHumanoidField(WriteTag tag, uintptr_t humanoid, uintptr_t fieldOffset,
                            const void* data, std::size_t size) const;

    // The last writes, newest first, as text for the diagnostics file. Also dumped to
    // write_journal.txt when the client process disappears, so the next crash outlives the process
    // that caused it.
    std::string WriteJournal() const;
    // Monotonic count of tagged writes. The periodic journal snapshot uses it to skip a rewrite
    // when nothing has been written since the last one.
    unsigned WriteCount() const { return m_writeCursor.load(std::memory_order_relaxed); }
    // Writes the gate refused because the object they were computed for had changed. A non-zero
    // number that keeps climbing means an object is being re-resolved every tick (place change,
    // respawn loop), not that the table is wrong.
    unsigned WriteRefusedCount() const { return m_writeRefused.load(std::memory_order_relaxed); }
    // Every tagged write is range-checked against the object it claims to belong to before it
    // reaches WriteProcessMemory, and the camera / Lighting objects are re-read live (at most every
    // 15 ms / 100 ms) so a place change cannot turn a cached pointer into a blind write. Returns
    // false for a write that does not belong to the current object.
    bool WriteAddressAllowed(WriteTag tag, uintptr_t address, std::size_t size) const;
    void RecordWrite(WriteTag tag, uintptr_t address, std::size_t size, bool allowed) const;

    const std::string& LocalToolName() const;

    // Body colours of the local character, cached like LocalToolName (250 ms / model change).
    AvatarColors LocalAvatarColors() const;

    // Rig type of the local character (R15 / R6), cached like LocalAvatarColors.
    AvatarRig LocalAvatarRig() const;

    // Number of ReadProcessMemory calls since start. Displayed next to the frame time so the cost
    // of the refresh loop is visible instead of guessed at.
    std::uint64_t ReadCallCount() const { return m_readCalls; }

    // True when the straight segment from the camera to `point` reaches it without crossing a
    // cached world part. Purely geometric: parts owned by the tested character are skipped, and
    // the segment stops 1 stud short of the point so standing against a wall does not count as
    // being behind it. Returns true while the occluder list is still building.
    bool LineOfSight(const Vec3& point, const Entity& target) const;

    bool ReadBytes(uintptr_t address, void* out, std::size_t size) const;
    bool WriteBytes(uintptr_t address, const void* data, std::size_t size) const;

    template <typename T>
    bool Read(uintptr_t address, T& value) const {
        return ReadBytes(address, &value, sizeof(T));
    }

    template <typename T>
    bool Write(uintptr_t address, const T& value) const {
        return WriteBytes(address, &value, sizeof(T));
    }

    bool WriteFloat(uintptr_t address, float value) const;
    bool WriteByte(uintptr_t address, unsigned char value) const;
    bool ReadVec3(uintptr_t address, Vec3& value) const;
    bool WriteVec3(uintptr_t address, const Vec3& value) const;

    // Engine render projection. Verified against the live matrix; see offsets_roblox.hpp.
    bool WorldToScreen(const Vec3& world, float width, float height, float& screenX, float& screenY) const;

    // Render size the camera viewport pair is expressed in: VisualEngine+0xB10 (float[4], what the
    // reference silent loop calls visualengine.get_dimensions()), falling back to the camera's own clone at
    // Camera+0x2C4 when the visual engine is not resolved. Returns false when neither reads
    // plausibly, so a caller can fall back to the window's client rect instead of guessing.
    bool ViewportSize(float& width, float& height) const;

private:
    struct ModelBounds {
        Vec3 min;
        Vec3 max;
        int parts = 0;
    };

    // One cached world part used for the line-of-sight test. `rotation` is the primitive CFrame
    // rotation read from Primitive.Rotation (row-major, same column convention as the camera
    // CFrame); `rotated` is false when that read was rejected, which falls back to an axis-aligned
    // box. `model` is the part's parent Model, so a character's own parts never occlude it.
    struct Occluder {
        Vec3 center;
        Vec3 half;
        float rotation[9]{};
        bool rotated = false;
        uintptr_t primitive = 0;
        uintptr_t model = 0;
    };

    // Starts/chunks/finishes the occluder scan, then refreshes per-entity visibility. Both are
    // driven from TickEntities so they share the same bounded per-frame budget.
    void RefreshVisibility(double now);

    uintptr_t ModuleBase() const;
    bool ReadClassName(uintptr_t instance, std::string& name) const;
    bool ReadInstanceName(uintptr_t instance, std::string& name) const;
    bool ReadStdString(uintptr_t address, std::string& text) const;
    bool TryDataModel(uintptr_t holder, uintptr_t& dataModel, std::string& workspaceName) const;
    bool ReadMoveDirection(uintptr_t humanoid);
    void ResolveCameraBasis();
    bool FindRootPart(uintptr_t humanoid, uintptr_t& rootPart) const;
    // Local character's Humanoid through Player.ModelInstance, used when CameraSubject is not a
    // Humanoid. Returns false unless the class reads back as Humanoid and WalkSpeed is sane.
    bool ResolveLocalHumanoid(uintptr_t& humanoid) const;
    void RefreshView();

    // Instance children through the shared_ptr block at +0x70. Returns false when the
    // layout does not look like a child list; callers then fall back.
    bool ReadChildren(uintptr_t instance, std::vector<uintptr_t>& children) const;
    // Players service -> Player -> character -> Humanoid/parts. Replaces the primitive
    // scan when the child layout validates; supplied by externalskid's table.
    bool BuildPlayersEntities();

    void ResolveRootPosition();
    void BeginEntityScan();
    // `deadline` is a QueryPerformanceCounter second; a scan step stops when it is reached even if
    // the primitive budget is not used up, which keeps a 40k-part map from spiking a frame.
    bool ScanParts(int maxPrimitives, double deadline);
    bool ScanModels(int maxModels);
    void RefreshEntityPositions();
    void TickOccluders(int maxPrimitives, double now, double deadline);
    void IdleOccluders(const char* note);

    Target* m_target = nullptr;
    KernelMemory* m_kernel = nullptr;
    DirectSyscall* m_syscalls = nullptr;
    bool m_syscallsOn = false;
    mutable std::uint64_t m_readCalls = 0;
    // Equipped Tool lookup for the silent-aim projectile filter. The child walk behind it is a
    // handful of reads, so it is cached rather than repeated per frame.
    mutable std::string m_toolName;
    mutable double m_toolNameAt = -1.0;
    mutable uintptr_t m_toolNameModel = 0;
    mutable AvatarColors m_avatarColors;
    mutable double m_avatarColorsAt = -1.0;
    mutable uintptr_t m_avatarColorsModel = 0;
    mutable AvatarRig m_avatarRig = AvatarRig::Unknown;
    mutable double m_avatarRigAt = -1.0;
    mutable uintptr_t m_avatarRigModel = 0;

    struct WriteRecord {
        uintptr_t address = 0;
        std::size_t size = 0;
        WriteTag tag = WriteTag::Other;
        std::uint64_t tick = 0;
        bool allowed = true;
    };
    // Freshness caches for the write gate. Both are only read from the write path.
    bool CameraStillCurrent() const;
    bool LightingStillCurrent() const;
    bool MouseServiceStillCurrent() const;
    bool InputObjectStillCurrent() const;
    mutable uintptr_t m_writeCameraChecked = 0;
    mutable double m_writeCameraAt = -1.0;
    mutable bool m_writeCameraOk = false;
    mutable double m_writeLightingAt = -1.0;
    mutable bool m_writeLightingOk = false;
    mutable double m_writeMouseAt = -1.0;
    mutable bool m_writeMouseOk = false;
    // MouseService.InputObject cache (pointer read from the service). One 8-byte read per 100 ms.
    mutable uintptr_t m_mouseInput = 0;
    mutable double m_mouseInputAt = -1.0;
    // Freshness of the "the service still points at that InputObject" proof, same budget as the
    // MouseService class-name check it sits next to.
    mutable double m_writeInputAt = -1.0;
    mutable bool m_writeInputOk = false;
    static constexpr unsigned kWriteJournalSize = 256;
    mutable bool m_journalDumped = false;
    mutable std::array<WriteRecord, kWriteJournalSize> m_writeJournal{};
    mutable std::atomic<unsigned> m_writeCursor{0};
    mutable std::atomic<unsigned> m_writeRefused{0};
    // The primitive WritePrimitiveField last proved live. WriteAddressAllowed reads it so the
    // identity proof is part of the gate rather than a promise the caller made earlier.
    mutable std::atomic<uintptr_t> m_silentRotationTarget{0};
    double m_lastCharacterSlow = -1.0;
    double m_lastBoneRefresh = -1.0;
    // Humanoid -> HumanoidRootPart cache. Written by RefreshCharacter and by HumanoidIsLive's
    // fallback scan (hence mutable: that check is const but must memoise the field walk).
    mutable uintptr_t m_rootHumanoid = 0;
    mutable uintptr_t m_rootPart = 0;
    uintptr_t m_visual = 0;
    uintptr_t m_players = 0;
    uintptr_t m_localPlayer = 0;
    // Players.LocalPlayer.ModelInstance: the local character model as the Players service sees
    // it. The primitive fallback scan has no Player to compare, so this is what tags self there.
    uintptr_t m_localModel = 0;
    GameStatus m_status;
    std::chrono::steady_clock::time_point m_lastRefresh{};

    std::vector<Entity> m_entities;
    // True when m_entities is the Players-service list (names, teams, local flag). An empty
    // Players pass is not "in charge": the world primitive scan takes over so games whose
    // character rigs are not standard Player children still get entities.
    bool m_entitiesFromPlayers = false;
    // Scan results accumulate here and replace m_entities only when the scan completes, so the
    // previously published list (ESP, aim) keeps working for the whole rescan window.
    std::vector<Entity> m_scanEntities;
    bool m_scanActive = false;
    int m_scanPhase = 0;
    std::vector<uintptr_t> m_scanPrimitives;
    std::size_t m_scanIndex = 0;
    std::unordered_map<uintptr_t, ModelBounds> m_scanModels;
    std::unordered_map<uintptr_t, ModelBounds>::const_iterator m_modelCursor;
    double m_lastScanFinish = -1.0;
    // Set on the first tick the chain fails to resolve, cleared as soon as it resolves again. The
    // entity list is held until this is older than 1.5 s, so a lost read cannot blank the ESP.
    double m_unresolvedSince = -1.0;

    // Occluder cache. The accepted list stays live for the whole rebuild, so visibility never
    // flickers while a rescan is in progress. The coarse grid is rebuilt with the list and is what
    // keeps a line-of-sight test from walking every part in a 40k-part map.
    std::vector<Occluder> m_occluders;
    std::vector<Occluder> m_scanOccluders;
    std::vector<uintptr_t> m_occluderPrimitives;
    std::size_t m_occluderIndex = 0;
    bool m_occluderScanActive = false;
    bool m_occludersReady = false;
    double m_lastOccluderFinish = -1.0;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_occluderGrid;
    std::vector<std::uint32_t> m_occluderAlways;  // parts too large to bucket
    mutable std::vector<std::uint32_t> m_occluderVisited;
    mutable std::uint32_t m_occluderStamp = 0;
    double m_lastVisibility = -1.0;
    uintptr_t m_lighting = 0;
    uintptr_t m_mouseService = 0;
    uintptr_t m_terrain = 0;
    int m_primitiveCount = 0;
    int m_modelCount = 0;
    std::string m_scanNote;

    bool m_demandEntities = true;
    bool m_demandBones = true;
    bool m_demandVisibility = true;
    bool m_demandPartBoxes = false;

    bool SegmentClear(const Vec3& from, const Vec3& to, uintptr_t skipModel) const;

public:
    // Additive helper for the hitbox/noclip paths: the primitive addresses of one character.
    std::vector<uintptr_t> CharacterPrimitives(const Entity& entity) const;
};
