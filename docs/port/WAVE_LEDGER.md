# Port wave — agent ledger

Session of 2026-12-10. Contract: `docs/PORT_CONTRACT.md`. Reference trees extracted to
`.scratch/refs/{tea-v3,tea-v4,maple,volt-ui}` plus the already-extracted `external-base`.

## Code slices that landed via agents

| Slice | Files | Done |
|---|---|---|
| Jump power | `src/jump.*` | yes |
| Custom crosshair | `src/crosshair.*` | yes |
| Watermark chip | `src/watermark.*` | yes |
| Keybind name/press/capture | `src/keybind.*` | yes |
| Hit markers + damage numbers | `src/hitmarker.*` | yes |
| Auto clicker | `src/autoclicker.*` | yes |
| ESP extras (health text, team colours, offscreen arrows, box style, fill opacity) | `src/esp.*` | yes |
| Triggerbot header | `src/trigger.hpp` | yes, cpp written by hand |
| Hit/kill sound header | `src/hitsound.hpp` | yes, cpp written by hand |

## Code slices written by hand because the agent failed

`src/aim.*` (ease styles, prediction, sticky, part table), `src/trigger.cpp`, `src/hitsound.cpp`,
`src/notifications.*`, `src/radar.*`, `src/performance.*`, `src/playerlist.*`, `src/waypoints.*`,
`src/parts.hpp`, `src/events.hpp`, `src/friends.*`, and the whole `app.*` integration.

## Research documents that landed

- `docs/port/maple-elements.md` — per-widget animation/layout notes.
- `docs/port/offsets-diff.md` — tea's offset tables contain **no** camera/humanoid/place-id data;
  tea v4 is a different build from ours (`fake_data_model` 0x8f59810 vs our 0x8F64F10) and its
  fake DataModel pointer lands inside our image, so a partial port silently resolves the wrong
  object. Do not adopt anything from it.
- `docs/port/maple-menu.md`, `docs/port/maple-movement.md`, `maple-chams.md`, `maple-silent-aim.md`,
  `maple-plumbing.md`, `maple-visuals.md`, `maple-system.md`, `maple-exploits.md`, `maple-luau.md`,
  `maple-protection.md`, `maple-fflags.md`, `maple-settings*`, `tea-executor.md`, `dumper.md`,
  `externalskid.md` — see the directory for whichever of these actually finished.

## Failure mode

36 of 50 spawned agents returned `Timed out waiting for response headers` or `ECONNRESET` before
producing output; the provider, not the task, was the limit. The slices above were finished locally
instead. Any agent slice listed as "by hand" has no agent authorship.

## Final build state

`cmake --build build --config Release` completes clean, `build/Release/roblox_external.exe`
(627200 bytes). Smoke test done: the overlay launches, survives menu open/close, and every rail tab
drew without a crash (captured screenshots of the ESP and Aimbot panels). Nothing has been attached
to a live Roblox client in this wave, so every game-dependent path is still unverified.

Two fixes made after the first successful link, both visible in the screenshots: the performance
panel now drops below the watermark instead of drawing over it, and key rows are live capture chips
whose hotkeys are suppressed while a capture is armed.

## Wave 2: build independence (2026-12-10, later)

User's client reported a build that was not `version-a6be0dc9d0dd480e`, so the table did not
apply. Everything below is by hand; no agents were spawned for this.

| file | what |
| --- | --- |
| `src/offsets_roblox.hpp` | values are `inline` variables now, plus `kActiveBuild` / `kTableSource` |
| `src/live_offsets.hpp`, `.cpp` | `offsets.live.ini` loader: exact build match, per-key range check, whole-file reject |
| `tools/rbxdump.cpp` | new `rbxdump.exe`: slot scan for the VisualEngine, class-name walk of the DataModel chain, read-back verification, writes the ini and a header |
| `offsets.live.ini` | table for `version-70bb79661b974de9`, transcribed from the Spectral Offsets dump the user supplied |
| `docs/port/build-70bb79.md` | field-by-field comparison of the two builds and what the dumper can/cannot re-find |
| `docs/reference/` | the two supplied headers, kept verbatim for later (`FFlags` is unused) |
| `src/game.cpp`, `src/app.cpp`, `src/game.hpp` | build check against `kActiveBuild`, `Table` row, new mismatch text, table source in the diagnostics dump |
| `CMakeLists.txt` | `rbxdump` target, ini copied next to the exe after build |

Build: `rbxdump.exe` and `roblox_external.exe` both link clean. Verified here: `rbxdump
--check-ini` applies the 47-key table for its own build, and refuses it when asked to check it
against `version-a6be0dc9d0dd480e`. `rbxdump` without a client exits 2 with the expected message.
The ini's values themselves have not been checked against a live `70bb79...` client — that is the
first thing to look at on the STATUS tab.

