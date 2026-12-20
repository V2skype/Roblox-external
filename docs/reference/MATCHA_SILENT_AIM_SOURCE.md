# Matcha silent aim - what the build actually contains

Reconstructed from the live image of `app.exe` (pid 10292, base `0x140000000`, size
`0x5c61000`) this session. Everything below is either read out of the image or measured;
nothing is carried over from another cheat or from memory of Matcha's UI labels.

There is **no source** in the process. What exists is compiler output, and this file is the
translation of the parts of it that can be read without ambiguity. Function starts were found
by walking backwards from a reference to the panel code, so they are the real starts, not
guesses.

## The pipeline, in order

| step | address | what it is |
|---|---|---|
| control globals | see table below | every silent-aim setting the panel writes |
| start of the tick | `0x1400ffd50` | the silent-aim targeting function, 1282 instructions, one of the largest in the image |
| part picker | `0x1400ff420` | draws the hit part from the four weight sliders |
| chance + spread | `0x140100498`..`0x140100558` | rolls hit chance, azimuth and spread magnitude |
| spread applied to the point | `0x14010057d`..`0x1401006ef` | deviates the camera-to-target direction |
| publish | `0x14010071d` | target point -> `0x1409caec8`, target part -> `0x1409cb968` |
| screen point | `0x1401007b0` | world-to-screen of that point -> `0x1409caef0` |
| consumed by | **not in plaintext** | see "the gap" |

## Control globals (this build)

Written by the panel function `0x1404351e0`; read by the tick above. Names are Matcha's own
ImGui labels, so a control can be traced to its address in the panel listing.

| control (label + id) | global | type | value in the image |
|---|---|---|---|
| `Enabled##s0` | `0x1409cb30e` | byte | 0 (also gated by `0x1409bf130`) |
| `Magic Bullet##s0` | `0x1409cb31b` | byte | 0 |
| `Sticky Aim##s0` | `0x1409cb31a` | byte | 0 |
| `Key##s0m` | `0x1409befa0` | int | magic-bullet key |
| `Distance##s1` | `0x1409bdd00` | int (studs) | 10000, clamped 1..10000 |
| `Hit Part##s1` | `0x1409cb348` | int | 0; **6** = tool/contents/handle mode, **7** = weighted |
| `Head %##shc` | `0x1409bdcf0` | float | 25.0 |
| `Body %##shc` | `0x1409bdcf4` | float | 25.0 |
| `Legs %##shc` | `0x1409bdcf8` | float | 25.0 |
| `Arms %##shc` | `0x1409bdcfc` | float | 25.0 |
| `Method##s1` | `0x1409bdd28` | int | 3 = `Legacy` (4 options on this build, 2 on some) |
| `Enabled##s2p` / `X##s2p` / `Y##s2p` | `0x1409cb31f` / `0x1409bdd38` / `0x1409bdd04` | byte / float / float | 0 / 1.0 / 1.0 |
| `Enabled##s2h` | `0x1409cb30f` | byte | 0 |
| `Chance##s2h` | `0x1409bdd10` | float (%) | 100.0 |
| `Min Spread##s2h` | `0x1409bdd14` | float (deg) | 30.0 stored, slider is 0..10 |
| `Max Spread##s2h` | `0x1409bdd24` | float (deg) | 80.0 stored, slider is 0..20 |
| `Enabled##s2f` / `Size##s2f` | `0x1409cb209` / `0x1409bdd1c` | byte / int | 0 / 250, clamped 1..1000 |

The method index selects from a four-entry array placed in the frame of the menu builder
(`0x14013b0d4`..`0x14013b10b`): `Legacy`, `Experimental`, `Redirection`, `Magic-Bullet`. The
six-name table at `0x140661d2c` (`Legacy, Memory, Velocity, Magic-Bullet, Redirection,
Experimental`) belongs to the older six-option list and is not what the combo on this build
indexes.

## The part picker, complete

`0x1400ff420` is small enough to translate in full. It is called from the tick, takes nothing
and returns the part index. Verified by following every branch in the listing
(`matcha_live/listings/silent_partweights.asm`, 57 lines):

```cpp
// Matcha's silent-aim hit part draw (0x1400ff420). Returns 0 = head, 1 = body,
// 2/3 = legs, 4/5 = arms, so the two-sided limbs carry their own index instead of a
// separate "side" flag.
int PickSilentHitPart() {
    const float total = head + body + legs + arms;   // 0x1409bdcf0..fc
    if (!(total > 0.0f)) return 0;                   // no weights -> head, never "no part"

    const uint32_t r = rand32();                     // call 0x1426e09b6
    const float roll = static_cast<float>(r) / 32767.0f * total;

    float acc = head;
    if (acc > roll) return 0;
    acc += body;
    if (acc > roll) return 1;
    acc += legs;
    if (acc > roll) return 2 | (rand32() & 1);       // 2 or 3: one leg at random
    acc += arms;
    if (acc > roll) return 4 | (rand32() & 1);       // 4 or 5: one arm at random
    return 0;
}
```

