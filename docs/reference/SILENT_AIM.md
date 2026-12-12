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
