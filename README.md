# Mocha

External overlay for the Roblox Windows client with movement, ESP and aimbot. C++20, MSVC, x64,
Direct3D 11 + Dear ImGui.

## Features

- Attaches to `RobloxPlayerBeta.exe`, tracks the client area, draws a per-pixel transparent,
  click-through overlay that never steals keyboard focus from the game.
- Resolves the live game chain through the external offsets:
  `module + FakeDataModelPointer -> FakeDataModel -> RealDataModel -> Workspace ->
  CurrentCamera -> CameraSubject -> Humanoid`, plus the `Players` service ->
  `LocalPlayer` / `Player.Team` through the instance child list.
- **Speed**: writes `Humanoid.Walkspeed` (float) while enabled, alongside `Humanoid.WalkspeedCheck`
  (`0x39C`). The lockstep write is not optional on this build: a Walkspeed change on its own gets
  the client kicked, a paired one does not (measured 2026-12-06). Restores the original value when
  disabled or on exit.
- **Fly**: sets `Humanoid.PlatformStand` and clears `Humanoid.EvaluateStateMachine`, then writes
  `Primitive.AssemblyLinearVelocity` each frame from WASD / Space / Ctrl. Horizontal steering
  comes from `Humanoid.MoveDirection` (`0x134`), the engine's world-space wish direction, so W
  always means "where I am looking" regardless of where the body happens to face. See
  "Fly steering" below.
- **Reflection gate**: every instance is identified through the engine's own `ClassDescriptor`
  (`instance+0x18 -> ClassDescriptor`, name at `+0x08`, base class at `+0x1B8`). Workspace is
  accepted by class rather than by its name, and a `CameraSubject` whose class is not `Humanoid`
  (a Seat, a VehicleSeat, anything else) blocks every write — the Humanoid field offsets are never
  applied to a foreign object. See "Reflection" below.
- **ESP**: boxes, names, health bars, distance and skeletons for every character in the world,
  drawn from the engine's own render matrix. Characters come from the `Players` service when the
  instance child layout validates (`instance+0x70` child block, `Player` class check), with the
  `World.Primitives` parent-model grouping as the fallback; both measure a world AABB across the
  character's parts, so boxes fit R6, R15 and scaled avatars. Skeletons link the per-part bones
  (`Head`..`Foot`, R15 and R6 names) through `WorldToScreen`, refreshed every frame. Tracers draw
  a line from the bottom centre of the screen to the head (off by default), box fill is a
  translucent wash inside the measured box (off by default), and a head dot marks the projected
  head bone, falling back to the top of the box when the bone is missing (on by default).
- **Team check** (off by default): same rule as externalskid — the local player's `Player.Team`
  (`0x300`) is compared with each other player's, and only filtered when the game actually shows
  more than one team. Single-team games keep drawing everyone.
- **Aimbot**: hold-to-aim, picks the entity closest to the cursor inside a pixel FOV radius and
  steps the real cursor towards the aim point with smoothing. The aim point is the head by default;
  `aim_target_part=1` moves it to the torso (box centre). The FOV circle toggle draws the real
  pixel FOV radius around the cursor, so the radius the aimbot actually searches is visible instead
  of a menu number. Focus, hold key and target validity are rechecked every tick; no input is ever
  left held.
- **Aimbot extras**: ease styles 1..10 (linear, quad, sine, cubic, smoothstep, smootherstep, back,
  exponential, quart, in-out quad), velocity prediction (`aim_prediction`, percent of the target's
  root displacement, derived in-process — no engine velocity field is used), sticky target, teammate
  and minimum-health filters, cursor humanisation in pixels, and nine aim parts (head, torso, root,
  both arms, both legs, head-or-torso). The prediction constant is uncalibrated; tune it in game.
- **Triggerbot**: hold-to-arm, fires one left-button down/up pair when a chosen body part sits inside
  a pixel radius of the cursor, with delay, cooldown, range, teammate filter and a knock check that
  reads `Humanoid.PlatformStand` (`0x1D5`). Never leaves the button down: both events go in one
  `SendInput` array. It clicks whatever is under the cursor, so keep its key off your fire button.
