# Ported from Matcha and Matrix

What of the two reference tools was moved into this external, where it lives, and what it is
actually based on. Nothing here is copied source: both tools ship compiled code, so "ported" means
a behaviour that was measured or documented in their artefacts and re-implemented against our own
offsets and config.

Provenance of the reference facts:

* **Matcha** — `docs/reference/MATCHA_FEATURE_INVENTORY.md` (32 panels / 301 controls extracted
  from the `.rdata` string block of the live image) and `docs/reference/MATCHA_PARITY.md` (105
  config keys from a live heap dump, pid 2412, 2026-12-13).
* **Matrix** — `docs/reference/MATRIX_NOTES.md` §9c and the carved Luau module
  `matrix_live2/scripts/000_Host_Lua_5.4._Timers_and_watches_run_on_the_Brain_process_th.lua`
  (`B.motionHistory`, `B.retryHybrid`, `B.track`, `B.query`).

## 1. Silent aim — per-axis prediction (Matcha `silent_prediction_x` / `_y`)

Matcha's silent panel predicts separately for the horizontal and the vertical axis, while its
aimbot panel has one prediction pair of its own. Ours had a single `aim_prediction` shared by every
mode.

* `config.silentPredictX` (horizontal plane, x/z) and `config.silentPredictY` (vertical) are
  **lead-time divisors**, not percentages: Matcha's silent tick (0x1401001a4..0x1401001f9 in the
  2026-12-15 image, `matcha_live/listings/silent_predict.asm`) adds the aimed primitive's
  `AssemblyLinearVelocity` (`Primitive+0xE0`, read by helper 0x1401883c0) divided per axis:
  `point.x += v.x / X; point.z += v.z / X; point.y += v.y / Y`. At 1.00 (the sliders' default in
  the video) that is one second of the target's own velocity; 0 disables the lead on that axis
  instead of dividing by zero. Velocity is clamped to the 400 studs/s tracker ceiling.
* `aim.cpp` uses them only when `aimMode == 2`; every other mode keeps `aimPredictOn/X/Y`
  (the Prediction card) with its own percent-of-velocity meaning.
* Ini keys: `silent_predict_x`, `silent_predict_y`.

## 2. Silent aim — hit-part weights (Matcha `silent_hitpart_chance`)

Matcha exposes four weights, Head % / Body % / Legs % / Arms %. Ours had a fixed part index.

* `config.silentPartChance[4]`, used when `aim_target_part = 9` ("Weighted").
* `parts::PickWeightedPart` treats the four values as relative weights, so they do not have to sum
  to 100. It returns one of `parts::PointFor`'s indices; a leg or arm roll picks a side at random
  because our part list has no "either" entry. A set with no positive weight falls back to the
  head instead of leaving the caller without a point.
* The roll is cached per model in `Aimbot::m_weightedParts` and dropped when no target is left, so
  a target keeps one aim point for the whole engagement instead of flickering between head and
  knee every frame.
* Ini keys: `silent_part_head`, `silent_part_body`, `silent_part_legs`, `silent_part_arms`.

## 2b. Silent aim — hit chance and spread (Matcha `##s2h` block)

Matcha's silent panel has a Hit Chance block that is *not* the click probability: `Chance %`
decides whether a shot stays exactly on the picked part, and a shot that does not is deviated by
a random angle between `Min Spread` and `Max Spread` degrees at a random azimuth. The roll is
repeated at most every 100 ms, so a burst keeps one deviation
(`docs/reference/MATCHA_SILENT_AIM_SOURCE.md`, `0x140100498`..`0x1401006ef`).