Two details worth keeping if you port this: the roll is scaled by `32767`, which is the
`rand()` upper bound Matcha uses, so the draw is `rand()/RAND_MAX * total`; and an all-zero
weight set falls through to the head rather than to an invalid part.

Our port (`src/parts.hpp`, `PickWeightedPart`) treats the four sliders as relative weights,
which produces the same distribution, and it too picks one side at random for legs and arms.

## Chance and spread, complete

`0x140100498`..`0x140100558`. This block only runs when `Enabled##s2h` is set; otherwise the
point is used exactly as computed from the part and the prediction.

```cpp
if (hit_chance_enabled) {
    const uint64_t now = tick_ms();                       // call 0x1422b4e6a
    if (now - last_roll > 100) {                          // cmp rcx, 0x64
        last_roll = now;

        // 1) chance: 0..99.99 against the chance slider
        const uint32_t r = rand32();                       // call 0x142650646
        const float roll = static_cast<float>(r % 10000) / 100.0f;
        miss_this_window = (roll >= chance);               // setae at 0x1401004f4

        // 2) azimuth: rand/32767 * 2*pi
        azimuth = static_cast<float>(rand32()) / 32767.0f * 6.2831855f;

        // 3) magnitude: uniform between Min Spread and Max Spread
        const float lo = min_spread;                       // 0x1409bdd14
        const float hi = std::max(min_spread, max_spread); // maxss at 0x140100531
        magnitude = lo + static_cast<float>(rand32()) / 32767.0f * (hi - lo);
    }
    if (miss_this_window && magnitude > 0.0f) {
        /* deviate the aim direction, 0x14010057d..0x1401006ef */
    }
}
```

The chance is therefore the share of shots that stay **exactly** on the chosen part: at 100 you
never deviate, at 0 you always deviate. The roll is 10 Hz, not per frame, so a burst of fire
keeps one deviation. Both constants are in the image: `100.0` at `0x140684f20` (the divisor that
turns `rand % 10000` back into a percentage) and `6.2832` at `0x140684d20` (the azimuth scale).

The deviation itself (`0x14010057d`..`0x1401006ef`) normalises `target - camera_position`, takes
the horizontal part, builds `sin`/`cos` of the azimuth (`0x14059129a` / `0x1405912be`), scales
both by the magnitude and mixes them back into the three components. I have **not** reduced that
to a closed formula - the mixing order is readable in the listing but I would be guessing at the
sign conventions if I wrote it out as one expression. What is certain is its effect: the aim
direction is perturbed by an angle of `magnitude` degrees at a random azimuth, so the shot lands
off the part by that much.

## What Matcha publishes, and the gap

At `0x14010071d`..`0x14010072f` the finished point is stored to `0x1409caec8 / 0x1409caecc /
0x1409caed0`, the target's part pointer to `0x1409cb968`, and at `0x1401007b0` the world-to-screen
result to `0x1409caef0`.

Those three stores had **no reader in plaintext `.text`** - `xref_scan` found the writer only,
and that earlier result was correct. The conclusion I drew from it was not: I treated the missing
reader as "the consumer is encrypted". The scan defaulted to `.text` and was never run over
`.<M$`, the 33 MB packed section that holds the rest of the code. Scanned properly (see the next
section), the reader is there and it is the only one in the image.

### Corrected page census: `0x140105000` was never ciphertext

The earlier claim that `0x140105000`-`0x140106000` are the encrypted pages and that the second
of them is "the concrete candidate for the consumer" is wrong for the first page, and the
reason is a bug in my own tooling. `encrypted_pages.txt` classified a page as cipher on entropy
alone, and this page measures 7.83 while being perfectly readable code - the entropy comes from
the jump tables and float pools packed between the instructions. Verified directly: the page
disassembles from `0x140105000` as `cmp qword [rip+0x8d01f6], 0` / `je` / `test rdi,rdi` /
`mov byte [0x1409d0af0], 1` and continues coherently.

`tools/dump_matcha.py` now requires a second signal: above the entropy threshold a page must
*also* fail to produce 0x200 bytes of valid x86 before it is called cipher. Re-running the dump
with that rule moved `.text` to 1479/1500 and reclassified 54 pages in `.<M$` as readable code
(5820/8179), so the old list was understating coverage in the data sections as well.

Of the 22 `.text` pages the old rule flagged, 21 are genuine: `0x1400c9000`, `0x1400ca000`,
`0x1400cc000`, `0x1400cf000`-`0x1400d6000`, `0x1400dc000`-`0x1400e4000` and `0x140106000`. They
yield 0-273 bytes of decodable code each. `0x140106000` decodes five instructions (`sahf`,
`mov eax, 0x6a6c1138`, ...) and then hits an invalid byte, so it is still genuinely unread.

