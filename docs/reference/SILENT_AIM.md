# Silent aim: where the shot point lives, and what the four methods write

Everything below is either taken from a published source (linked) or from this repo's own dump for
`version-70bb79661b974de9`. Nothing here is a guessed offset: where a value is unverified on this
build, the code checks it against the live cursor before writing, and refuses otherwise.

## The two published write targets

| Target | Offsets | Source |
|---|---|---|
| `MouseService.InputObject` → `+MousePosition` | pointer at `MouseService+0xE8`, fallback `+0xF8`; value at `InputObject+0xBC` | `awaky1337/jew-dick-hack`, `MouseSilent.cpp`: reads the pointer from `InputObject`/`InputObject2` and writes a `Vector2` at `input + Offsets::MouseService::MousePosition`. `bvqu/silent-aim-roblox` does the same: `mouseService + Offsets::InputObject`, then `inputObject + Offsets::MousePosition`. |
| `MouseService + MousePosition` | `+0xBC` | This repo's dump (`Offsets.70bb79661b974de9.hpp`, `MouseService.MousePosition = 0xbc`). Reads `(0, 0)` on the live client while the cursor is over the viewport, which is what the field living one object deeper looks like from outside. |
| Camera viewport point | `Camera+0x2C4` is `ViewportSize`, `Camera+0x284` is `Viewport` in this dump; published builds write a packed `uint32` at `Camera+0x2AC` (`Viewport + 0x28`) | UnknownCheats thread "Silentaim on roblox externally" — "write to the game's Viewport to spoof the position of the crosshair … Viewport offset is 0x2AC", value packed into a `uint32`. |

Both mouse targets carry a `Vector2` in viewport pixels and both have to be re-written while the
target is held, because the client overwrites the field from real input every frame it processes.

## How the four methods map onto them

| Method | Write target | Why |
|---|---|---|
| `Legacy` | the dumped offsets only: `InputObject+0xBC`, then `MouseService+0xBC` | what the reference tool's oldest path is: the compiled offset, no runtime searching |
| `Experimental` | the same fields, located at runtime when the dumped offset does not hold the cursor (scan of `InputObject`, then of `MouseService`) | the published implementations all have to find the field by behaviour, because the offset moves every build |
| `Redirection` | `Camera+0xC0` (`Camera.Rotation`, 12 floats) for ~12 ms around the click | the camera CFrame path already proven on this build; visibly turns the view, needs no MouseService |
| `Forced Magic-Bullet` | the camera viewport point (`Camera+0x2AC` candidate, packed `uint16` pair, Vector2 also accepted) | the second published place a shot ray is taken from; it forces the shot point regardless of MouseService |

## Why the code refuses instead of falling back

`(0, 0)` passes every "is this a plausible Vector2" check. Writing a screen point into a field that
is not the mouse position is how an external corrupts a service object, and it is what the previous
build did at `MouseService+0xBC` on this client. So each method resolves its field by identity
first: the bytes must decode to the *current cursor* (within 4 px) before a single write is issued,
and an ambiguous object is refused. `--diag` prints each candidate with its raw value, so a run
with the game open answers which one is live:

```
input object : 0x… MousePosition x, y
viewport pt  : 0x… packed x,y vector x,y
```

## What is still not implemented

`Forced Magic-Bullet` in the reference tool may additionally force the hit *through* the tool
(projectile spawn point / hit claim), which needs an engine function address for this build. There
is no verified signature for it in this repo, so that part is not written: the method here writes
the camera viewport point, which is the part an external can do with a verified field.