- **ESP extras**: numeric health text, hostile/friendly team colours, offscreen direction arrows and
  a corner-bracket box style, plus a fill-opacity control instead of a fixed alpha.
- **Radar**: top-down plot of tracked characters, bottom-left, with range rings, friend/hostile/dead
  states and optional rotation to the camera yaw taken from the view matrix.
- **Feedback**: hit markers with floating damage numbers at the cursor, a toast feed (hit / kill /
  info), hit and kill sounds (built-in synthesised click when no WAV path is set; the device volume
  is only raised while a custom file plays, and restored after), and an optional performance panel.
- **Players tab**: sortable character list with health bars, distance, team and a friend star. The
  friend list persists in `friends.ini` and is honoured by aim, triggerbot, ESP colours and the radar.
- **Waypoints**: saved world markers in `waypoints.ini`, drawn with name and distance; no teleport,
  because a teleport needs a CFrame write this build does not expose.
- **Overlay dressing**: custom crosshair, top-left watermark with live FPS and chain state,
  performance panel with a frame-time sparkline and 1 % low, and an autoclicker (1..25 cps, only
  while the game window is foreground, never leaves the button down).
- **Rebindable keys**: every key row in the menu is a capture chip — click it and press the key;
  Esc cancels and hotkey handling is suspended while a capture is armed.
