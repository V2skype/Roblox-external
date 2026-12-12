# Port contract — roblox-external

Read this before touching any file. It is the contract every agent works under so that twenty
parallel edits never collide and the tree still compiles.

## Project

`C:\Users\janos\OneDrive\Dokumente\Default Project\roblox-external`

C++20, MSVC x64, CMake, ImGui (D3D11) overlay. Sources are flat in `src\`. The project already
builds; `cmake --build build --config Release` was last run clean on 2026-12-10.

## Hard rules

1. **Only write the two files assigned to you** in your task. Never edit `app.cpp`, `app.hpp`,
   `config.cpp`, `config.hpp`, `CMakeLists.txt`, `game.*`, `target.*`, `overlay.*`, `esp.*`,
   `aim.*`, `movement.*`, `friends.*` or any other agent's files. If you believe a shared file must
   change, say so in your final message instead of editing it.
2. **Do not build.** The build directory is shared; parallel MSBuild runs corrupt it. Write code
   that compiles by inspection and let the integrator build once at the end.
3. **No new dependencies.** Windows SDK, `windows.h`, `mmsystem.h`/`winmm`, D3D11, and ImGui
   (`imgui.h`, `ImDrawList`) are available. Nothing else.
4. **No threads, no global instances.** The app runs one frame loop; modules are members of `App`
   and are ticked from it. File-local `static` helpers are fine, `static` state that outlives the
   module is not.
5. **No invented game data.** No made-up offsets, field layouts, vtable indices or enums. Only use
   fields that exist in `game.hpp` / `offsets_roblox.hpp`, or constants you define yourself with a
   comment saying they are heuristics (e.g. a pixel threshold).
6. **Revalidate before acting.** Every tick re-checks: game resolved, target alive, target not
   local, focus/window where input is produced, and any numeric you read is finite and in range.
7. 4-space indent, `#pragma once`, explicit standard includes, comments only for constraints the
   code cannot show. Name things after the game concept (`Entity`, `targetPart`, `hitPoints`), not
   after addresses.

## Module interface

Logic modules are default-constructible classes ticked from the app loop:

```cpp
class Thing {
public:
    void Tick(Game& game, const Config& config, HWND window, bool running, double now);
};
```

Draw-only modules are free functions over the ImGui background draw list:

```cpp
void DrawThing(ImDrawList* draw, const Game& game, const Config& config,
               float width, float height);
```

`width`/`height` are the Roblox client area in pixels and are the same space the engine view matrix
projects into. Keep any extra state in class members, not in statics.

## What the engine layer gives you

`Game&` exposes:

- `const GameStatus& Status()` — `resolved`, `buildMatches`, `cameraPosition`, `viewMatrix[16]`,
  `viewUsable`, `localTeam`/`localTeamKnown`, `walkSpeed`, `health`, `subjectIsHumanoid`, `failReason`.
- `const std::vector<Entity>& Entities()` — the tracked characters.
- `bool WorldToScreen(const Vec3& world, float width, float height, float& x, float& y) const`.
- `bool CanRead()`, `bool CanWrite()`, `Read<T>(addr, out)`, `Write<T>(addr, val)`,
  `ReadVec3`, `WriteVec3`, `WriteFloat`, `WriteByte`.

`Entity` fields: `model`, `player`, `humanoid`, `rootPart`, `rootPrimitive`, `name`, `team`,
`teamKnown`, `isLocal`, `valid`, `health`, `maxHealth`, `center`, `halfExtent`, `centerOffset`,
`rootPosition`, `bones` (`std::vector<Bone>{name, primitive, position}`).

`Vec3` is `{float x, y, z}` with `+`, `-`, `*` operators. **Y is up.** Units are studs.

## Known limits (do not design around them)

- The camera's own rotation is **not** readable on this build (`Camera.Position`/`Rotation` are
  `0x0` in the dump). Only `VisualEngine` view matrix + `cameraPosition` are trustworthy. Anything
  that needs the camera CFrame (freecam, camera-based silent aim) is out of scope; say so.
- Bones exist only when the Players-service path resolved; on the primitive fallback
  `entity.bones` is empty and you must fall back to `center` / `halfExtent`.
- Writes need an elevated process; assume `game.CanWrite()` can be false and gate on it.
- No raycast into the map exists. Anything calling itself a wall check would be a guess; do not
  fake it.

## Config

All settings live in `struct Config` (`src\config.hpp`) and persist to `roblox_external.ini`.
Your slice's fields are listed in your task and already exist. Do not add fields.

## Friends

`Friends` (`friends.hpp`) is a shared, app-owned name list: `IsFriend(name)`, `Add`, `Remove`,
`Toggle`, `Names()`. Draw modules receive `const Friends*` when your task says so (may be null).

## Deliverable

Both files written in full, no stubs, no TODOs, every branch handled. In your final message list:
files written, the behaviour you implemented, and anything you deliberately left out and why.
