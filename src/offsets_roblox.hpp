#pragma once

#include <cstdint>
#include <string>

// Field offsets and static RVAs for one exact Roblox client build.
// Source : Spectral Offsets, Offsets.hpp dumped from version-70bb79661b974de9
// Dumper : RbxDumperV2 2.2.5-spectral.3, dumped 20:19 08/12/2026 (GMT), 396 offsets
// Any other client build invalidates every value below; the loader refuses to
// write unless the running image path carries this build id (or the user
// explicitly overrides it in the ini).
//
// The values are mutable on purpose: when `offsets.live.ini` (written by
// `rbxdump`) names the build that is actually running, LiveOffsets overwrites
// them in place at startup, and kActiveBuild becomes that build. Nothing is
// written before that comparison, so a stale or foreign table cannot be used
// by accident.
namespace RbxOffsets {

// The build the compiled-in values were dumped from.
inline constexpr char kBuild[] = "version-70bb79661b974de9";

// The build the values currently in the variables below describe, and where
// they came from: "compiled" until an offsets.live.ini for the running client
// is loaded.
inline std::string kActiveBuild = kBuild;
inline std::string kTableSource = "compiled";

// Static pointers, module-relative. Read one pointer-sized value at moduleBase + offset.
inline uintptr_t FakeDataModelPointer = 0x9B1EF88;  // FakeDataModel::Pointer
inline uintptr_t VisualEnginePointer = 0x8D17838;   // VisualEngine::Pointer
inline uintptr_t TaskSchedulerPointer = 0x9AAE938;  // TaskScheduler::Pointer (not used yet)

// Chain: *(module + FakeDataModelPointer) is the fake DataModel object;
//        the real DataModel pointer sits at +RealDataModel.
// NOTE (measured 2026-12-05): the static FakeDataModel pointer tracks the LuaApp
// (home screen) DataModel even while a place is loaded. The VisualEngine chain below
// resolves the actual place DataModel, so it is tried first.
inline uintptr_t FakeDataModelRealDataModel = 0x1F8;
inline uintptr_t VisualEngineFakeDataModel = 0xAF0;
inline uintptr_t DataModelWorkspace = 0x168;
inline uintptr_t DataModelScriptContext = 0x440;
// DataModel identity fields. Source: Skid-Hub dump for version-0.751.0.7511594 (roblox_offsets.txt,
// 2026-12-18). Each was read on the live client version-c1f9d027352b4852 (pid 26484,
// 2026-12-19, _probe/probe_fields.py, keep in _probe/probe_fields_out.txt):
//   CreatorId 34901800, GameId 9271746647, PlaceId 123974602339071, PlaceVersion 1241
inline uintptr_t DataModelCreatorId = 0x198;   // int64
inline uintptr_t DataModelGameId = 0x1A0;      // int64
inline uintptr_t DataModelPlaceId = 0x1A8;     // int64
inline uintptr_t DataModelPlaceVersion = 0x1C4;  // int32

inline uintptr_t WorkspaceCurrentCamera = 0x4B0;

inline uintptr_t CameraSubject = 0xB0;
// CameraType: 0=Eye..6=Scriptable, 7=Orbital. Read live as 6 on 70bb79; the aim code still saves
// and restores it instead of assuming, since a game can drive a Custom camera.
inline uintptr_t CameraType = 0x120;
inline uintptr_t CameraFieldOfView = 0x128;

// Reflection. Probed live on this build 2026-12-06 with `rbxscan props`:
//   instance +0x18        -> ClassDescriptor (module-resident static, e.g. 0x7FF7013A5110 for Workspace)
//   descriptor +0x08      -> pointer to the class name as a std::string object
//   descriptor +0x1B8     -> base ClassDescriptor (Workspace -> WorldRoot -> Model -> PVInstance ->
//                           Instance -> Object -> <<<ROOT>>>)
// The descriptor also carries an alphabetically sorted property-name container at +0x40
// ({T* data; u32 size; u32 cap}, 16-byte entries -> PropertyDescriptor). That container gives
// property NAMES only: the u32 fields I could probe (+0x18 flags, +0x1C property id, +0x28 owner
// name, +0x30 owner class, +0x38/+0x40 flags) do not include the instance memory offset, so
// reflection is used here to verify classes, not to resolve field offsets.
inline uintptr_t InstanceClassDescriptor = 0x18;
inline uintptr_t ClassDescriptorName = 0x08;
inline uintptr_t ClassDescriptorBase = 0x1B8;
inline uintptr_t ClassDescriptorPropertyList = 0x40;
inline uintptr_t ClassDescriptorPropertyCount = 0x08;

// Instance
inline uintptr_t InstanceNameContainer = 0x68;
inline uintptr_t InstanceParent = 0x60;
// Children: `instance + 0x70` holds a POINTER to a shared_ptr vector block
// {begin, end, capacity}; each element is 16 bytes {Instance* object, control_block*}.
// The earlier probe read 0x70 as the vector itself and concluded it was a property table;
// the extra indirection is what makes it a child list. Validated at runtime: the Players
// service must yield Player-class children before this path is trusted.
inline uintptr_t InstanceChildrenStart = 0x70;
inline uintptr_t ChildSlotStride = 0x10;
inline uintptr_t ChildSlotObject = 0x00;
inline uintptr_t StdStringSize = 0x10;
inline uintptr_t StdStringCapacity = 0x18;

// Humanoid
inline uintptr_t HumanoidHealth = 0x184;
inline uintptr_t HumanoidMaxHealth = 0x1A0;
inline uintptr_t HumanoidWalkSpeed = 0x1C8;
inline uintptr_t HumanoidJumpPower = 0x19C;
inline uintptr_t HumanoidPlatformStand = 0x1D5;
// Verified 2026-12-05: with PlatformStand alone the solver clamps vertical velocity while
// the humanoid is grounded. Clearing EvaluateStateMachine lets AssemblyLinearVelocity move
// the character on all three axes.
inline uintptr_t HumanoidEvaluateStateMachine = 0x1D1;
inline uintptr_t HumanoidRootPart = 0x460;
// Measured in-game 2026-12-06: writing Walkspeed alone gets the client kicked; writing
// WalkspeedCheck in lockstep with it does not. It is now written together with Walkspeed.
inline uintptr_t HumanoidWalkSpeedCheck = 0x39C;
// Source: Skid-Hub dump for 0.751.0.7511594 (2026-12-18); all read live on 2026-12-19
// (version-c1f9d027352b4852): HipHeight 2.0, JumpHeight 7.2, UseJumpPower 1, Jump 0,
// JumpPower 50, WalkDirection (0,0,0), TargetPoint (0,0,0).
inline uintptr_t HumanoidHipHeight = 0x188;      // float, studs the root floats above the ground when standing
inline uintptr_t HumanoidJumpHeight = 0x198;    // float, studs (used when UseJumpPower is false)
inline uintptr_t HumanoidUseJumpPower = 0x1D9;  // bool byte
inline uintptr_t HumanoidJump = 0x1D4;          // bool byte: jump request; the client clears it after a jump
inline uintptr_t HumanoidWalkDirection = 0x14C; // Vector3, signed wish vector (MoveDirection is +0x134)
inline uintptr_t HumanoidTargetPoint = 0x140;   // Vector3, world point the humanoid walks toward
// World-space direction the player is asking for, computed by the engine from input + camera.
// This is the only camera-relative source available on this build: Camera.Position and
// Camera.Rotation are dumped as 0x0 (unresolved), so the camera CFrame is NOT at camera+0.
inline uintptr_t HumanoidMoveDirection = 0x134;

// ---- ESP / aimbot ----------------------------------------------------------
// All measured on this build, live, 2026-12-06 (tools/live_probe.py). The view matrix is
// verified numerically as well: its translation terms reproduce Camera+0x1A0 exactly
// (m3 = -m0*cameraX, m7 = -m5*cameraY, m15 = cameraZ), and projecting every live primitive
// through it puts all of them inside the viewport.
inline uintptr_t VisualEngineViewMatrix = 0x1B0;  // float[16], see Game::WorldToScreen
inline uintptr_t VisualEngineDimensions = 0xB10;  // float[4] = (width, height, _, _)

// Camera world position: the translation half of the CFrame that starts at CameraRotation
// (0xC0 + 9 floats = 0xE4), which is what the Spectral dump calls Camera.Position. It also
// reproduces the view-matrix translation, so the two can be cross-checked; Game::RefreshView
// prefers the matrix-derived eye when they disagree, so a wrong value here cannot skew ESP
// distances or the line-of-sight test.
inline uintptr_t CameraPosition = 0xE4;

// Camera CFrame rotation, row-major 3x3 (9 floats). The third row is the look vector:
// look = (rotation[2], rotation[5], rotation[8]). The translation follows 0x24 bytes later on
// builds where it is resolved (CameraPosition = CameraRotation + 0x24), and a duplicate copy of
// the whole CFrame sits at CameraRotation + 0xB0. Memory aim writes this block.
inline uintptr_t CameraRotation = 0xC0;

// Workspace -> World -> vector<Primitive*> {begin, end, capacity}. Iterated for ESP: every
// physical part in the scene appears here with its position, size and owning BasePart.
inline uintptr_t WorkspaceWorld = 0x410;
inline uintptr_t WorldPrimitives = 0x320;
inline uintptr_t PrimitiveSize = 0x1C4;
inline uintptr_t PrimitiveOwner = 0x220;

// DataModel -> ServiceProvider service list: vector of 16-byte entries {Instance*, node*}.
// Element stride is 16, not 8. Used to locate the Players service by class name.
inline uintptr_t DataModelServiceList = 0x98;
inline uintptr_t ServiceEntryStride = 0x10;
inline uintptr_t PlayersLocalPlayer = 0x118;
inline uintptr_t PlayerModelInstance = 0x2D0;
inline uintptr_t PlayerTeam = 0x310;
// Source: Skid-Hub dump 0.751.0.7511594; read live 2026-12-19: TeamColor 1 (BrickColor id),
// CameraFieldOfView 70.0. Team (0x310) read 0 in that game, i.e. no Team assigned - not a wrong
// offset. TeamColor is the BrickColor identity of the player's team and is never 0.
inline uintptr_t PlayerTeamColor = 0x3EC;           // int32 BrickColor id
inline uintptr_t PlayerCameraFieldOfView = 0x39C;   // float, degrees
// WorldRoot.GravityDirection (Workspace inherits WorldRoot). Live: (0, -1, 0).
inline uintptr_t WorkspaceGravityDirection = 0x3A0;

// BodyColors (a child of the local character Model): the avatar's six body-part colours.
// Layout read on version-c1f9d027352b4852 (2026-12-19, tools/probe_bodycolors.py): the instance
// carries six 16-byte records starting at +0xA8, each { uint32 brickColorId; Color3 rgb (3
// floats 0..1) }. All six read as BrickColor id 24 "Bright yellow" (0.9608, 0.8039, 0.1882) on
// that avatar, so record order could not be told apart there; the mapping to body parts below
// follows the BodyColors property order (Head, Torso, LeftArm, RightArm, LeftLeg, RightLeg) and
// is therefore ASSUMED until probed on an avatar with differing part colours.
inline uintptr_t BodyColorsFirstColor = 0xA8;
inline uintptr_t BodyColorRecordStride = 0x10;

// MouseService: the client's own pointer holder for the mouse. `MousePosition` is a Vector2
// (float x, float y) in viewport pixels, the value the client turns into Mouse.Hit and into a
// viewport ray when a tool fires. Writing it redirects a shot without touching the camera, which
// is the only way an external can aim without the view moving. Read straight from the Spectral
// dump for version-70bb79661b974de9; the object is found as a DataModel child by class name.
inline uintptr_t MouseServiceMousePosition = 0xBC;
// Published externals write the cursor at `InputObject + MousePosition`, not at service + 0xBC, and
// read the pointer from InputObject (0xE8) with 0xF8 as the secondary slot. That matches what this
// client shows: service + 0xBC reads (0, 0) while the cursor is over the viewport. Both offsets are
// from the Spectral dump for version-70bb79661b974de9.
//
// MEASURED 2026-12-15 with rbxdump on version-70bb79661b974de9:
//   service + 0xBC      reads (0, 0)
//   service + 0xE8      -> object of class InputObject (verified)
//   InputObject + 0xBC  reads a viewport-sized float pair (799, 904 and 1904, 132 on two probes;
//                       the client only refreshes it while its window receives input)
//   service + 0xF8      reads 0x3F800000, the float 1.0 - NOT a pointer on this build. It is kept
//                       as the published secondary slot, but only 0xE8 is ever used.
inline uintptr_t MouseServiceInputObject = 0xE8;
inline uintptr_t MouseServiceInputObject2 = 0xF8;
// Camera.Viewport: the shot point, a packed int16 pair {x, y}.
//
// This is the field the external silent aims that work write ("spoof the crosshair"): Foulz C#,
// Nexus and PSG all write `Camera + Viewport` with
//     x = (short)((dims.x - targetScreenX) * 2)
//     y = (short)((dims.y - targetScreenY) * 2)
// and restore `(dims.x, dims.y)` while nothing is spoofed. Read backwards that means the client
// keeps `(2W - 2*cursorX, 2H - 2*cursorY)` there, i.e. exactly (W, H) with the cursor centred.
//
// MEASURED on version-70bb79661b974de9 (2026-12-13, tools/viewport_static.py): +0x284 reads
// 1920, 1080 on a 1920x1080 client, which is that identity. The 0x2AC in the UnknownCheats post is
// the previous build: on this one +0x2AC reads 0, and Camera.Viewport is at +0x284 where the
// Spectral dump also places it.
inline uintptr_t CameraViewport = 0x284;      // packed int16 pair, unsigned in range [0, 2W]
inline uintptr_t CameraViewportSize = 0x2C4;  // float Vector2 (W, H), the pair's own coordinate space

// BasePart -> Primitive
inline uintptr_t BasePartPrimitive = 0x178;
// BasePart.Transparency (float, 0 opaque .. 1 invisible). From the Spectral dump for
// version-70bb79661b974de9 (BasePart.Transparency = 0x118). Used only by the line-of-sight
// test: a transparent part (glass, force fields) does not count as an occluder.
inline uintptr_t BasePartTransparency = 0x118;
// BasePart.LocalTransparencyModifier (float): per-client transparency added on top of Transparency
// (used by the engine to hide the local avatar in first person). Source: Skid-Hub dump
// 0.751.0.7511594, not yet checked live.
inline uintptr_t BasePartLocalTransparency = 0xF0;
// Physics assembly id: parts of one character share it, accessories and tools do not.
inline uintptr_t PrimitiveAssembly = 0x48;
inline uintptr_t PrimitivePosition = 0xD4;
// Row-major 3x3, 3-float stride (verified by dumping a live primitive: the rows came back
// orthonormal). Not a CFrame: there is no translation column here.
inline uintptr_t PrimitiveRotation = 0xB0;
inline uintptr_t PrimitiveVelocity = 0xE0;
inline uintptr_t PrimitiveAngularVelocity = 0xEC;

// Primitive.Flags is a byte; the bits come straight from the Spectral dump for
// version-70bb79661b974de9 (PrimitiveFlags: Anchored 0x2, CanCollide 0x8, CanTouch 0x10,
// CanQuery 0x20). Two features use it, both client-side:
//   noclip    clears CanCollide on the local character's own primitives
//   wall bang clears CanQuery on the world parts the client's own raycasts would stop at
// A server that re-simulates collision or re-raycasts still sees the walls, so both only work
// in games whose hit/collision logic runs on the client.
inline uintptr_t PrimitiveFlags = 0x1BE;
inline unsigned char PrimitiveFlagCanCollide = 0x08;
inline unsigned char PrimitiveFlagCanQuery = 0x20;

// Lighting service (namespace Lighting in the same dump). Colors are Color3 = three floats.
inline uintptr_t LightingClockTime = 0xB0;          // float, 0..24
inline uintptr_t LightingAmbient = 0xB8;            // Color3
inline uintptr_t LightingOutdoorAmbient = 0xE8;     // Color3
inline uintptr_t LightingBrightness = 0x104;        // float
inline uintptr_t LightingExposureCompensation = 0x110;  // float
inline uintptr_t LightingFogStart = 0x11C;          // float, studs
inline uintptr_t LightingFogEnd = 0x118;            // float, studs
inline uintptr_t LightingFogColor = 0xDC;           // Color3

}  // namespace RbxOffsets