- **Jump power** (off by default): writes `Humanoid.JumpPower` (`0x19C`). This build has no
  `JumpPowerCheck` field (walkspeed's lockstep partner is at `0x39C`, jump has none), so the write is
  unverified in game and may be kicked; it restores the original value on disable and on exit.
- **Status panel**: process, build id, read/write handle result, DataModel/Workspace, class names  from reflection, humanoid address, live walkspeed and health, fly readiness, FPS, projection and
  world-scan state.
- **Latched toggles**: the enable switches keep their state even while the game chain is unresolved,
  so a toggle flipped before the client is in a game is not silently dropped. A warning explains
  that reads stay idle until the process handle and the build check pass; nothing is written while
  they do not. Getting that handle in the first place needs the overlay to run as administrator —
  launched unelevated it keeps polling and reports the denied handle.
- The overlay closes itself within about two seconds after the Roblox client exits, provided it was
  attached; there is no orphaned click-through window left over the desktop.
- Diagnostics dump, ini config, hotkeys (Page Down menu, F2 speed, F3 fly, F4 ESP by default;
  aim is hold Right Mouse). The Settings tab carries an Unload button that saves the ini, restores
  movement to its pre-overlay state and tears the overlay down.
- Volt-style menu: 40 px title band, left rail (Movement / ESP / Aimbot / Visuals / Players / Status /
  Settings), inset panels, pill toggles and thin slider rows. Palette and widget metrics are taken
  from the Volt editor (`Bg.Base #171717`, `Bg.Editor #131313`, `Border #252525`, `Toggle.On #3A3A3A`).
  The menu sizes itself to the tracked client area, so it cannot spill past the game window.

## Offsets

All offsets are for exactly one client build:

```
version-a6be0dc9d0dd480e
source: https://offsets.imtheo.lol/version-a6be0dc9d0dd480e/offsets.json
dumper: RbxDumperV2 2.2.5, dumped 19:53 01/12/2026 (GMT)
```

They live in `src/offsets_roblox.hpp` with the provenance comment. The running client's image
path is checked against `RbxOffsets::kActiveBuild`; writes stay disabled on any other build unless
`allow_other_build=1` is set in the ini. Every hop is validated before use (canonical pointer,
readable memory, instance name matches "Workspace", walkspeed is a finite plausible float).

### Keeping up with a client update

The table is not frozen into the binary any more. A table for a newer client can be loaded at
startup from `offsets.live.ini` next to the exe, and there are two ways to get that file:

- **A dump for the new build** — write `build=version-...` and the values into
  `offsets.live.ini`. The repo ships one for `version-70bb79661b974de9`, transcribed from a
  Spectral Offsets dump (see `docs/port/build-70bb79.md` for field-by-field comparison and the one
  value that disagrees).
- **`rbxdump.exe`** (`tools/rbxdump.cpp`) — with the game running, it attaches read-only, finds
  the VisualEngine by scanning the module's writable sections for the object holding a 4×4 view
  matrix, walks the VisualEngine → DataModel holder → DataModel → Workspace → Camera → Players →
  MouseService → Humanoid chain by class name, verifies every value by reading it back, prints
  each with a state (`verified` / `rediscovered` / `compiled` / `missing`) and writes
  `offsets.live.ini` plus `offsets.dumped.hpp`. It also checks the silent-aim fields: the camera
  CFrame, `CameraType`, the packed viewport point against the camera's own viewport size, the
  `MouseService` → `InputObject` pointer and the cursor pair (compared with the real cursor while
  Roblox is the foreground window). `--check-ini` parses and prints a table without touching a
  process.

The loader (`src/live_offsets.cpp`) applies the file only when its `build=` equals the attached
client's build id, range-checks every key, and rejects the whole file if any line is bad, so two
layouts can never be mixed. The STATUS tab shows the active table and its source.

If the dump is for the wrong build or a field disagrees, the chain check fails visibly in the
STATUS tab instead of writing into the wrong field.

## Fly steering

This build does not expose a usable camera basis externally: `Camera.Position` and
`Camera.Rotation` are both dumped as `0x0`, and reading 12 floats at `camera+0` returns the
instance header (vtable, self pointer, ClassDescriptor), not a CFrame. Using the character's own
facing instead is wrong for steering — under `PlatformStand` the body keeps its last heading, so
W moves along the old body axis, which is what "W only moves me sideways" looked like.

The `version-70bb79661b974de9` dump does resolve them (`Camera.Rotation 0xC0`,
`Camera.Position 0xE4`); that is untested here and is the first thing to try if freecam or
camera-relative aiming is wanted later. It is not needed for the current steering path.

So horizontal steering reads `Humanoid.MoveDirection` (`0x134`): three floats, world space, set by
the engine from WASD plus the camera. That is the only source that matches what the player is
actually asking for. Limits:

- It is zero while no movement key is held, which is handled (vertical-only flight still works).
- Whether the engine keeps updating it while `EvaluateStateMachine` is cleared is **not verified**;
  if it stops, the overlay falls back to the character-facing basis and the Movement tab's
  `Steering` row says `character facing (no move input yet)` instead of
  `Humanoid.MoveDirection (camera-relative)`.

## ESP and aimbot

Everything below was measured on a live `version-a6be0dc9d0dd480e` client on 2026-12-06
(`tools/live_probe.py`, `python tools/live_probe.py <pid> children|vm`).

**Projection.** `VisualEngine + 0x1B0` is a `float[16]` uploaded by the renderer each frame. Its
fourth column is the camera forward axis, and its translation terms equal the camera position at
`Camera + 0x1A0` exactly (`m3 = -m0*camX`, `m7 = -m5*camY`, `m15 = camZ`). The stored `w` row is
the *negated* forward distance, so:

```
depth  = -( m12*x + m13*y + m14*z + m15 )      // positive in front
ndc.x  =  ( m0*x + m1*y + m2*z + m3 ) / depth
ndc.y  =  ( m4*x + m5*y + m6*z + m7 ) / depth
screen = ( (ndc.x*0.5+0.5)*width, (0.5-ndc.y*0.5)*height )
```

That is not a guess: projecting all 18 primitives of the live Home screen through it put all 18
inside the viewport, clustered at the avatar preview, while the un-negated form put all 18 behind
the camera. The matrix is re-validated every frame (finite, unit forward column, sane vertical
scale `1/tan(fov/2)`) and ESP/aimbot stay off if it fails.

**Entity list.** Instance children are *not* used: the dumped `Instance.ChildrenStart` (0x70) is a
property table on this build, and the only real child list found is `ServiceProvider`'s service
vector at `DataModel + 0x98` (16-byte entries, `{Instance*, node*}`), which yields services but not
players. So instead:

```
Workspace + 0x408        -> World
World  + 0x298           -> vector<Primitive*> {begin, end, cap}
Primitive + 0xD4         -> position      (Vec3)
Primitive + 0x1C4        -> size          (Vec3)
Primitive + 0xB0         -> rotation      (3x3, row-major)
Primitive + 0x220        -> owning BasePart
BasePart  + 0x60         -> parent Model
```

The scan reads each primitive record once, groups the parts by parent pointer, and keeps models
with 4+ parts. Models that turn out to own a `Humanoid` become entities; the Humanoid is located by
walking the model's first `0x400` bytes for a pointer whose class descriptor says `Humanoid`, which
is the same offset-agnostic trick already used for the root part. Cost is two reads per primitive,
chunked at 1500 primitives per frame, so a 20k-part map never stalls the overlay. Between scans
only the root primitive's position and the Humanoid's health are re-read, and the box follows from
the offset measured at scan time.

**Aimbot.** External, so it can only move the real cursor: relative `SendInput` moves, scaled by
`1/smoothing` and clamped to 90 px per tick. Gated on the client being foreground, the hold key
down, the menu closed, a matching build, and a target whose projected aim point is inside the FOV
radius and closer than the distance limit. The aim point is the upper part of the measured box
(`center.y + 0.72 * halfHeight`), which is head height for a standing character; `aim_target_part=1`
uses the box centre (torso) instead. The FOV circle, when enabled, is drawn at the same pixel radius
the target search uses, so the overlay and the aimbot always agree on it.

## Interface

Macho-style menu, after Macho's own layout (`MachoMenuTabbedWindow`): a solid accent strip along
the top (10 px in their example, purple `RGB(137, 52, 235)` here), a 158 px tab rail down the left
with the three sections, and inset panels on the right with `SectionsPadding` spacing. Tabs:

- **Movement** — SPEED / FLY / GATES panels, sliders, key bindings shown as chips.
- **ESP** — toggles for boxes / names / health / distance / skeleton / team check / tracers / box
  fill / head dot, draw distance, plus a WORLD SCAN panel (view matrix state, primitive count,
  candidate models, tracked characters, scan state).
- **Aimbot** — enable, hold key, FOV radius, FOV circle, aim target (head / torso), smoothing, max
  distance, and the live state string (`disabled`, `game not focused`, `no target in fov`,
  `engaging`, ...).
- **Status** — CLIENT / GAME CHAIN / CHARACTER:
  build, handles, DataModel, class names from reflection, humanoid address, walkspeed, health.
- **Settings** — menu key, click-through, UI scale, bind list, diagnostics dump, Unload.

The rail footer shows handle read/write and chain state at all times.

## Reflection

The Ray Matrix payload analysed in `docs/REA_MATRIX.md` carries no offsets at all: it works from
`(ClassName, PropertyName)` pairs through the engine's reflection. That idea is worth having, so
the parts of it that could be verified on a live client are in here now.

Probed live on `version-a6be0dc9d0dd480e` (2026-12-06, `rbxscan class` / `rbxscan props`):

```
instance + 0x18   -> ClassDescriptor (module-resident static)
descriptor + 0x08 -> pointer to the class name (std::string object)
descriptor + 0x1B8-> base ClassDescriptor
descriptor + 0x40 -> property-name container { T* data; u32 size; u32 cap },
                     16-byte entries pointing at PropertyDescriptor records
```

Measured chains:

```
Workspace  -> WorldRoot -> Model -> PVInstance -> Instance -> Object -> <<<ROOT>>>
DataModel  -> ServiceProvider -> Instance -> Object -> <<<ROOT>>>
Camera     -> PVInstance -> Instance -> Object -> <<<ROOT>>>
```

What that buys, and what it does not:

- Used: class identity for validation. `Workspace` is accepted when its class says `Workspace`,
  the subject must be class `Humanoid` before speed/fly can touch it, and the panel shows the
  classes so a stale offset table reads as "class mismatch" instead of silent corruption.
- **Not** used: name-to-offset resolution. The property descriptor records expose the property
  name, an id (`+0x1C`, e.g. `0x946` for `Workspace.CurrentCamera`), the declaring type name
  (`+0x28`) and the owner class (`+0x30`), but none of the u32 fields I probed on this build hold
  the instance memory offset. `0x4A8` for `CurrentCamera` appears nowhere in its record. So the
  offsets in `offsets_roblox.hpp` still come from the dumper, and a client update still means a
  fresh `offsets.json`. If you want to finish that path, the missing piece is where
  `ClassDescriptor` keeps `PropertyDescriptor -> offset`; the setter/getter functions in `.text`
  reference the offset as an immediate (`add rcx, 4A8h`), which is the shortest route to it.

## Verified on this machine

- Built 2026-12-05/06 with MSVC 19.44.35230, Windows SDK 10.0.22621, CMake 4.4.4.
  Current binary: `build/Release/roblox_external.exe`, 528,384 bytes (2026-12-06 16:15).
- Live client `version-a6be0dc9d0dd480e` (pid 16824): read handle granted, write handle
  granted, build id matched, `DataModel` resolved and `Workspace` name validated.
- 2026-12-06, same build (pid 1836): `rbxscan class` returned `[Workspace]`, `[DataModel]` and
  `[Camera]` with the base chains above, and the overlay panel rendered the new Reflection /
  Camera class rows (`menu_reflection.png`). Humanoid class checking is the same code path but
  was not exercised in-game; at the time the client sat on the Home screen.
- Not yet exercised against a spawned character: at test time the client sat at the Home screen,
  so `CameraSubject` was null and the humanoid row correctly reported "no local character".
  The speed and fly paths need one in-game confirmation.
- 2026-12-06, ESP build (pid 1140, Home screen): overlay reported `view matrix readable`,
  `18 primitives in the world`, `3 models with 4+ parts`, `0 tracked` and `no characters in the
  world` - which is the correct answer there, since the Home screen has no Humanoids. The same
  numbers were produced independently by `tools/live_probe.py`. The Aimbot tab rendered with its
  defaults (`Right Mouse`, `220 px`, `4.0`, `400 studs`, state `disabled`).

## Build

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

Outputs: `build/Release/mocha.exe` (overlay), `build/Release/mocha_quick.exe` (lean quick panel), `build/Release/mocha_loader.exe` (launcher), `build/Release/rbxscan.exe`
(memory scanner used to verify the chain) and `build/Release/rbxdump.exe` (offset rediscovery,
writes `offsets.live.ini`). `offsets.live.ini` from the repo root is copied next to the overlay.

## Usage

1. Start the client and enter a game (the humanoid only exists in a game).
2. Run `mocha.exe` as administrator. The process handle requires the elevation; run
   unelevated and the panel reports the handle as denied.
3. Status tab: `Build` must be green, or `Table` names a table for that build. If both are red,
   run `rbxdump.exe` with the game still open and restart the overlay.
4. Page Down opens the menu. The Status tab must show a matching build, "write access granted",
   a Humanoid address with a walkspeed, and `Subject class = Humanoid`.
4. F2 toggles Speed (slider sets studs/s), F3 toggles Fly (WASD horizontal, Space/Ctrl vertical).
   The Movement tab's `Steering` row shows whether fly is using `Humanoid.MoveDirection` or the
   character-facing fallback.
5. F4 toggles ESP. The ESP tab's WORLD SCAN panel must show `view matrix readable` and a non-zero
   character count once other players are loaded. Tracers, box fill and the head dot are separate
   toggles on the same tab.
6. Hold Right Mouse to aim. The Aimbot tab's `Status` row says what it is doing; if it stays on
   `game not focused`, the client window is not foreground.
7. Settings → Unload saves the ini, restores movement and tears the overlay down. The same teardown
   runs on its own within about two seconds after the client exits.

Config lives next to the exe as `mocha.ini` (an existing pre-rename `roblox_external.ini` is still read until `mocha.ini` exists).

## Config keys

The ini is rewritten on every save (menu close, Unload, exit), so hand-written comments do not
survive. Unknown keys are ignored and numeric values accept a `0x` prefix. Defaults:

- Window / process: `process=RobloxPlayerBeta.exe`, `menu_key=34` (Page Down, VK code),
  `click_through=1`, `ui_scale=1.0`.
- Speed: `speed_enabled=0`, `speed_value=100`, `speed_key=113` (F2), `sync_walkspeed_check=1`.
- Fly: `fly_enabled=0`, `fly_speed=60`, `fly_key=114` (F3).
- ESP: `esp_enabled=0`, `esp_key=115` (F4), `esp_boxes=1`, `esp_names=1`, `esp_health=1`,
  `esp_distance=1`, `esp_skeleton=1`, `esp_team_check=0`, `esp_tracers=0`, `esp_box_fill=0`,
  `esp_head_dot=1`, `esp_max_distance=500`.
- Aimbot: `aim_enabled=0`, `aim_key=2` (right mouse), `aim_fov=220`, `aim_smooth=4.0`,
  `aim_max_distance=400`, `aim_fov_circle=1`, `aim_target_part=0` (0 = head, 1 = torso).
- Safety: `allow_other_build=0`.

`aim_target_part` is clamped to 0..1; FOV, smoothing and distance are clamped to their slider
ranges on load.

## Known unknowns

- `Humanoid.MoveDirection` updating while `EvaluateStateMachine` is cleared: unverified. The
  `Steering` row in the Movement tab reports which source is actually in use, so this is visible
  without a debugger.
- `Humanoid.WalkspeedCheck` (0x39C) semantics are still unknown, but the behaviour is measured:
  Walkspeed alone gets kicked, Walkspeed + WalkspeedCheck does not. The option is on by default.
- The camera CFrame location on this build is unknown (the dump says `0x0` for both Position and
  Rotation), so nothing uses the camera object.
- `offsets.live.ini` for `version-70bb79661b974de9` was transcribed from a third-party dump and
  has since been read back from a live client with `rbxdump` (2026-12-15): the static pointers,
  the VisualEngine → holder → DataModel chain, Workspace, Camera, Players, LocalPlayer, the view
  matrix, the camera CFrame (`0xC0` rotation + `0xE4` translation), `CameraType` (`0x120`),
  `CameraViewport` (`0x284`, rest pair = viewport size), `CameraViewportSize` (`0x2C4`),
  `MouseServiceInputObject` (`0xE8` → class `InputObject`) and the Humanoid/Primitive blocks all
  verified. `MouseServiceInputObject2` (`0xF8`) does **not** hold a pointer on this build (it reads
  `0x3F800000`, the float 1.0), so only `0xE8` is used. The cursor pair at
  `InputObject + 0xBC` could not be compared with the real cursor in that run because the client
  was not the foreground window; the dumper reports it as `compiled` with the values it read and
  asks for a focused rerun.
- `rbxdump` runs end to end against `version-70bb79661b974de9` (2026-12-15). The cursor check is
  the one part that needs the game focused with the cursor over the viewport; without that the
  client does not refresh the field and the report says so instead of guessing.
- Write access and behaviour are build-specific; a future client may deny handles or reset
  written values.
- ESP/aimbot were built against the Home screen, which has no characters: the entity list, the box
  and the aim path have not yet run against a real player. The parts that were measured live are
  the projection, the primitive walk, the primitive -> part -> model grouping and the class reads.
  Unverified: that `Primitive.Owner + 0x60` is the character Model for every character part on this
  build, that other players' Humanoids are reachable by scanning the model block, and that the aim
  step feels right (`aim_smooth` is untuned).
- `World.Primitives` entries are pointers into the physics world; the list is re-read on every
  scan, but a stale pointer between scans can move a box for one frame before the next scan
  repairs it.

## rbxscan

```
rbxscan <pid|exe> regions
rbxscan <pid|exe> str <text> [limit]     # heap-only string scan, SSO/vtable candidates
rbxscan <pid|exe> dump <hexaddr> [size]  # size is decimal
rbxscan <pid|exe> f32 <value> [limit]
rbxscan <pid|exe> ptrto <hexaddr> [limit]
rbxscan <pid|exe> chain <hexaddr> <count>
rbxscan <pid|exe> class <hexinstance>       # class name + base chain (reflection check)
rbxscan <pid|exe> props <hexinstance>       # every property name on the class, with raw fields
```

`class` is the cheapest post-update check: if it stops printing real class names, the offset table
is stale. `props` lists the property names the engine reports for that class, which is how you
confirm a property you depend on still exists after an update.

`tools/live_probe.py` maps a structure before any C++ is written: it opens the process read-only
and prints the game chain, the view matrix with the camera CFrame beside it, or the primitive list
with every part's position, size and owner class:

```
python tools/live_probe.py <pid> children
python tools/live_probe.py <pid> vm
```

## rbxdump

```
rbxdump                                    # attach, find, verify, write offsets.live.ini
rbxdump --pid 1234                         # a different pid
rbxdump --out C:\path\to\exe               # write next to the overlay instead
rbxdump --deep                             # scan every candidate for the view matrix
rbxdump --check-ini offsets.live.ini       # parse/validate a table, print it, touch no process
rbxdump --check-ini file.ini version-x     # validate as if that build were running
```

Order of work: scan the module's writable, non-executable sections for unique pointers into the
heap; probe each candidate's `+ViewMatrix` for a 4×4 matrix (rows orthogonal, row 3 unit, sane
vertical scale); take the first candidate that also owns a DataModel (the VisualEngine's
`+VisualEngineFakeDataModel` field is the holder and the holder's `+FakeDataModelRealDataModel` is
the DataModel, so the walk goes one field deeper than the VisualEngine itself); then walk
Workspace → CurrentCamera → Subject → Humanoid and DataModel → Players → LocalPlayer → character
and DataModel → MouseService → InputObject by class name. `Workspace.World` and
`World.Primitives` are found by value: a candidate pointer array is accepted only when at least
half of its sampled entries are Primitives whose size and position are sane and whose `Owner`
points at a BasePart whose `BasePart.Primitive` points straight back at the Primitive. Every
field is printed with a state:

| state | meaning |
| --- | --- |
| `verified` | read back from the live client and passed its sanity check |
| `rediscovered` | found by search, not from the compiled hint |
| `compiled` | compiled value that could not be checked (e.g. camera without a subject) |
| `missing` | the value did not read plausibly; the note says what was expected |

`missing` on a Humanoid or Primitive field is the cue to check that block in ReClass: those are
struct layout, so the tool reports rather than guesses a number.

The silent-aim fields are checked against live state rather than only read back:

- `camera_rotation` must be an orthonormal 3×3 whose translation (`+0x24`) equals `camera_position`.
- `camera_viewport` must read the viewport size as a packed int16 pair while nothing is spoofed
  (`1920, 1080` on a 1920×1080 client). If the hint does not, the camera object is scanned for a
  unique pair that does, and that offset is reported as `rediscovered`.
- `camera_viewport_size` and `visual_engine_dimensions` must be viewport-sized float pairs.
- `mouse_service_input_object` must point at an object whose class is `InputObject`.
- `mouse_service_mouse_position` is compared with the real cursor (GetCursorPos + ScreenToClient,
  4 px tolerance, unique match) while Roblox is the foreground window. If the cursor is elsewhere
  or the window is not focused, the field is reported as `compiled` with the values it read and a
  note to rerun focused, because the client does not refresh it without input.
