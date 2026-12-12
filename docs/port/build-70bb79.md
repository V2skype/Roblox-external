# Another client build, another table

The overlay's compiled table describes `version-a6be0dc9d0dd480e`. Roblox ships a new
version every week or two, so a client build that is **not** that one resolves nothing
and, correctly, refuses to write. There are two ways to keep working: supply a table for
the new build, or rediscover it from the live process.

## What changed (source: your two header files)

`Offsets.hpp` and `FFlags.hpp` in the Downloads folder say:

```
Dumped With     : Spectral Offsets
Based on        : Theo's RbxDumperV2 (GPL-3.0)
Roblox Version  : version-70bb79661b974de9
Dumper Version  : 2.2.5-spectral.3
Dumped At       : 20:19 08/12/2026 (GMT)
Total Offsets   : 396 (and 15286 FFlags)
```

So the client that produced the "build does not match" banner is `version-70bb79...`,
which is three days newer than the compiled table. Comparing the two dumps field by
field, most of the layout survived; the static pointers and a handful of fields moved:

| what | old build | `version-70bb79661b974de9` | note |
| --- | --- | --- | --- |
| `FakeDataModel::Pointer` | `0x8F64F10` | `0x9B1EF88` | +7.9 MB, normal for a rebuild |
| `VisualEngine::Pointer` | `0x8A07518` | `0x8D17838` | +3.1 MB |
| `TaskScheduler::Pointer` | `0x8F17A58` | `0x9AAE938` | unused by the overlay |
| `Workspace::CurrentCamera` | `0x4A8` | `0x4B0` | |
| `Workspace::World` | `0x408` | `0x410` | |
| `World::Primitives` | `0x298` | `0x320` | the vector moved 0x88 |
| `Player::ModelInstance` | `0x2C0` | `0x2D0` | |
| `Player::Team` | `0x300` | `0x310` | |
| `FakeDataModel::RealDataModel` | `0x1F8` | `0x1F8` | unchanged |
| `VisualEngine::FakeDataModel` | `0xAF0` | `0xAF0` | unchanged |
| `VisualEngine::ViewMatrix` | `0x1B0` | `0x1B0` | unchanged |
| `VisualEngine::Dimensions` | `0xB10` | `0xB10` | unchanged |
| `DataModel::Workspace` | `0x168` | `0x168` | unchanged |
| `Camera::Subject` / `FieldOfView` | `0xB0` / `0x128` | same | unchanged |
| `Instance` / `ClassDescriptor` / children | see below | same | unchanged |
| Humanoid block | `0x184 … 0x39C` | same | layout unchanged |
| Primitive block | `0x1C4 … 0x220` | same | layout unchanged |
| `BasePart::Primitive` | `0x178` | `0x178` | unchanged |

The class-name path (`Instance::ClassDescriptor 0x18`, descriptor name `+0x08`,
`Instance::NameContainer 0x68`, `Instance::ChildrenStart 0x70`, 16-byte child slots) is
identical in both dumps, which is why the overlay can still read instance names and
classes on the new build even while the object graph fails.

One real disagreement, and it is the only one:

* `Camera::Position` — the new dump says `0xE4` (`Camera::Rotation 0xC0` sits right
  before it, i.e. a 9-float CFrame and its translation). The old dump never resolved
  this field; the overlay uses `0x1A0` because that block reproduced the view matrix's
  translation exactly on the old build. One of the two is wrong *for this build*. The
  ini ships `0xE4` (the dump is build-specific) and documents the fallback.

`FFlags.hpp` is a list of 15286 flag-name → static-address pairs. The overlay does not
read or write FFlags, so nothing from it is used. It is kept in `docs/reference/` for
later.

## The three moving parts

1. **`offsets.live.ini`** (repo root, copied next to the exe by CMake) — a plain
   `key=0xVALUE` table with `build=` on top. The loader (`src/live_offsets.cpp`) applies
   it **only** when `build=` equals the build id taken from the running client's version
   folder. Wrong build → ignored, compiled table stays.
2. **`src/live_offsets.cpp`** — parses and range-checks every key first, and fails the
   whole file if any key is malformed or out of range. Applying "the rest" of a table
   would mix two layouts, which is exactly the failure this project must not have.
   On success `RbxOffsets::kActiveBuild` becomes the new build id, so `buildMatches`
   turns green and the normal chain check runs on the new values.
3. **`tools/rbxdump.cpp` → `rbxdump.exe`** — for the build *after* this one. It attaches
   read-only, scans the module's writable sections for the VisualEngine (recognised by
   the 4×4 view matrix at `+0x1B0`), walks the DataModel → Workspace → Camera → Players
   chain by class name, verifies each field by reading it back, prints a table with a
   per-key state (`verified`, `rediscovered`, `compiled`, `missing`) and writes
   `offsets.live.ini` plus `offsets.dumped.hpp`.

## Usage

```
:: with the game running, elevated
rbxdump.exe                        :: writes offsets.live.ini next to rbxdump.exe
rbxdump.exe --out C:\path\to\exe   :: or point it at the overlay folder
rbxdump.exe --deep                 :: if the view matrix hint fails, scan every object
rbxdump.exe --check-ini offsets.live.ini   :: parse/validate only, prints the table
```

Then restart the overlay. The STATUS tab gains a `Table` row that names the build and
the file it came from.

## What the dumper can and cannot rediscover

* **Rediscoverable by search** — every static RVA (slot scan over writable sections), the
  DataModel holder offset, `Workspace`, `CurrentCamera`, `Camera::Subject`,
  `Players::LocalPlayer`, `Player::ModelInstance`, `Player::Team`, the view matrix
  offset, and the Humanoid → root part field (found by instance name, so
  `HumanoidRootPart` does not need a constant).
* **Verified or reported missing, never guessed** — the Humanoid float/byte block, the
  Primitive block, `BasePart::Primitive`. These are struct layout; guessing one would
  make the overlay write into an unrelated float. If one fails the tool prints `missing`
  with the reason so the value can be found in ReClass.
* **Not touched at all** — anything that needs an in-process call (silent aim, chams,
  lighting writes). Those are not offset problems.

## Honest status of the shipped `offsets.live.ini`

Nothing in it has been read back from a live `version-70bb79661b974de9` client by me.
It is transcribed from the Spectral dump, and every value that also matched the old
compiled table is marked `same as compiled` in the file. The first real check is the
STATUS tab after a restart: `chain: resolved`, `Characters` ≥ 1, and the ESP boxes
sitting on the characters. If the boxes sit at the right place but distances are wrong,
`camera_position` is the field to flip to `0x1A0`. If nothing resolves at all, run
`rbxdump.exe` while the client is running and let it re-find the chain.