`0x140105000` is the middle of a function that starts at `0x140103ed0` (found by walking back to
the last `ret` + padding run, cross-checked against seven call sites). Its shape: a 0xac8-byte
frame saving xmm6-xmm15, integer screen coordinates scaled by the viewport
(`mov ecx,[rbp+0x1c]; sub ecx,[rbp+0x14]`), then a loop that casts from a point built from a
rotating angle accumulator `0x1409d0ae8` (wrapped at 360 via `comiss`/`subss`), with sin and cos
at `0x14059129a`/`0x1405912be`, into `0x1400ff010`, which returns a 0x24-byte hit record (two
xmmwords plus a dword). It is a fan of raycasts driven by a per-frame rotation. Which feature it
belongs to is not established; what is established is that it does not read `0x1409caec8`, so it
is not the consumer either.

This is consistent with everything measured earlier: with silent aim on and firing, none of
mouse position, camera rotation, viewport or victim parts showed a write at 510 Hz-1 kHz, and
Matcha made no `WriteProcessMemory` / `NtWriteVirtualMemory` call in 120 s while
`GetAsyncKeyState` was hit 64 945 times in the same run.

### Corrected: the `{always` string is a keybind mode, not a payload

A second function, `0x140108bc0`, reads the silent-enabled byte and the gate. My first reading
of it was wrong and this paragraph replaces it: I called the stack literal `{always` a
"payload built at runtime". It is not. The literal is built so that the code can compare the
silent aim **keybind mode** against it.

What it actually does, in order:

1. `cmp byte [0x1409cb30e], 0` — silent aim enabled, and `cmp byte [0x1409bf130], 0` — the
   client gate;
2. `call 0x142414fb2`, then `or dword [rax+0x3b], 5` — sets two bits on the returned object;
3. builds the string `"always"` on its stack (`mov dword [rbp-0x58], 0x776c617b` = `{alw`,
   `mov dword [rbp-0x54], 0x00737961` = `ays`, then `lea r9, [rbp-0x57]` skips the `{`);
4. `call 0x1400feaa0(rcx = 0x1409bf120, out, ...)` which is an **enum to string** converter -
   its own listing settles it: value 0 -> `toggle`, 1 -> `hold`, 2 -> `always`, 3 -> `click`,
   anything else -> `none`;
5. compares that name against `"always"` and branches on the result.

So `0x1409bf120+4` is a keybind mode field, and this function decides what to do with silent aim
when the key is set to `always` rather than `hold`. With mode `always` it then calls
`0x140103ed0` — the function that reads `silent_distance` (`0x1409bdd00`) — and converts a tick
delta to a float, i.e. it drives the range/aim on its own schedule instead of reacting to a
key. That is a behavioural detail worth copying: Matcha keys have four modes, not two.

Two honest caveats. The bytes at `0x140108e4e`..`0x140108e51` (`a6 24 8c 00`) decode as
`cmpsb`, `and al, 0x8c`, which would clobber the flags the `jne` at `0x140108e52` tests, so that
run is either never executed or patched at runtime — I have not proven which. And a recursive
listing (`tools/dis_recursive.py`, new) reports **0 gaps** there, because those four bytes do
decode as valid instructions; a gap detector cannot catch decodable junk, which is exactly the
trap I fell into with the linear listing.

## The consumer, found: `0x14209ee8a` in `.<M$`

A full-section xref sweep of `.<M$` (8 target addresses around the vec3, `xref_scan.py` with
`--section ".<M$"`, ~9 minutes) returns exactly three references, all in one block:

```
0x14209ee8a  movss xmm7, dword ptr [rip - 0x16d3fca]   -> 0x1409caec8   target.x
0x14209eea1  movss xmm8, dword ptr [rip - 0x16d3fde]   -> 0x1409caecc   target.y
0x14209eebe  movss xmm6, dword ptr [rip - 0x16d3ff6]   -> 0x1409caed0   target.z
```

Listing: `matcha_live/listings/fn_14209_consumer.asm` (0x14209e88a onward, 799 lines). The
block is heavily obfuscated - every real instruction is followed by `jmp +0` decoys and junk
instructions that never execute - so read it by the arithmetic, not line by line.

What it does, instruction by instruction, with the constants resolved:

1. `xmm11` is loaded from `0x140686960`, which holds four copies of `0x80000000` (`-0.0f`), so
the `xorps xmm7, xmm11` after each subtraction flips the sign of the lane.
2. Each component is subtracted against a 12-byte vector at `[rbp-8], [rbp-4], [rbp+0]` - eye or
   local position, `x/y/z` in that order. Combined with the mask above, the delta is
   `local - target`, not `target - local`.
3. The three squares are summed and `sqrtss`'d (`ucomiss` against zero, negative input diverted
   through `call 0x1429acb68`). If the length is non-zero each component is divided by it, and a
   second pass builds another triple (`xmm11/xmm9/xmm10`) from `xmm7/xmm8/xmm6` scaled by
   `xmm12` and `xmm14`, then normalizes that one too. `xmm12` is `0.01f` (loaded from
   `0x140684694`), `xmm13` is `3.0f` (`0x140684c04`); where `xmm14` comes from I have not found -
   it is not loaded anywhere in the 0x1200 bytes before the block, so it arrives from the caller.
4. `mov ecx, [0x1409bf45c]` (= 0x178) then `add rcx, [0x1409ccd38]` (zero in the file, filled at
   runtime) builds a handle, and `call 0x140098500` resolves it against `0x1409d3a58`. The result
   in `rax` is tested for null; if it is null the whole tail is skipped.
