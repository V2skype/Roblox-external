# Silent aim: how the externals that work do it, and what this build holds

Every value below is either measured on `version-70bb79661b974de9` with this repo's probes or taken
from a published source (linked). Nothing is guessed; where a field could not be verified it says so.

## What the working externals actually write

| Tool | Mechanism | Source |
|---|---|---|
| Foulz external (C#) | `Camera + Viewport` = packed int16 pair, written as `((dims - targetScreen) * 2)`, restored to `(dims.x, dims.y)` | `GoOfficial/Roblox-C-External-by-Foulz`, `silentaiming.cs` |
| Nexus external (Rust) | same field, same encoding (`Vector2int16::calculate_for_target`), verified by read-back | `nexusunderground/Nexus-Roblox-External-DEMO`, `viewport.rs` |
| PSG external | "Viewport (invisible)" default, plus a single-frame camera angle write for games that shoot along the look vector | `psg-external.vercel.app` |
| UnknownCheats post | "write to the game's Viewport to spoof the position of the crosshair … Viewport offset is 0x2AC" | `unknowncheats.me/forum/roblox/748197` |
| charm (internal) | hooks the reflection descriptors (`MouseHit`, `MouseLowerHit`, `Raycast`, `FindPartOnRayWithIgnoreList`) instead of writing state | `charmwtf/charm`, `DESCRIPTOR_RVA_DISCOVERY_GUIDE.md` |

Matcha is external and its own docs state it "does not inject into or hook Roblox engine memory
functions directly", so it cannot be doing the charm-style descriptor hook. Its changelog names the
same four methods this panel has ("Added Magic Bullet & Redirection", then "Added Experimental
Silent Aim Method"), which is consistent with the write-target split below: several data fields
under different names, not a hook. Its logic sits in VMProtect bytecode and has not been published,
so the mechanism is inferred from the family of externals, not read out of Matcha itself.

The mouse-service route ("write `InputObject + MousePosition`") is the *other* published variant. It
is what Legacy/Experimental do here. On this client that field exists and tracks the cursor, but
writing it does not redirect a shot, which is consistent with public reports that "neither of these
methods works everywhere".

## What this build holds (measured 2026-12-13)

```
Camera+0x284  packed int16 pair  ->  1920, 1080 on a 1920x1080 client   (the viewport itself)
Camera+0x2C4  float Vector2      ->  1920.0, 1080.0                     (Vector2 of the same)
Camera+0x2AC  ->  0x00000000                                            (the UC offset; empty here)
InputObject+0xBC float Vector2   ->  the physical cursor (1780, 15)     (live, but not the shot)
```

`tools/viewport_static.py` produced the first three lines. The pair at `+0x284` is engine state that
equals the viewport size at rest and does **not** follow the cursor — verified across two probes in
which the mouse field moved. That is precisely the value the published externals restore to, which
is why `+0x284` is taken as their `Camera.Viewport` and `0x2AC` as the offset of an older build.

## The encoding, and what is written

```
field.x = (short)((dims.x - targetScreenX) * 2)
field.y = (short)((dims.y - targetScreenY) * 2)
restore = ((short)dims.x, (short)dims.y)
```

`dims` is read from the camera itself (`+0x2C4`), so the encoding never depends on the window rect
or a guessed top-bar inset. Target screen coordinates come from the same world-to-screen the ESP
uses and are scaled from client pixels into camera viewport space.

## Method map

| Method | Write target | Status on this build |
|---|---|---|
| `Legacy` | `MouseService`/`InputObject + 0xBC` at the dumped offset only | field exists and holds the cursor; does not redirect shots |
| `Experimental` | the same field, located at runtime when the dump is wrong | same |
| `Redirection` | `Camera+0xC0` CFrame for ~12 ms around the click | works, but the view visibly turns |
| `Forced Magic-Bullet` | `Camera+0x284`, encoded as above | implemented and verified to read/write the right field; **in-game hit registration not yet confirmed** |

## Still unverified

The link between writing `Camera+0x284` and the server accepting the redirected hit is only
published, not measured here: it needs a live shot, which this environment cannot fire. If shots
still miss with Magic-Bullet, the next candidate is the input path the game itself uses
(`UserInputService:GetMouseLocation()` read from a different object, or a camera-ray path), which
needs the game's own tool script to be identified.

## 2026-12-20 live checks (version-c1f9d027352b4852, place 123974602339071)

`_probe/silent_live_arm_test2.py` - Magic-Bullet armed with `silent_fov=300`, real cursor near
an opponent:

* `Camera+0x284` was written as `(484, 1482)`, which decodes to target point `(1678, 339)` - the
  head of the opponent nearest the cursor, inside the 300 px FOV. 256 `silent-aim` journal writes
  to `camera+0x284` (4 bytes) over the run.
* Camera CFrame rotation delta 0.0000 and position delta 0.000 studs while armed; `InputObject+0xBC`
  unchanged. Magic-Bullet leaves the view and the cursor untouched.
* `WM_CLOSE` -> clean exit 0 -> field restored to `(1920, 1080)`.

`_probe/silent_predict_live_test.py` - Prediction X=Y=1.00 (Matcha's velocity/divisor formula):

* Against a stationary opponent the field decoded to the opponent's head projection within 1 px
  (velocity 0, so predicted == head), restored to `(1920, 1080)` on exit.
* The non-zero lead could not be exercised: every opponent on screen in this lobby was standing
  still. Re-run the same script while an opponent is running; it prints the error against both the
  plain head point and `head + velocity / X,Y`.

`_probe/silent_idle_safety_test.py` - no target in FOV: field stays `(1920, 1080)`, no journal
writes, clean exit 0.

Matcha nuance not replicated: its tick substitutes a zero vector for the velocity when the byte at
`0x1409cb31e` is set. That byte is the Aimbot card's `Resolver##a0` toggle in the panel listing
(`features/aimbot_*_0x1404351e0.asm` line 141), and what "Resolver" means is not established, so
our prediction always reads the real velocity while Predicted is enabled.

Live finding worth keeping: in this game `InputObject+0xBC` only refreshes on real hardware mouse
input - `SetCursorPos` does not change it. The overlay's target selection uses `GetCursorPos`, so
the two can disagree; Legacy/Experimental already refuse or re-locate the field when the cursor
does not match (see `SilentArm`), which is the right behaviour here.

## 2026-12-20 port of the reference silent loop (Magic-Bullet path)

The user supplied a working external's silent-aim worker (a continuous Camera-viewport spoof: keep
the nearest enemy inside the FOV of the cursor, write `(2*(W - sx), 2*(H - sy))` as two int16s to
`Camera+Viewport`, restore `(W, H)` when the target dies/leaves the FOV/key is released, and
watch the target's `Humanoid.Health` for a drop to play a hit sound and draw a bullet tracer).
That loop is now implemented inside Mocha's `Aimbot` (Forced Magic-Bullet, method 3):

* **Dimensions**: `Game::ViewportSize` reads VisualEngine+0xB10 (float[4], the reference's
  `visualengine.get_dimensions()`), falling back to Camera+0x2C4, then the client rect.
  Measured live on version-c1f9d027352b4852 (`_probe/probe_viewport_dims.py`,
  `_probe/viewport_dims_out.txt`): VisualEngine+0xB10 = (1920, 1080, 0, 0),
  Camera+0x2C4 = (1920, 1080), Camera+0x284 at rest = (1920, 1080).
* **FOV retention**: in silent mode a target stays inside the ring when *any* of its body parts
  projects inside it (the reference's `targetInFov` over all parts), not only the aim part.
* **Hit confirmation**: `Aimbot::ObserveSilentHealth` reads the pinned target's
  `Humanoid.Health` (0x184) each tick while silent aim is active on it. A drop queues a
  `SilentHit` (name, damage, killed, model, camera position, aim point); the app feeds it to
  `HitSound::NoteSilentHit` (hit marker queue + hit/kill sound, 50 ms debounce) and, when
  `silent_tracers` is on, to `BulletTracers` (a fading line from two studs in front of the camera
  to the aim point). Silent aim fires off the camera axis, so the camera-ray attribution in
  `HitSound::Tick` cannot see these shots; this is the path that replaces it for silent aim.
* **Live check (2026-12-20, pid 33032, place 123974602339071)**:
  `_probe/silent_live_arm_test2.py 500` and `_probe/silent_debug_run.py 500`:
  - armed with `silent_method=3`, `silent_key_mode=2` (always), `silent_fov=500`:
    `Camera+0x284` took `(2467, 1656)` -> target point `(686.5, 252)`, and other samples
    `(1124, 1896)`, `(1218, 1881)`, `(1514, 1775)`, `(1606, 1661)` decoding to enemy head
    projections; 256 `silent-aim` journal writes to `camera+0x284` (4 bytes each);
  - field returned to `(1920, 1080)` between targets and after `WM_CLOSE` (exit 0);
  - `InputObject+0xBC` read `(960, 540)` throughout (view/cursor untouched).

Not exercised live: the health-drop hit path (hit sound, hit marker, bullet tracer) needs a real
shot on an opponent; that is the in-game check left for the user.