* `config.silentHitChanceOn`, `silentHitChance` (%), `silentSpreadMin` / `silentSpreadMax`
  (degrees, Matcha's slider ranges 0..10 and 0..20).
* `Aimbot::ApplySilentSpread` runs inside the silent projection, after the per-axis prediction. It
  caches one roll in `m_spreadRoll` for 100 ms, treats the chance as the share of clean shots
  (`roll >= chance` deviates, matching Matcha's `setae`), and rotates the camera-to-point direction
  by the rolled angle around a perpendicular axis picked by the rolled azimuth.
* Matcha applies the same two random numbers to the direction components; our port applies them as
  a rotation of the view direction, which is the same cone but does not claim the reference's
  exact 3D mixing.
* Ini keys: `silent_hit_chance_on`, `silent_hit_chance`, `silent_spread_min`, `silent_spread_max`.

## 3. Silent aim — its own FOV ring (Matcha `silent_fov_on` / `_glow` / `_color`)

* `config.silentFovOn`, `silentFovGlow`, `silentFovColor`, `silentFov` (px).
* When the silent ring is on and `aimMode == 2`, `silentFov` is also the target-gating radius, so
  the drawn ring is the real gate rather than decoration. With the ring off, silent aim keeps using
  `aimFov`, which is the old behaviour.
* Ring styling shared with the aim ring: `aim_fov_filled`, `aim_fov_glow`, `aim_fov_color`
  (Matcha's `fov_filled` / glow / colour).

## 4. Prediction second-order term (Matrix `motionHistory.Predict`)

The Matrix Luau module computes `p + v*t + 0.5*a*t²`, derives the acceleration from two consecutive
velocity samples, and caps its horizon at 2 s. Ours only had `p + v*t` with a hard-coded 0.12 s.

* `Aimbot::Track` gained `prevVelocity` / `accel` / `hasVelocity`; the acceleration is a
  second difference of the smoothed velocity, itself smoothed 50/50 and clamped at 6000 studs/s² so
  a teleport cannot turn into a huge lead.
* `Aimbot::PredictPoint(point, model, percentXZ, percentY, horizon, useAccel)` — horizon clamped to
  2 s, the same cap Matrix uses.
* `config.aimPredictHorizon` (0.02–2.0 s, default 0.12 so existing behaviour is unchanged) and
  `config.aimPredictAccel` (off by default; the term is opt-in because an acceleration fit is
  noisier than a velocity one on a jittery replication stream).
* Ini keys: `aim_predict_horizon`, `aim_predict_accel`.

Not ported from `motionHistory`: its `approximate=true` / `collisionChecked=false` reporting, which
only matters for a script layer we do not have.

## 5. Triggerbot — hitbox multiplier and release delay

Matcha's trigger panel has `trigger_bot_hitboxmul` and `triggerbot_release_delay_ms`.

* `config.triggerHitboxMul` multiplies the cursor test radius in `Trigger::Tick`. That is the
  overlay-side equivalent of a bigger hitbox: it needs no memory write and the engine cannot reset
  it. It is **not** the same mechanism as the memory hitbox module (`hitboxEnabled`), which is
  untouched.
* `config.triggerReleaseMs` turns the single press/release pair into a down, a hold and an up.
  `Trigger::Release()` is called from the timer and from `StandDown()`, and the timer is the first
  thing `Tick` evaluates, so a lost target, a released key or a shutdown cannot leave the left
  button down.
* Ini keys: `trigger_hitbox_mul`, `trigger_release_ms`.

## 6. Crosshair styles (Matcha `crosshair_*`)

`crosshair.cpp` was a fixed four-arm cross with a fixed dot. It now implements the style set and
the per-element styling Matcha exposes:

| setting | key | behaviour |
|---|---|---|
| style | `crosshair_style` | 0 cross, 1 dot, 2 ring, 3 rotating segments |
| segments | `crosshair_segments` | 3–24 dashes for style 3 |
| rotation | `crosshair_rotation` | degrees/second, time based (`ImGui::GetTime`), negative reverses |
| dot | `crosshair_dot`, `crosshair_dot_radius`, `crosshair_dot_color` | centre dot and its size/colour |
| outline | `crosshair_outline_color`, `crosshair_outline_thickness` | drawn under every stroke, 0 = none |
| follow | `crosshair_follow` | draws on the aimbot's target point instead of the cursor |

"Follow the aimbot target" uses the new `Aimbot::TargetScreenPoint()`, which reports the target's
client-space point from the last tick and returns false when there was no target, so the crosshair
falls back to the cursor instead of assuming one exists.

## Not ported, and why

From the same two artefacts, these stay out because the mechanism is missing on our side, not
because they were skipped:

* **Velocity/assembly writes as a silent method.** Matrix exposes `SetRootVel`,
  `SetAssemblyVelocity`, `HoldAssemblyVelocity` as native primitives. Our client path has no
  measured assembly-velocity field for that purpose, so a port today would be a guessed write.
* **`MoveFreeCam`, `TakeTpRequest`, host-side patches.** Native Matrix features that reach the game
  through its resolver or driver. Our freecam/teleport equivalents are separate and unchanged.
* **Matcha's desync, timer manipulation, rapid fire.** Still unresolved fields on this build (see
  `MATCHA_PARITY.md`).
* **`B.retryHybrid` / `B.track` / `B.query`.** Job controller and bounded tree walk for a Luau
  layer inside the game process; this tool is external and has no script runtime, so there is
  nothing for them to drive.

## Round 2: the silent-aim transport and the tick's own behaviour

These come from the live `app.exe` measurements recorded in `MATCHA_SILENT_AIM_SOURCE.md`.

| what | source | our setting / code |
|---|---|---|
| raw-syscall transport | `0x140475420` / `0x140475430` jump to ntdll's `syscall` with a service number from `.data`; the handle is a duplicate of Roblox's | `src/syscall.*`, `Game::SetSyscalls`, `direct_syscalls` |
| keybind modes | enum-to-string converter `0x1400feaa0`: 0 toggle, 1 hold, 2 always, 3 click | `silent_key_mode` (0..3) |
| projectile tools | tick compares the equipped tool's name against `Bow` and `Crossbow` | `silent_skip_projectiles` + `Game::LocalToolName()` |
| part draw | `0x1400ff420`: `rand()/32767 * total`, compare-and-accumulate, side rolled separately | `parts::PickWeightedPart` (rewritten to that shape) |
| chance draw | `0x1401004a8`: `rand() % 10000 / 100.0f`, miss when `>= chance`, throttled to 100 ms | `Aimbot::ApplySilentSpread` |

One deliberate difference: Matcha's tick runs the raw syscalls itself. Our `Game::ReadBytes` /
`WriteBytes` prefer the kernel driver, then the syscall stubs, then the Win32 call, and each
syscall failure falls back to Win32 for that one operation, so a refused syscall cannot blank a
feature.

## Verification status

Built with `cmake --build build --config Release` (MSVC x64, C++20) on 2026-12-13, no warnings in
the changed translation units. Nothing in this file was measured in game: the config plumbing, the
prediction maths and the trigger hold/release state machine are code that compiles, not behaviour
that was observed. First in-game checks worth doing:

1. Set `aim_target_part = 9`, weights 100/0/0/0, confirm every engagement aims at the head; then
   0/100/0/0 for torso.
2. `silent_fov_on = 1` with `silent_fov = 120` versus `aim_fov = 400`: the target gate must visibly
   follow the smaller silent ring.
3. `trigger_release_ms = 250`: a press must hold for about a quarter second, and closing the menu or
   releasing the hold key mid-hold must release the button.
4. `aim_predict_accel = 1` with a strafing target: check for overshoot compared to the same
   `aim_prediction` with the term off.

## Round 3: Matcha's actual silent-aim write, implemented

Every earlier round ported the decision layer. This round ports the write itself, because it was
finally read out of the image statically (`MATCHA_SILENT_AIM_SOURCE.md`, "The final write, decoded
statically"). It is now `silent_method = 4`, "Rotation (Matcha)".

### What the write is

Matcha never writes a mouse point or a camera rotation for silent aim. Its consumer at
`0x14209ee8a` does:

```
dest = ReadPtr(instance + 0x178) + 0xB0
NtWriteVirtualMemory(handle, dest, &record, 0x24, &status)     ; guarded: pointer != 0, dest valid
```

Those two numbers are not Matcha-private: `0x178` is `BasePart.Primitive` and `0xB0` is
`Primitive.Rotation` — both already in `src/offsets_roblox.hpp` and both measured on this build.
So the destination in our terms is "the 36-byte rotation block of a live primitive", and that is
what the new method writes, through the existing object gate (`Game::WritePrimitiveField` →
`WriteTag::SilentRotation`, which re-proves `PrimitiveIsLive` inside the gate, not before it).

### The basis, as decoded

```
d = normalize(partPosition - aimPoint)        ; the per-lane negation at 0x14209ee99/0xeeb5/0xeed0
a = d.y * s14 - d.z * s12
b = d.z * s14 - d.x * s14
c = d.x * s12 - d.y * s14
n = normalize(a, b, c)                        ; second length/sqrt/divide block, 0x14209efef..f085
record[9] = { a, 0, d.x,   b, 0.01, d.y,   c, 0, d.z }
```

`s12 = 0.01f`, measured at `0x140684694` (loaded into `xmm12` at `0x14209cde6`, `0x14209ec62`,
`0x14209f3da`). The `0.01` that also appears in the record itself is the same constant.

**`s14` is the one value the image does not pin down.** `xmm14` is only ever *written* as zero
(`xorps xmm14, xmm14` at `0x14209cdd5`), which cannot be its live value because the same register
multiplies the basis and is the zero-guard operand.

### What the first in-game run showed (round 3b)

The first build of this method was tested live with `silent_basis_part = 0` (the local root part)
and `silent_basis_c14 = 1.0`. Two things happened, both visible in the recorded session:

1. **The whole rendered view rolled and flipped**, HUD included (video at 16:45, frames 8-11). A
   primitive's rotation slot at `0xB0` is a CFrame basis: three unit, mutually orthogonal columns.
   The record above is not one. With `s14 = 1` the columns are neither unit length nor orthogonal,
   so the renderer and the camera derived from that part get a degenerate basis.
2. **Nothing hit.** Rotating the local character's root part turns the character, and on this
   client the first-person camera is derived from that same transform, so the write moves the
   picture. The server still resolves the shot from the camera state it receives, so no shot was
   ever redirected by this write.

Both are fixed in the current build:

- The record is now a real orthonormal frame with Matcha's direction kept in the same column:
  `back = normalize(partPosition - aimPoint)`, `right = normalize(cross(worldUp, back))`,
  `up = cross(back, right)`, written as three columns. `silent_basis_c14` is retired (the value is
  still parsed and ignored, so an old ini loads).
- The local part is refused at runtime with a panel message; only the aimed character's root part
  is written. Which object Matcha's `Part` lookup resolves to is still unknown, so the diagnostics
  file now lists every part of the local character by name and flags a part literally named
  `Part`.

### What is ours, and labelled as ours

- **Which part.** Matcha caches one instance resolved by the name `Part` and reuses it. That lookup
  cannot be resolved to a specific instance from the image, so "aimed character's root part" is an
  inference, not a recovered fact.
- **The undo.** Matcha broadcasts a zeroed record when a feature stops. We save the primitive's
  original 36 bytes on the first write and put them back on disarm
  (`silent_basis_restore`, default on). Safer, and deliberately different.
- **Position source.** The part position is read from `Primitive.Position` (`0xD4`) of the same
  primitive that is about to be written, so both numbers come from one object.

### Safety

The write refuses, and says so in the panel, when: there is no write access; the local part was
selected; no live primitive is found; the part position is unreadable or non-finite; the direction
or the basis is degenerate; or the gate rejects the write because the primitive no longer describes
itself. Nothing is written on any of those paths.

### Silent pin: writes are now windowed around the click

The mouse-position method (`Legacy` / `Experimental`) used to hold the aimed pair in the field for
as long as a target was selected. That field is read by the same input path the view uses, so a
permanently pinned value drags the camera. The writer now pins only from the button edge for
120 ms, then writes the saved real value back, so the view follows the mouse again.

### Still not proven

No shot has been shown to register from either change. `silent_method = 4` writes a rotation and
that alone cannot redirect a shot on this client; whether the game reads the written part at all is
open. The mouse-position methods are the ones with a plausible hit path, and the windowing above is
the first build where they do not move the view.

## Round 4: the rotation target moved to the camera's "Part" child

Written after the round-3 live run. The aimed character's root part is no longer the Rotation
method's destination. `Game::CameraBasisPrimitive` resolves the destination from the live camera:
re-read `Workspace.CurrentCamera`, walk its child list, take the child whose name is `"Part"`,
follow `BasePart.Primitive` (`0x178`) and accept it only when `PrimitiveIsLive` proves
`Primitive.Owner` points back at that part (no address is written otherwise). That is the shape
the previous note left in `game.hpp` and the shape Matcha's chain uses
(`ReadPtr(instance_named_Part + 0x178) + 0xB0`, `MATCHA_SILENT_AIM_SOURCE.md`).

* `Aimbot::SilentBasis` now takes that primitive and writes the same orthonormal 36-byte basis
  into `Primitive.Rotation` (`0xB0`), saving the original bytes and restoring them on disarm.
  If the primitive changes while a pin is live, the old block is restored before the new one is
  saved. `silent_basis_part` is retired and ignored in old ini files.
* When the camera has no `"Part"` child (or its child list is unreadable, or the primitive fails
  the backlink), the Rotation method falls back to the camera CFrame block exactly as the note
  said: the click-windowed camera write (`SilentCameraShot`, the same path as Redirection, 12 ms
  around the left-button edge). The state line carries the lookup reason.
* Diagnostics gained a `rot target` line: it prints the resolved camera `"Part"` primitive and
  its position, or `none - <reason>` with up to eight camera child names so a live run shows
  every child the camera actually has.

Status: built with `cmake --build build --config Release --target roblox_external` (MSVC x64) on
2026-12-15, no warnings in the changed translation units. **Not run in game.** The first thing to
check is the `rot target` line of a diagnostics report: whether this client's camera has a child
named `"Part"` at all is the one fact that decides whether the primary path runs or the method
falls back to the visible camera CFrame click write.

## Round 5: aimbot wall check wired to the existing line-of-sight test

`MATCHA_PARITY.md` listed `aimbot_wallcheck` as a gap with the note "vis check exists for ESP; not
wired to aim". `Game::LineOfSight(point, target)` was already declared with its contract in
`game.hpp` but had no definition. Both are filled in now:

* `Game::LineOfSight` is the documented geometric test: from the camera eye
  (`m_status.cameraPosition`) to the aim point, stopping 1 stud short of the point, skipping parts
  owned by the tested character (`target.model`), against the same occluder cache the ESP
  visibility refresh uses. It returns true while the occluder list is still building, and for an
  implausible eye or point (no evidence of occlusion).
* `config.aimVisCheck` (`aim_vis_check`, default off) skips a target when `LineOfSight` is false,
  in both the sticky-target path and the normal target scan of `Aimbot::Tick`. The occluder cache
  is requested when `aimEnabled && aimVisCheck`, so the ESP does not have to be on for it to work.
* The aimbot panel has the toggle with the live occluder state (`parts cached` / `building` /
  note), matching the visibility panel's wording.

Status: built with `cmake --build build --config Release --target roblox_external` (MSVC x64) on
2026-12-15, no warnings shown in the changed translation units; **not run in game**. Default stays
off, so existing profiles are unchanged. First check in game: enable it with the ESP visibility
colour on at the same time and confirm the aimbot refuses a target the ESP colours red, then that
a target stepping out of cover becomes selectable again within about 0.1 s.