5. On success it fills 0x24 bytes at `[rbp+0x60]`: float `xmm11`, dword 0, float `xmm7`, float
   `xmm9`, float `0.01f` (`mov dword [rbp+0x70], 0x3c23d70a`), float `xmm8`, float `xmm10`,
   dword 0, float `xmm6` - i.e. two vec3s with a 0.01 in the middle slot.
6. `call 0x1422d9ff0(rdx = &[rbp+0x110], 0x10)` writes 0x10 bytes of scratch.
7. `call 0x140475430(rcx = [0x1409d3a58], rdx = object + 0xb0, r8 = &record, r9d = 0x24)`.

That last call is where static reading stops. `0x140475430` is a 3-instruction stub
(`mov r10, rcx` / `movzx eax, word [0x1406f9002]` / `jmp qword [0x1406f9014]`) and sits in a run
of identical stubs at `0x140475430`..`0x1404754a0`, each reading a different word from `.data`
and jumping through the same pointer. Both cells are runtime-initialised, so the real callee
cannot be named from the file.

### The screen point is read by the same consumer

A second sweep of `.<M$` for the other two outputs finds two more reads, both in the same
function about 0x200 bytes later:

```
0x14209f687  mulss xmm7, dword ptr [rip - 0x16d479f]   -> 0x1409caef0    screen.x
0x14209f696  mulss xmm6, dword ptr [rip - 0x16d47aa]   -> 0x1409caef4    screen.y
```

Both are multiplied in place (the factor is in `xmm14`/`xmm12` territory, not resolved), then
packed into one 64-bit value - `unpcklps xmm7, xmm6` / `movq rdx, xmm7` at `0x14209f7c4` - and
handed to `0x140109b30`, which is an `invoke(handle, u64)` helper:

1. rejects `handle - 1 > 0x7ffffffffffe`;
2. loads the instance global `0x1409d3a58` and calls `0x1426471a4` with a 0x10-byte descriptor
to check that the member exists;
3. if it does, `call 0x140475430(rcx = [0x1409d3a58], rdx = handle, r8 = &payload, r9d = 8)` -
   the same runtime dispatch stub, with the two floats as an 8-byte payload.

The part pointer `0x1409cb968` is still written and never read anywhere in `.text` or `.<M$`.
So the picture is: the tick publishes three outputs, one consumer takes the target point and the
screen point and passes both into Matcha's own object bridge, and nothing in the image reads the
part pointer.

So the chain is: writer `0x14010071d` (verified) -> cached vec3 `0x1409caec8` -> this consumer,
which turns it into a normalized direction from the local position and hands it, plus a 0.01
step and the resolved object at `+0xb0`, to a call that only exists at runtime. Naming the
feature needs one dynamic step (see below); the arithmetic above is readable and can be ported
directly if we want Matcha's exact direction instead of aiming at the raw point.

## Debug attach is not an option on this build

Before the section sweep I tried the hardware read-breakpoint route with a new tool,
`tools/read_watch.py`. It works - `--selftest`-style check on a child process: attach, DR0 with
RW=11/LEN=8, per-thread hit budget, listing with the accessing instruction marked (it correctly
picked `mov r8, qword [rcx]` with `rcx` = the watched address). Against Matcha it does not work:
attaching to pid 15524 armed 110 threads, and the target **exited by itself** about a second
later. `DebugActiveProcess` succeeded, the Application log shows no crash record and no WER
event, so the process ended through its own `ExitProcess` path - anti-debug, not a fault. The
DR7 reserved bits, the 110 context writes and the plain `BeingDebugged` flag are all candidates
and I did not separate them, since the test costs a Matcha launch each time.

Practical consequence: a Win32 debugger cannot be used against this build. `tools/read_watch.py`
stays in the toolbox for targets that tolerate it, and everything else should be derived from
the image, which is what the section sweep above does.

## How to continue without guessing

1. The consumer is found (`0x14209ee8a`, section `.<M$`); what is still unknown is the callee
   behind `0x140475430`. Resolve it at runtime instead of by attach: read `qword [0x1406f9014]`
   and `word [0x1406f9002]` from the live process with `ReadProcessMemory` once the feature has
   run, then disassemble the target it points at. That needs no debugger and no code patch.
2. In IDA on `matcha_live/app.exe.rebuilt.exe`, `0x1400ffd50` is the function to read; its call
   graph is the whole feature.
3. Our own silent aim does not need that consumer: we write to the client's own structures, so
   the port below applies the same chance and spread to the point we already write.

## The state record the silent aim publishes into the engine

Reading the tick's callees answers the question the runtime stub raised: what does Matcha
actually hand to the game? Two functions do nothing but fill and broadcast one global record.

### The record

`0x1409cae18`, 0x30 bytes, is `{vec3 P; u32 validP; vec3 V; u32 validV; vec3 A; u32 validA}`.
Captured live values in the image (`matcha_live/image.bin`), which is the strongest evidence the
record is real and in use:

```
0x1409cae18  {-17.06, 4.489, 174.8}  valid=1   0x1409cae28  {-69.15, 0.0874, 68.88}  valid=0
```

### The broadcast

`0x1400fecb0` fills the record from its stack arguments (`[rsp+0x60]`, `[rsp+0x68]`..`[rsp+0x80]`)
and then, for each of **five** slots, does the same guarded call:

```cpp
// slot i (stride 0x30): enabled byte at 0x1409cad48 + i*0x30, target address at 0x1409cad40 + i*0x30
if (slot_enabled && address && handle)                   // handle = [0x1409d3a58] = a handle to Roblox
    NtWriteVirtualMemory(handle, address, &record, 0x30, &written);   // 0x140475430, arg4 = 0x30
```

`0x1400fee90` is the same function with a zero record: it `xorps xmm0, xmm0` and
`movups [0x1409cae18] / [0x1409cae28] / [0x1409cae38], xmm0`, then broadcasts. In other words it
is the **reset**: tell every subscribed property that position, velocity and acceleration are
all zero and invalid. This is what a feature calls when it stops, so nothing is left applying a
stale velocity to the part.

The five names are runtime-interned handles (the qword at `0x1409cad40` was `0x1fdc7250000` at
dump time, not a pointer into the image), so their spelling cannot be read offline; the record
layout can. `0x140475430` is called from **358 sites in `.text`**, so it is Matcha's universal
engine-write primitive, not something silent-aim specific.

`0x1400a25xx` (the block that zeroes the same three vec3s at `0x1400a2633`) is a second reset
path - it clears the record during startup/teardown before any property is registered.

### The self-weapon filter in the tick (`0x1400ffd50`)

`tools/fn_profile.py` on the tick reports these string anchors, in this order:

| string | address | first use |
|---|---|---|
| `Handle` | `0x14065c9fc` | `0x14010007b` |
| `Tools` | `0x14065c9e4` | `0x140100239` |
| `Model` | `0x140659b4c` | `0x140100280` |
| `Crossbow` | `0x14065c9f0` | `0x1401002f5` |
| `Bow` | `0x14065ca24` | `0x140100353` |

Each of the first three is copied into an SSO `std::string` on the stack (16-byte buffer, then
`[r8+0x10] = length`, `[r8+0x18] = 0xf` capacity, then a 4-byte + remainder copy, which is exactly
how MSVC builds a short string) and passed to `0x140186240`. `Crossbow` and `Bow` are compared
with an 8- and a 3-byte `memcmp`-style call (`0x14058fa00`, `r9d` = length).

The behaviour is therefore: the silent-aim tick looks up the local player's `Tools` entry, walks
to its `Model`, then its `Handle`, and branches on whether that tool is a `Crossbow` or a `Bow`.
Those two are the projectile weapons in the game - the tick treats them differently from
hitscan tools, which is the self-hit / own-projectile exclusion. Before this, the only known
self-filter was the team and visible check in the panel.

## Captured live values (proof the pipeline runs)

The image contains the last values the tick published:

```
0x1409caec8  {-19.18, 4.492, 176.9}  valid=1     <- the target point
0x1409caef0  {1033.0, 510.9}                     <- its screen point
```

Both are consistent with a single frame: a world position near the origin region and a screen
position inside a 1920x1080 viewport. The `valid` dword right after the vec3 is the third thing
the publisher writes, and it is set - which means the consumer's `test` on it is not dead code.

## The last hop, resolved against a live process

The consumer at `0x14209ee8a` used to end in an unnamed "runtime dispatch". It no longer does:

* `[0x1406f9014]` is not a function pointer in `app.exe` at all. Live it is `0x7ff807595d92`,
  which is `ntdll+0x165d92` - the `0f 05` (`syscall`) instruction inside ntdll's own stub.
* `0x140475430` reads a syscall number from `0x1406f9002` and jumps there with `r10 = rcx`. That
  cell holds `0x3a`, which the local ntdll resolves to **`NtWriteVirtualMemory`**;
  `0x140475420` reads cell 0 = `0x3f` = **`NtReadVirtualMemory`**.
* `[0x1409d3a58]`, passed as the handle, held `0xd58`. Duplicating it out of `app.exe` yields a
  handle owned by **pid 6008 = `RobloxPlayerBeta.exe`**.

So the consumer's tail is, concretely,
`NtWriteVirtualMemory(handle_to_roblox, address, &record, 0x24, &written)`, executed as a raw
syscall. The same goes for the five-slot broadcast, which writes the 0x30-byte part record with
`r9d = 0x30`.

The full table lives in `MATCHA_CODE_MAP.md` ("How Matcha touches the game") and is reproduced
by `python tools/matcha_syscalls.py`, which resolves every cell against the running machine's
ntdll instead of a hardcoded list.

## What was ported into `roblox-external`, and what could not be

Ported, each one verified against the addresses above:

1. **The transport.** `src/syscall.*` builds `mov r10, rcx ; mov eax, <ssn> ; syscall ; ret` in a
   page it owns and calls the services through it - the same three instructions as
   `0x140475420` / `0x140475430`. The service numbers are read from the running ntdll's own export
   stubs instead of hardcoded; on this machine they resolve to `0x3F` (`NtReadVirtualMemory`) and
   `0x3A` (`NtWriteVirtualMemory`), the same two numbers measured in Matcha's cells 0 and 1.
   `tools/syscall_selftest.cpp` (built by `tools/selftest/CMakeLists.txt`, run on 2026-12-13)
   proves a round trip through the stub and that a write to address 1 is refused.
2. **The keybind modes.** `silent_key_mode` = 0 toggle, 1 hold, 2 always, 3 click, in the order
   `0x1400feaa0` prints. `always` keeps the behaviour our pin had before and stays the default.
3. **The part draw.** `parts::PickWeightedPart` now does `rand()/32767 * total` and the
   compare-and-accumulate chain of `0x1400ff420`, with a separate roll for the side of a limb.
4. **The chance draw.** `rand() % 10000 / 100.0f` compared with `setae` (miss at or above the
   chance), unchanged 100 ms throttle.
5. **The projectile-name check.** `Game::LocalToolName()` walks the local character for a child
   whose class is `Tool` and returns its name; silent aim stands down while it reads `Bow` or
   `Crossbow`.

Not ported, with the reason:

* **The write target.** Matcha's consumer resolves an object through `0x140098500` from the
  constant `0x178` plus `[0x1409ccd38]` and writes a 0x24-byte record at `object + 0xB0`; the
  five broadcast slots write a 0x30-byte `{P, validP, V, validV, A, validA}` record. Both
  identifiers are runtime values and the object identity behind them is unread, so copying the
  address would be a guess. Our writer keeps writing the fields we have verified on this build
  (MouseService.MousePosition, Camera.Viewport, camera CFrame) - now over Matcha's transport.
* **The 0x24-byte record layout.** Read as two normalized vectors plus a 0.01 constant, but the
  field it lands in is unknown, so encoding it would be invention, not a port.
* **`silent_smoothing`.** Matcha writes a final point, not a curve; our silent path also writes a
  point, so there is nothing for a smoothing value to do.

## False alarm, kept as a warning

A block at `0x1400ffe72` inside the tick looks impossible (`mov eax, 0xd0958d48` followed by
`add byte [rax], al`) and I briefly read it as byte tampering. It is not: the live bytes match
the image exactly, the page is `PAGE_EXECUTE_READ` and never changes, and the branch that would
reach it is guarded by `cmp dword [0x1409d0aec], 6 / jne 0x1400fff3b` with that global measuring
**0**, so the junk is never executed. It is anti-disassembly dead code. The reasoning is in
`MATCHA_CODE_MAP.md` under the correction heading; no address in these documents shifts because
of it.

## Live confirmation of the five slot writes (2026-12-13, pid 36392)

Measured against the running instance, not read from the notes. Three facts, one of which
changes how useful that record is for a port.

**The broadcast code, confirmed instruction by instruction.** `0x1400fecb0` is five fully inlined
copies of the same block, not a loop. Each one is:

```asm
cmp  byte ptr [0x1409cad48 + i*0x30], 0   ; jz skip
mov  rdx, qword ptr [0x1409cad40 + i*0x30] ; jz skip   (target address)
mov  rcx, qword ptr [0x1409d3a58]          ; jz skip   (handle)
lea  r8,  [0x1409cae18]                    ; the 0x30-byte record
mov  r9d, 0x30
call 0x140475430                           ; NtWriteVirtualMemory(handle, address, record, 0x30, &written)
```

So the slot layout in the earlier note is right: `+0x00` address, `+0x08` enabled byte, stride
`0x30`, base `0x1409cad40`, record buffer `0x1409cae18`.

**What those addresses actually are.** All five slots hold the *same* address,
`0x2a0bb820000`, with `enabled = 1`. `VirtualQueryEx` on that address inside Roblox returns
`alloc=0x2a0bb820000 size=0x1000 state=COMMIT type=MEM_MAPPED prot=RW`, and the page reads as
zeros. It is a **mapped section view**, not a game field: nobody in Roblox allocated it as a
property, and nothing about the address is engine-owned. Matcha writes its position/velocity/
acceleration record into shared memory it mapped into the client itself.

Consequence for the port: this record must **not** be copied. Writing it from a different tool
would write into Matcha's own mapped page, which no game code reads, so it would be motion without
effect. The aim write that matters is still the 0x24-byte record at `object + 0xB0` from the
consumer at `0x14209ee8a`.

**The one input that only exists while aiming.** `[0x1409ccd38]` has exactly one writer in
`.text`, `0x140100a95`, and that store is inside the silent-aim tick (`0x1400ffd50`). While the
feature is enabled but not aiming on a target, it measures **0**; the published point
`0x1409caec8` is `(0, 0, 0)` with `valid = 1`, and the state record is all zeros with all three
flags clear. So a single read of that global is worthless: the consumer's object lookup is
`0x178 + [0x1409ccd38]`, and the base is per-frame state. It has to be sampled while the feature
is actually engaged.

Two tools exist for that, both read-only (`OpenProcess(PROCESS_VM_READ)` only, no writes, no
attaches):

* `tools/matcha_write_target.py` — one-shot dump of every input, control and output, plus the
  slot table, plus the first 0x60 bytes at each slot target read out of Roblox, with every address
  classified as module-relative or unbacked.
* `tools/matcha_aim_watch.py` — polls `[0x1409ccd38]`, the published point and the record, logs
  every change, and the moment the base becomes non-zero it resolves `0x178 + base` in Roblox and
  checks `+0xB0` for the 0x24-byte record, including the `0x3c23d70a` (`0.01f`) marker that sits in
  its middle slot.

## The slot record is written continuously and referenced by nothing (2026-12-13, session 2)

Second live capture, same instance family (`app.exe` pid 36392, Roblox pid 6008, silent aim on,
method `Magic-Bullet`), this time while the user actually fired. The question was no longer
whether the broadcast runs — it was whether anything in Roblox reads the page it lands in.

**The broadcast runs constantly.** `matcha_live/aimwatch3.log`: 6,516 distinct writes to the slot
target in 186 s, i.e. one record per engagement frame, decoded straight out of Roblox's memory as
the expected 0x30 layout. Example line, with the big-endian-looking bytes unpacked:

```
62b5c841 5de56044 c6586dc2 01000000 | 0a75b1c2 6096cec1 a6975642 00000000 | (rest zero)
P=(25.089, 899.584, -59.337) validP=1   V=(-88.729, -25.823, 53.648) validV=0   A=(0,0,0) validA=0
```

So the write path, the handle, the record layout and the slot semantics are all confirmed
live. No guess remains in that half of the picture.

**The slot address is per engagement, not per launch.** It was `0x2a0bb820000` in the first
capture and `0x2a0b7a40000` in the second, and in the second run only slot 0 had `enabled = 1`
while slots 1–4 held address `0x0`. Any tool that reads the slot table has to re-read it, never
cache it.

**Nothing in Roblox points at it.** `tools/ptr_scan.py --pid 6008 --target 0x2a0b7a40000`
scanned 3,205.8 MB of every committed readable region in the client (no 64 MB region cap) and
found **0 hits**. The scanner was validated in the same terms on the same value: against
`app.exe` it returns exactly one hit, `0x1409cad40` = `app.exe+0x9cad40`, which is slot 0's address
field. A pointer scan that finds the value where it provably exists and finds nothing where the
page provably exists is evidence, not a silent failure.

**What the page is.** `GetMappedFileNameW` on it returns nothing (no name, last error 0) and the
allocation base equals the address, so it is an anonymous pagefile-backed section mapped into
Roblox — not a file-backed view, not an engine allocation.

**There is no injected image that could be the reader either.** A census of every committed
`MEM_PRIVATE` executable region ≥ 4 KB in Roblox (19 of them) shows only Windows artefacts —
`0xcccccccc` int3 filler (CFG/JIT placeholders), CFG metadata pages, one random-key page — and
no `MZ`/PE header anywhere. So the "Matcha mapped a private module into the client" theory that
would explain a hidden consumer does not hold on this build.

**Conclusion, and the correction it forces.** The 0x30 record is a write into Matcha's own mapped
page that no game code has a pointer to. It therefore cannot be the mechanism by which the silent
aim lands shots, and the earlier note's line that "the aim write that matters is still the 0x24-byte
record at `object + 0xB0`" is not what this path does — the `0x178 + [0x1409ccd38]` lookup never
executed at all: that global measured **0 in every one of the 6,516 samples**, across the whole
session, while the broadcast was firing.

What this means for the port: not copying the slot record was right, but for a better reason than
"the object is unread". The record has no consumer on this build. The real mechanism of Matcha's
hit registration is still unidentified and must be found by observation — a before/after diff of
Roblox's writable private pages across a firing burst — rather than by following this code path
further.

## The final write, decoded statically (no live process needed)

Everything below is read out of `matcha_live/image.bin` at rest. No attach, no play session,
no runtime sample. This closes the last structural gap: the destination of the silent-aim write
is **no longer an unknown address**, it is a computed one, and the record is a 3×3 float matrix.

### The chain, instruction by instruction

At `0x14209f08a`, inside the consumer:

```asm
014209f08a  mov  ecx, dword ptr [0x1409bf45c]      ; constant cell, low dword = 0x178
014209f094  add  rcx, qword ptr [0x1409ccd38]      ; base instance (0 at rest)
014209f0a0  call 0x140098500                       ; ReadPtr(base + 0x178) -> rax
014209f0a5  test rax, rax
014209f0a8  je   0x14209f22f                       ; no primitive -> skip the write
014209f0ad  ...                                    ; build the 9-float record at [rbp+0x60]
014209f12d  mov  ebx, dword ptr [0x1409bf3f0]      ; constant cell, low dword = 0xB0
014209f137  lea  rbx, [rbx + rax]                  ; destination = primitive + 0xB0
014209f140  lea  rax, [rbx - 1]
014209f14b  cmp  rax, r14
014209f153  ja   0x14209f22f                       ; destination not a valid address -> skip
014209f159  mov  rcx, qword ptr [0x1409d3a58]      ; duplicated Roblox handle
014209f22f  ...
014209f206  mov  r9d, 0x24                         ; size = 0x24
014209f211  lea  r8,  [rbp + 0x60]                 ; source = the record
014209f220  mov  rdx, rbx                          ; destination = primitive + 0xB0
014209f22a  call 0x140475430                       ; NtWriteVirtualMemory(handle, dest, rec, 0x24, &status)
```

**What `0x140098500` actually is.** It is 45 bytes long, not the "object resolver" it was
described as. Its whole body is:

```asm
0140098500  lea  rax, [rcx - 1]
0140098516  movabs rcx, 0x7ffffffffffe
0140098520  cmp  rax, rcx
0140098523  jbe  ok            ; 0 and > 0x7fffffffffff are rejected
0140098525  xor  eax, eax ; ret
ok:
014009852d  mov  rcx, qword ptr [0x1409d3a58]      ; handle
0140098530  ...  mov qword [rsp+0x30], rbx (the address), qword [rsp+0x38] = 0
014009854d  call 0x14289a525                      ; runtime thunk (obfuscated block)
0140098565  test dl, dl ; je 0x140098595         ; read failed -> return 0
0140098569  mov  rcx, qword ptr [0x1409d3a58]      ; handle
0140098570  ...  r9d = 8, r8 = &out, rdx = address
0140098590  call 0x140475420                       ; NtReadVirtualMemory(handle, address, &out, 8, &status)
0140098595  mov  rax, qword ptr [rsp + 0x58]       ; return the qword
```

So it is `uint64_t ReadPtr(uint64_t roblox_address)`: validate the address, read 8 bytes at it
through the duplicated handle using the raw-syscall stub, return the value. The silent aim's
"object resolution" is therefore a plain pointer read inside the client, not a lookup in a
Matcha-side table.

### The destination, in one line

```
dest = ReadPtr( [0x1409ccd38] + 0x178 ) + 0xB0        ; guarded against 0 and against a bad address
```

### Where `[0x1409ccd38]` comes from — also static

Single writer, `0x140100a95`, inside the tick's own dispatch. The block before the store shows
what it is:

```asm
0140100a4a  cmp  r9, 0x6c3bd32                  ; dispatch hash
0140100a51  jne  0x140100aa1
0140100a5c  xorps xmm0, xmm0 ; movups [r8], xmm0 ; zero a 32-byte std::string
0140100a63  mov  qword [r8 + 0x10], 4           ; size = 4
0140100a6b  mov  qword [r8 + 0x18], 0xf          ; capacity (SSO)
0140100a73  mov  dword [r8], 0x74726150          ; "Part"
0140100a7a  mov  byte  [r8 + 4], 0
0140100a7f  lea  rdx, [rbp + 0x90]
0140100a86  lea  rcx, [rip + 0x8d3173]          ; 0x1409d3c00, the instance root
0140100a8d  call 0x140186240                     ; child lookup by name
0140100a92  mov  rcx, qword ptr [rax]            ; the resolved instance
0140100a95  mov  qword ptr [0x1409ccd38], rcx    ; <-- the base
```

So the base is **an instance found by the name `Part`** through a child lookup, cached in a
global. That is why it reads 0 whenever the game has not yet handed Matcha something called
`Part` — the tick never got a base, so it never reached the read at all. Not "per-frame state",
as the earlier note said: a name-keyed cache, filled by the dispatch and only then usable.

### The record: nine floats, laid out as a 3×3 matrix

The 0x24 bytes at `[rbp+0x60]` are written by an interleaved run of `movss` / `mov dword`:

| offset | value written | note |
|---|---|---|
| +0x00 | `xmm11` | float |
| +0x04 | `0` | zero lane |
| +0x08 | `xmm7` | float |
| +0x0c | `xmm9` | float |
| +0x10 | `0x3c23d70a` | **0.01f** — the marker identified earlier |
| +0x14 | `xmm8` | float |
| +0x18 | `xmm10` | float |
| +0x1c | `0` | zero lane |
| +0x20 | `xmm6` | float |

As three vectors that is `(xmm11, 0, xmm7)`, `(xmm9, 0.01, xmm8)`, `(xmm10, 0, xmm6)` — six
independent floats plus a constant and two zero lanes, which is the shape of a rotation basis
written into a 36-byte matrix slot, not of a point and not of a velocity. **I am not naming that
field**: `primitive + 0xB0` being a matrix slot is consistent with what the layout looks like,
but nothing in the image proves which engine field sits there, and the honest label stays
"36 bytes at `ReadPtr(base + 0x178) + 0xB0`".

### What this changes

The earlier conclusion "the write target cannot be named without a live sample" is superseded.
The target is now a formula over one cached instance pointer; the only runtime input left is
which object the name `Part` resolves to, and the write only ever happens when that is non-zero.
For a port, that means the equivalent path can be built against our own resolved character part
— but `+0x178` and `+0xB0` are Matcha's numbers on this build and would have to be re-measured
against the fields we already use, so nothing was changed in `src/` on the strength of this.
