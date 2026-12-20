# Matrix — reverse-engineering notes

Source: `C:\Users\janos\Downloads\newv3uimatrixwithpatch_1786513862`
Analysed: static only. Matrix was **not running** during this pass, so every
address below comes from the on-disk image, not from a live process.

Everything in this file is either measured from those files or explicitly
marked as unverified. Nothing here is guessed.

---

## 1. Package layout

| file | size | what it is |
|---|---|---|
| `newuiv3.exe` | 36,864 | launcher. Real PE32+, `requireAdministrator`, imports only `KERNEL32`/`ntdll` (`LoadLibraryA`, `GetProcAddress`, `Sleep`) — resolves everything else dynamically |
| `version.dat` | 19,404,288 | encrypted payload = the actual cheat (PE32+ x64) |
| `configs\*.cfg` | — | user configs, plain text (`RBXAI` key/value format) |
| `scripts\*.lua` | — | user Luau scripts (game-specific, not Matrix code) |
| `_license.dat` | 48 | key `3hpu0b-gupe6b-...` |
| `mcp.session.json` | — | `http://127.0.0.1:51423/mcp` — the app runs a local MCP server |
| `6e9e2d16.dat` | 1 | marker, content `1` |

Launcher strings are encrypted at rest: apart from a progress format
`{d:>3}% ({d} / {d} KB)` only `tos_marker_v1` and `AfdOpenPacketXX` are
readable. `AfdOpenPacketXX` is the classic AFD-based packet-capture primitive,
so the launcher most likely also hooks network traffic, not just starts the app.

## 2. Payload decryption — solved

`version.dat` is XORed with a position-dependent key:

```
plain[i] = cipher[i] ^ ((i & 0xFF) ^ 0x3F)
```

Verified: byte 0 → `'M'`, byte 1 → `'Z'`, byte 2 → `0x90`, and the result
parses as a valid PE32+ with eight sections. No key material is needed and
nothing is lost — the decode is lossless and complete.

## 3. Decoded image

Base `0x180000000`, size `0x1438000`, entry RVA `0x9A9958`, machine `0x8664`.

| section | RVA | vsize | raw | rawsize | notes |
|---|---|---|---|---|---|
| `.text` | `0x1000` | `0xA3E890` | `0x400` | `0xA3EA00` | 10.7 MB of plaintext x64 code |
| `.rdata` | `0xA4005B` | `0x5217C8` | `0xA3EE00` | `0x521800` | strings, embedded driver. VA is 1 byte higher than the bytes actually sit — expect a ±1 bias when resolving pointers |
| `.data` | `0xF62000` | `0x1B8704` | `0xF60600` | `0x7A00` | mostly virtual-only (runtime initialised) |
| `.pdata` | `0x111B000` | `0x9F168` | `0xF68000` | `0x9F200` | exception data |
| `.fptable` | `0x11BB000` | `0x100` | `0x1007200` | `0x200` | |
| `.glk5s` | `0x11BC000` | `0x26710F` | `0x1007400` | `0x267200` | 2.5 MB of plaintext code, random-looking section name |
| `.rsrc` | `0x1424000` | `0x1E0` | `0x126E600` | `0x200` | |
| `.reloc` | `0x1425000` | `0x12DA8` | `0x126E800` | `0x12E00` | |

Entropy of `.text` is 5.67 and it starts with a normal prologue
(`sub rsp,0x28; lea rcx,[rip+…]; call …`), so the code is **not** packed.
Unlike Matcha, there is no page-by-page decryption: the whole payload is
recovered with the XOR above.

## 4. Architecture: Luau + native primitives

Matrix embeds **Luau** (`"$Luau: Copyright (C) 2019-2024 Roblox Corporation $"`,
`luau.org`) and executes scripts inside its own process. Features are exposed
to those scripts as a fixed set of native methods, registered in one table in
`.rdata` around RVA `0xA6DBA0`.

Method names (exact, with their VA in the decoded image):

| name | VA | likely role |
|---|---|---|
| `Brain.hybrid` | `0x180A6DB3B` | hybrid engine entry |
| `Brain.retryHybrid` | `0x180A6DB47` | re-attach |
| `Brain.requestPatch` | `0x180A6DB59` | patch request |
| `Brain.undoPatch` | `0x180A6DB6B` | patch rollback |
| `rbx.luau` | `0x180A6DB8B` | Luau bridge namespace |
| `SetHitbox` | `0x180A6DB9B` | hitbox manipulation |
| `SetRoot` | `0x180A6DBA5` | set root part |
| `SetRootVel` | `0x180A6DBAD` | set root velocity |
| `SetAssemblyVelocity` | `0x180A6DBBB` | assembly velocity write |
| `HoldAssemblyVelocity` | `0x180A6DBD1` | continuous velocity hold |
| `MoveSpeed` | `0x180A6DBF7` | speed change |
| `MoveNoClip` | `0x180A6DC03` | noclip |
| `MoveFlight` | `0x180A6DC13` | fly |
| `MoveUpright` | `0x180A6DC23` | upright force |
| `MoveSpin` | `0x180A6DC33` | spin |
| `Brain.moveTo` | `0x180A6DC43` | path to position |
| `MoveJump` | `0x180A6DC53` | jump |
| `MoveMouse` | `0x180A6DC5B` | mouse movement |
| `Click` | `0x180A6DC6E` | click |
| `HoldFire` | `0x180A6DC7B` | hold fire |
| `ClickKey` | `0x180A6DC85` | click a key |
| `Brain.inputPulse` | `0x180A6DC9B` | input injection |
| `SetSilent` | `0x180A6DCB3` | silent aim |
| `SetAim` | `0x180A6DCC1` | aimbot |
| `SetTrigger` | `0x180A6DCCB` | triggerbot |
| `Draw` / `Drawing` / `Image` | `0x180A6DCDB`… | overlay drawing |
| `WalkSpeed`, `Health`, `CanCollide`, `Position` | `0x180A6DD40`… | instance field writes |

Practical consequences:

- Silent aim, aimbot and triggerbot are **one native call each**. `SetSilent`
  is the function our own tool has been hunting by memory-watching — in Matrix
  it is a deliberate exported primitive, so its implementation is directly
  findable by xref from `0x180A6DCB3`.
- `SetRootVel` / `SetAssemblyVelocity` / `HoldAssemblyVelocity` are the
  velocity-based methods Matcha lists but Matrix exposes as raw primitives:
  the cheat does not rotate your camera, it sets the assembly velocity so the
  shot resolves onto the target. That matches the measurement on Matcha where
  no mouse or camera field ever changed.
- `Brain.hybrid` / `requestPatch` / `undoPatch` is a patch manager: code
  patches are requested and rolled back through a broker instead of being
  written permanently.

## 5. Embedded kernel driver (BYOVD)

Inside `.rdata` at file offset `0xEA7220` (VA `0x180EA847B`) there is a second
PE32+ image, extracted to `matrix_live/Nal_ea7220.bin`:

- base `0x10000`, size `0x5D4000`, entry `0x5D2200`
- imports `ntoskrnl.exe`, `HAL.dll`
- device names: `\Device\Nal`, `\??\Nal`, `\DosDevices\Nal`
- IOCTLs dispatched (measured as compare immediates in its `.text`):
  `0x80862007`, `0x8086200B`, `0x8086200F`, `0x80862013`
  (decoded: device type `0x8086`, functions `0x801`–`0x804`, `METHOD_NEITHER`, no access bits)
- functions: `NAL_KMMEMCPY_FUNCID`, `NAL_KUMEMCPY_FUNCID`, `NAL_KMEMSET_FUNCID`,
  `_NalWinGetUserAddress` (MDL + `MmMapLockedPagesSpecifyCache`),
  `NalUnmapAddressEx`, `_NalAllocateMemoryNonPaged` (`MmAllocateContiguousMemory`),
  registry access (`ZwOpenKey`, `ZwEnumerateValueKey`), `MmMapIoSpace`
- version resource claims **Intel Corporation / `iQVW64.SYS` 1.03.0.7** and the
  PDB path is `…\nal\src\winnt_wdm\driver\objfre_wnet_AMD64\amd64\iqvw64e.pdb`

So it is a recompiled/renamed copy of Intel's `iqvw64e.sys` — the well-known
vulnerable driver used for BYOVD, providing arbitrary kernel memory read/write.
That is how Matrix reaches the Hyperion-protected client without usermode
injection.

Not verified: whether the copy in `.rdata` is byte-complete enough to load (its
`.data` is only `0x200` bytes on disk against a `0x5C9EC0` virtual size), and
which IOCTL performs the actual user→kernel copy. The `_FUNCID` strings suggest
a function-id word in the input buffer in addition to the IOCTL code.

## 6. What is obfuscated

- UI labels: `silent`, `Silent`, `SetSilent` are the only feature words in
  plaintext. `aimbot`, `triggerbot`, `freecam`, `teleport`, `spectate`,
  `desync`, `ESP`, `Magic-Bullet` appear **zero** times. Config keys from
  `configs\_global.cfg` (`screenProof`, `espLayout`, `radarRange`, `mascot`,
  `hudVisible`) appear zero times either. So Matrix encrypts its UI/config
  strings at rest — that is why the readable surface is only the engine layer,
  the Luau API and the driver.
- `_global.cfg` itself is a literal in `.rdata` (`0xA6CD48`), together with
  file dialogs (`.cfg`, `*.ttf;*.otf`, `Shared scripts (*.rbxs)`), times
  (`%llus ago`, `yesterday`) and the version tag `v3.1804`.

## 6a. Where the binding code lives

A capstone sweep of `.text` + `.glk5s` for RIP-relative references into the
name block found the register/bind cluster at **`0x1801C6F00`–`0x1801E2000`**:

| code address | references |
|---|---|
| `0x1801C70DA` | `Brain.inputPulse` |
| `0x1801C6F81` | name block start (`0x180A6D920`) |
| `0x1801CDB9F` | `CanCollide` |
| `0x1801DD405` | `WalkSpeed` |

Start at `0x1801C70DA` and walk back to the enclosing function: that is the
Luau→native bridge, and the `SetSilent` / `SetAim` / `SetTrigger` bindings are
in the same code range. Exact VAs for the name strings carry a ~2-byte bias
because the decoded section table declares `.rdata` slightly high; resolve
names by landing in `0x180A6DB30`–`0x180A6DDA0` rather than by exact pointer.

## 7. Verified vs unknown

Verified from the files:

- payload decode, PE layout, entry point, section table
- Luau engine present, method-name table and exact VAs
- embedded kernel driver, its imports, device names and IOCTL codes
- config/script formats, MCP endpoint, launcher characteristics

Not known yet:

- which function implements `SetSilent` / `SetAim` / `SetTrigger`: the bind
  cluster is located (`0x1801C6F00`–`0x1801E2000`), the individual functions
  are not yet isolated
- the CEF/UI layer: encrypted strings mean the settings panel must be found
  through the Luau registration code, not through its labels
- whether the driver copy is loadable as-is, and the exact IOCTL → memory
  operation mapping
- any runtime behaviour: nothing was executed

## 8. Reproduce

```
python tools/dump_matrix.py
```

writes to `matrix_live/`: `matrix.exe` (decoded, loadable at `0x180000000`),
`Nal_ea7220.bin` (driver), `strings.txt` (413,657 strings with RVA/VA),
`native_api.txt` (registration table candidates).

Open `matrix.exe` in IDA/Ghidra at base `0x180000000` and go to the VAs in
section 4; the driver opens at its own base and starts at RVA `0x5D2200`.

---

## 9. Second build + live session (2026-12-13)

Sections 1–8 describe the first payload. The package was updated in place, so
this section supersedes the addresses above for the build that was running.

### 9a. New payload

`version.dat` = 19,492,864 bytes, md5 `09b5090b2d5cf2b44961d2a28fdfbfbd`,
same XOR (`b ^ ((i & 0xFF) ^ 0x3F)`). Decoded image:

| field | value |
|---|---|
| base | `0x180000000` |
| SizeOfImage | `0x144F000` |
| entry RVA | `0x9BB338` |
| machine | `0x8664` |
| sections | `.text` `0x1000`/`0xA50630`, `.rdata` `0xA52000`/`0x52966C`, `.data` `0xF7C000`/`0x1BA5C4`, `.pd?ta` `0x1137000`/`0xA05FC`, `.fptable` `0x11D8000`/`0x100`, `.MMH5u` `0x11D9000`/`0x261827`, `.rsrc`, `.reloc` |
| strings / API lines | 421,883 / 381 (`dump_matrix.py` output) |
| embedded driver | `Nal_ebffe0.bin`, base `0x10000`, size `0x5D4000`, entry `0x5D2200`, imports `ntoskrnl.exe` + `HAL.dll` |

Note the on-disk image is *not* fully intact: a handful of bytes are wrong,
including two section names (`.pdata` → `.pd\xC5ta`, and `.MMH5u` is the
renamed `.text`-like code section). Strings are affected the same way
(`SetRoot` → `SetR4ot`, `Drawing` → `Dra\xD3ing`, `v3.1804` → `v3.1c12` in the
first build). Treat any string that looks like one character off as a decode
artifact, and cross-check it against the live image (9c) before using it.

### 9b. Native symbol table (this build)

`.rdata` at RVA `0xA801C0` (VA `0x180A801C0`) holds 16-byte records
`{ const char* category; const char* symbol; }`. Names are plaintext here and
point into the pool at RVA `0xA803B0`. Full list, in file order:

```
remotes   Brain.hybrid            remotes   Brain.retryHybrid
gamecode  Brain.requestPatch      gamecode  Brain.undoPatch
gamecode  rbx.luau
writes    SetHitbox               writes    SwapNames
writes    SwapTagsAndAttributes   writes    SetAttributeText
movement  SetRoot (SetR4ot)        movement  SetRootVel
movement  SetAssemblyVelocity     movement  HoldAssemblyVelocity
movement  MoveSpeed               movement  MoveNoClip
movement  MoveFlight              movement  MoveUpright
movement  MoveSpin                movement  Brain.moveTo
movement  MoveJump                movement  MoveFreeCam   <- live heap only, see 9c
input     MoveMouse               input     Click
input     HoldFire                input     ClickKey
input     Brain.inputPulse
silent    SetSilent               silent    SetAim
trigger   SetTrigger
esp       Draw                    esp       Drawing
esp       Image
writes    WalkSpeed               writes    Health
writes    CanCollide              writes    Position
```

Two loops consume it and both are plain C++ (no Luau involved):

| code VA | loop | entries | what it does |
|---|---|---|---|
| `0x1801D5D21` | `0x1F0 / 0x10` = 31 | `0xA801C0`–`0xA803A8` | `lea rax,[rip+0x8AA498]` = table base, then per record: `0x1801D60C0(ctx, record->category)` and `0x1801D5F40(ctx, record->symbol)` |
| `0x1801D5E7A` | `0x40 / 0x10` = 4 | `0xA805B0`–`0xA805F0` | resolves `WalkSpeed`, `Health`, `CanCollide`, `Position` through `0x1809F5E70(ctx, name)` |

The helper `0x1801D5F40` is the name→resolver step; `0x1809F5E70` looks like a
property lookup inside the script environment. So this table is the resolver's
symbol dictionary (it is what lets Matrix write `WalkSpeed`/`Position` without
hardcoded offsets), not the Luau registration list: neither the table nor any
individual name string has a single code xref in `.text` or `.MMH5u` except
these two loops.

### 9c. Live session

Matrix was started as `newuiv3.exe` (pid 24852, window title `RBXAI overlay`,
124 MB working set, runs elevated). Measured from a read-only snapshot
(`tools/proc_dump.py`, elevated, 712 regions / 310,726,656 bytes):

- **the payload is manually mapped** at VA `0x3890000` in a
  `PAGE_EXECUTE_READWRITE` private region (plus a second RWX block at
  `0x4A69000`), so live VA = `0x3890000 + RVA` of the static image. Verified:
  `SetSilent` sits at live `0x4310568` = base + RVA `0xA80568`.
- the 19,492,864-byte region at `0x25F0000` is **not** the mapped image but the
  decoded payload laid out by *file offset* (byte-identical to
  `matrix_live2/matrix.exe` at 0x0, 0x400, 0x1000 and 0xA7F168). Do not resolve
  RVAs against it.
- **the kernel driver is not loaded**: no service `Nal`, and no third-party
  driver service is running. Whatever needs the driver (patching the Hyperion
  client) had not been triggered at snapshot time.
- **decrypted strings** live in a 1 MB private block at `0x14F0000`
  (2,546 strings in `matrix_live2/ui_strings.txt`), including UI labels and
  tooltips (`Aimbot`, `Aimbot Key`, `Part = OBB of Aimbot's Select Part
  (Head/Torso; Nearest uses MultiPart)`, `Feed zombies in range to Aimbot /
  Triggerbot alongside players (same FOV, Select Part, Wall check). Lock Target
  stays players-only`, `Share Aimbot's predict (else use own below)`). These
  strings are **not** reachable by xref from the image: they are decrypted into
  the heap at runtime, which is why the static pass found none of them.
- **plaintext Luau source** is in the heap: `0x4944678`, 29,157 bytes, 550
  lines, headed `-- Host Lua 5.4. Timers and watches run on the Brain process
  thread.` Carved to
  `matrix_live2/scripts/000_Host_Lua_5.4._Timers_and_watches_run_on_the_Brain_process_th.lua`.
  It is the only source module in the whole 310 MB dump; every other feature
  lives in native code.

What that module contains (read in full): the `Brain` helper API used by
scripts/UI — `B.every/after/cancel/cooldown/cache/watch/track/query`,
`B.motionHistory` (ring buffer of `{Position, Velocity}`, derives observed
velocity and acceleration from consecutive samples, `Predict(secondsAhead)`
with `p + v*t + 0.5*a*t²`, horizon capped at 2 s, returns `approximate=true`
and `collisionChecked=false`), `B.recorder/record` (ring buffer + `Replay` +
`Plot`), `B.query` (bounded tree search over `ReadChildrenPage`/
`GetChildrenPage` pages, limits 4096 nodes / 2048 results), `B.track`
(resolves a literal path of names, reports `missing`/`ambiguous`/`children_changed`/
`limit`), `B.system`/`B.plot`, and `B.retryHybrid` — a job controller for
`fireRemote`/`fireTouchInterest`/`fireProximityPrompt`/`equipTool` with
attempt limit 1..5, deadline, exponential backoff, and the rule that a job
whose status cannot be read is never replaced (no replay of possibly-executed
actions). The world/character/generation invalidation on top of it is worth
copying: every helper drops its state when `world` or `character` changes.

### 9d. Still unknown in this build

- the native implementations behind `SetSilent`, `SetAim`, `SetTrigger`,
  `MoveFreeCam`, `MoveMouse`, `Click`, `Draw`. See section 10f: the addresses
  that looked like implementations turned out to be string decryptors, so they
  are still open.
- freecam is native, not Luau: `MoveFreeCam` occurs 0 times in the on-disk
  strings and 42 times in the live snapshot, so it is built at runtime
  (heap string pool) like the rest of the UI text.

---

## 10. String obfuscation, solved

All menu labels, tooltips and native API names are stored encrypted and
rebuilt at runtime. The scheme is a 48-bit-key keystream XOR, and it is
reproducible offline.

### 10a. The keystream (verified)

`0x180013740(i, 0, key)` returns one byte; the caller XORs it into the buffer:

```
x = (i * 0x9E3779B1 + key) mod 2^64
x ^= x >> 13
x *= 0x5BD1E995        (64-bit)
x ^= x >> 15
keystream[i] = x & 0xFF
```

Proof: ciphertext `0F 38 0F AE DF BE E8 3B …` with key `0x166D05F76ED`
decrypts to `SetSilent\0…`; same for `SetAim` (key `0x1659CB0024B`) and
`SetTrigger` (key `0x1657288F8BA`). Round-trip re-checked on 502 further
entries (`matrix_live2/strdec_verified.txt`).

### 10b. Storage layout

- plaintext copies: `.data` records `{u32 tag=2; char name[48]}` starting at
  RVA `0xF8B340` (live `0x481b340`), e.g. `Scale`, `SetAim`, `SetSilent`, …
- ciphertext copies: 48-byte blobs in `.rdata` between RVA `0xA5B7xx` and
  `0xA5Dxxx`
- per-string decryptor thunks at RVA `0x16B560`–`0x16E3A0`, each holding its
  own `movabs r8, key` — e.g. `SetSilent` → `0x18016E120`, `SetAim` →
  `0x18016DFE0`, `SetTrigger` → `0x18016DEA0`, `MoveFreeCam` → `0x18016DAE0`
- 68-byte wrappers at RVA `0x12ECB0`–`0x12F0E0` that call one decryptor each
  and return the plaintext pointer; the 29 stubs at `0x121909`–`0x121E49` are
  the matching entry points (each `lea reg,[rip+ciphertext]` + `call decryptor`)

So: `api_map.txt` lists stub / name / decryptor / ciphertext for ~2500
scanned sites, of which the ones in RVA `0x121xxx`, `0xF1Axx`–`0x10Cxx`,
`0x691xxx`, `0x807xxx` and `0x83Axxx` are the real tables. `matrix_live2/strdec_verified.txt`
keeps only the pairs that decrypt back to their own name — 502 of them.

### 10c. Native API surface (recovered from the live doc blob)

The heap block at live `0x492A800` (RVA `0x109A800`) is the API reference the UI
shows, `{name, signature, example}` per entry. Measured entries relevant to the
feature set:

| name | signature | example |
|---|---|---|
| `SetRoot` | `(part, x, y, z)` | `(part, 0, 0, 0)` |
| `SetRootVel` | `(part, value?)` | `(part, 0)` |
| `SetAssemblyVelocity` | `(part, linear, angular?) -> written` | `(part, Vector3.new(0,0,0))` |
| `HoldAssemblyVelocity` | `(entries, durationMs) -> held` | `({ {part = part, linear = Vector3.new(0,0,0)} }, 100)` |
| `SetHitbox` | `(part, x, y, z)` | `(part, 8, 8, 8)` |
| `SwapNames` / `SwapTagsAndAttributes` | `(a, b) -> true \| false, reason` | `(model, otherModel)` |
| `SetAttributeText` | `(instance, name, text) -> bool` | `(model, "Name", "text")` |
| `CameraLook` / `CameraRight` | `() -> Vector3` | `()` |
| `LocalCharacter` | `() -> Instance?` | `()` |
| `GetDescendantParts` | `(root, name?) -> {Instance}` | `(root)` |
| `PublishPlayers` | `(names)` | `(names)` |
| `PublishRoot` | `(part, x, y, z)` | `(part, 0, 0, 0)` |
| `Waypoints` | `() -> {waypoint}` | `()` |
| `TakeTpRequest` | `() -> x?, y?, z?` | `()` |
| `TakePlayerTp` | `() -> name?` | `()` |
| `MoveMouse` | `(x, y) -> true?, reason?` | `(x, y)` |
| `Click` | `(button?)` | `()` |
| `HoldFire` | `(down, button?)` | `(false)` |
| `ClickKey` | `(keyName)` | `("F")` |
| `MoveSpeed` | `(humanoid, value?)` | `(humanoid, 16)` |
| `MoveJump` | `(humanoid, power?)` | `(humanoid, 100)` |
| `MoveNoClip` | `(parts)` | `(parts)` |
| `MoveFlight` | `(root, speed?)` | `(root, 60)` |
| `MoveFreeCam` | `(humanoid, root, speed?)` | `(humanoid, root, 40)` |
| `MoveUpright` | `(parts, strength?)` | `({ part }, 20)` |
| `MoveSpin` | `(root, target, radius?, speed?)` | `(root, target, 5, 2)` |
| `SetAim` | `(cfg?)` | `({ part = part, mode = 0, smoothness = 0.5 })` |
| `SetTrigger` | `(cfg?)` | `({ enabled = false, heads = {} })` |
| `SetSilent` | `(cfg?)` | `({ enabled = false })` |
| `SetBoxMetrics` | `(cfg?)` | `({ top = 0.6, bottom = -4.4 })` |
| `SetBoneRigs` | `(rigs?) -> count` | `({ { model = rig, bone = bone } })` |

`SetAim` takes `part` (target part), `mode` (0 = …), `smoothness`; `SetTrigger`
takes `enabled` and `heads` (head parts to feed); `SetSilent` only `enabled`.
Namespaces: `game`, `workspace`, `drawing`, `Drawing`, `gc`, `Vector2`,
`host`, `task`, `math`, `string`, `table`, `require`, `print`. Plus a full
`rbx.luau.*` inspection API (`readProto`, `getgc`, `findconst`, `disassemble`,
`decompileLive`, `patchCodeWord`, `writeGcField`, …) and `Brain.hybrid.*`
(`fireRemote`, `fireTouchInterest`, `fireProximityPrompt`, `equipTool`,
`jobStatus`, `cancel`, `hookRemote`).

### 10d. Still open

The actual C++ bodies of the feature functions. What we have is: name table,
decryptors, docs, and property/field schema initialisers (`0x18000A4A0`,
`0x1800098E0`, … write `{name, 0, 1}` structs). No table pairs a name with an
implementation pointer. Next attempt should use the 111 call sites of the
decryptor wrappers (e.g. `0x18000A4E6`, `0x1800E98F3`) — those consume the
names at runtime and therefore sit next to the registration/invoke code — or
a breakpoint on Luau closure creation, not on the resolver loop from 9b (that
loop runs once at startup and only checks that each name exists).
- the driver's IOCTL → operation mapping (unchanged from section 7).

### 9e. Tools added

| tool | purpose |
|---|---|
| `tools/dump_matrix.py` | decode `version.dat`, rebuild the PE, extract embedded driver, `strings.txt`, `native_api.txt` (`--src`, `--out`) |
| `tools/proc_dump.py <pid> --out DIR` | read-only snapshot of a live process: `dump.bin`, `map.txt` (offset→VA), `regions.txt`, `strings.txt`, `strings16.txt`, optional `--grep` |
| `tools/carve_lua.py dump.bin map.txt --out DIR` | carves Lua/Luau source runs out of a snapshot, writes `NNN_<name>.lua` + `manifest.txt` with the VA |
| `tools/xref_scan.py <pe> --base 0x180000000 --section .text <targets>` | capstone sweep for RIP-relative/immediate references (works on either image base) |
| `tools/heal_from_live.py image dump.bin map.txt --live-base 0x3890000 --out healed.exe` | replaces the mangled on-disk bytes with the live values, keeps relocation-covered qwords at preferred base |
| `tools/matrix_apimap.py healed.exe dump.bin map.txt` | finds every `lea ciphertext / lea name_record / call decryptor` stub and prints `stub name decryptor ciphertext` (2505 rows on this build) |
| `tools/matrix_strdec.py --map api_map.txt` | decrypts Matrix's per-string keystream and self-checks each result against its plaintext name (502 verified on this build) |

### 9f. The on-disk image is deliberately damaged

The decoded payload is not a clean PE: 84,492 bytes in `.text`, 19,504 in
`.MMH5u` and 46,021 in `.rdata` differ from the running image, and they differ
in a way that breaks disassembly rather than in relocations — the `.reloc`
table covers **zero** bytes in `.text`. Example at RVA `0x1064`:

```
disk  48 83 ec 28 | 13 8d 0d d5 f4 a4 00   -> 'adc cl,[rip+...]'  (invalid)
live  48 83 ec 28 | 48 8d 0d d5 f4 a4 00   -> 'lea rcx,[rip+0xa4f4d5]'
```

The same corruption hits strings (`SetRoot` → `SetR4ot`, `Drawing` →
`Dra\xD3ing`, section `.pdata` → `.pd\xC5ta`) and left `v3.1804` as `v3.1c12` in
the first build. So static analysis on the raw payload yields wrong bytes; the
correct workflow is: snapshot the live process, then run
`tools/heal_from_live.py`. `matrix_live2/matrix_healed.exe` is that image
(base `0x180000000`, SizeOfImage `0x144F000`, repaired, section names restored,
entry `0x9BB338` disassembles cleanly) and is the file to open in IDA.

Snapshot of the analysed build (gitignored): `matrix_live2/matrix.exe`,
`Nal_ebffe0.bin`, `strings.txt`, `native_api.txt`, `native_table.txt`,
`registry.txt`, `proc/` (310 MB), `scripts/`, `ui_strings.txt`.

---

## 11. Where the native implementations are — measured, and why the static map is empty

Pass with a **live** snapshot of the running build (`newuiv3.exe`, pid 24852,
manually mapped at `0x3890000`, size `0x144F000`). Snapshot: `matrix_live2/proc3`
(309,772,288 bytes, every readable region, nothing skipped). Elevation was
granted through a UAC prompt for this pass; a non-elevated shell cannot read the
image of an elevated process (`OpenProcess` → 5).

### 11.1 The name registry is not a binding table

The feature names in the heap (`SetSilent`, `MoveFreeCam`, `SetTrigger`, …) sit in
records of **0x20 bytes**:

```
+0x00  u8  type = 4
+0x01  u8  flags = 8
+0x02  u8  0
+0x03  u8  len            ; strlen, single byte
+0x04  u32 hash           ; runtime-only, see 11.4
+0x08  u64 link           ; 0 or a pointer to another record
+0x10  char name[len+1]
```

Example (`proc3` dump): `0x15643A8` → len `9`, hash `0x183DB468`, name
`"SetSilent"`; `0x1541108` → len `0x0B`, `"MoveFreeCam"`; `0x15410E8` →
`"MoveFlight"`. Scanning `0x1000000`–`0x1A00000` at stride 8 yields **942 unique
records**, all API/type names. The `u64 link` is not a code pointer: for
`SetTrigger` it points at another record whose inline name is `"[Brain.retryHy…"`,
i.e. it is the hash-chain of the same registry.

### 11.2 The `.data` name-slot array has no readers

`0x180F8C588`–`0x180F8C900` is a flat array of name caches; the straight-line
initialiser at `0x180004C00`–`0x1800050xx` (and a twin at `0x180002500`) writes
each decrypted name into its slot, e.g. `SetSilent` → `0x180F8C730`,
`SetAim` → `0x180F8C6E0`. There are **191 RIP-relative references** into that
window in `.text` and every single one is a store from the initialiser — no
reader anywhere. The accessor thunks (`0x180100F90` for `SetSilent`) have exactly
one caller each, also the initialiser.

### 11.3 The 12-byte `.data` records are the anti-dump map

`0x180F8B340` onward holds `{u32 start; u32 end; u32 code}` relative to the
preferred base, e.g. `{0xF04170, 0x68B50, 0x68B7E}`. `start`/`end` are RVAs into
`.text` at real function prologues and `code` points into `.rdata` at a byte-blob
(`0xF04170` = `01 0e 01 00 0e 82 00 00 …`). This is the table that explains the
84,492 mangled `.text` bytes on disk: the mangling is driven from here, not by
relocations, which is exactly what `tools/heal_from_live.py` had to repair.

### 11.4 Nothing pairs a name with a code pointer (four independent attempts)

All run against `matrix_live2/proc3` and the healed image:

| attempt | tool | result |
|---|---|---|
| name string next to an image pointer (±0x80) | `tools/find_natives.py` | 336 pairs, none of them a feature name — only Roblox reflection helpers (`GetChildren`, `FindFirstChild`) |
| name → heap object → code pointer at depth 2 | `tools/find_natives2.py` | 484 name-pointer slots, **1** pair, no feature name |
| Luau table node `{TString key; TFunction value}` | inline scan | 0 hits |
| hash-dispatch (`cmp reg, <name hash>`) | inline scan | 0 occurrences of `0x183DB468`/`0x595F938D`/`0x7026B080`/… in `.text` |

The name hashes never appear in the image, so they are computed at runtime; and
the names are never stored next to code.

### 11.5 The Win32 backend is resolved dynamically

The healed image imports `WriteProcessMemory` (IAT `0x180A523C8`),
`ReadProcessMemory` (`0x180A52648`) and `DeviceIoControl` (`0x180A523E8`) — both
the user-mode and the BYOVD path are present. But `.text` contains **zero**
RIP-relative references to those IAT slots: the addresses are resolved into a
private pointer table at startup (the launcher does the same with
`LoadLibraryA`/`GetProcAddress`). That removes the one attribute vector static
analysis had left, because there is no `call [iat]` to walk up from.

### 11.6 Consequence, and the recipe that does work

Attribution of `SetSilent`, `SetAim`, `SetFreecam`, … to addresses needs **one
live breakpoint**, and the natural place is the resolved write pointer, because
every native feature ends there:

1. read the private pointer table in the live process: search the process for a
   qword equal to `kernel32!WriteProcessMemory`;
2. break on that slot (`bp [slot]` / hardware breakpoint on the address stored
   there), arm exactly one feature, and take the return address of the hit;
3. `retaddr - 0x3890000` is the RVA inside the mapped image → look it up in
   `matrix_live2/matrix_healed.exe` at `0x180000000 + rva`;
4. repeat with a second feature to separate shared helpers from the per-feature
   body.

That also settles what no static pass can: whether `SetSilent` writes victim
part CFrames or a ray/aim field.

Tools added for this pass: `tools/find_natives.py`, `tools/find_natives2.py`,
`tools/matrix_bind.py` (thunk-caller listings, `--only SetSilent,SetAim`).

### 11.7 The breakpoint runner, and the result on this build

`tools/write_watch.py` implements the recipe from 11.6 as a minimal debugger:

* re-launches itself elevated (`ShellExecuteW "runas"`), because the target is
  elevated and `OpenProcess` otherwise fails with 5;
* enumerates the target's modules, resolves `WriteProcessMemory`,
  `NtWriteVirtualMemory`, `NtReadVirtualMemory`, `DeviceIoControl` and patches
  one `int3` into each, saving the original byte and calling `VirtualProtectEx`
  first (the code pages are not writable);
* `DebugSetProcessKillOnExit(False)`, an `atexit` cleanup that restores every
  byte and its protection and calls `DebugActiveProcessStop` — a crash of the
  watcher cannot leave `int3` behind or kill Matrix;
* every hit logs the return address, maps it into `0x3890000 + size 0x144F000`,
  and prints the four argument registers (`arg1` is the game VA being touched);
* after detaching it disassembles the function around every distinct in-image
  call site into `<out>_callsites/site_<rva>.asm`.

**Self-test (proven):** against a child process that calls
`WriteProcessMemory(-1, ...)` every 10 ms, the watcher recorded 470 hits in 5 s
with correct arguments (`arg0=0xffffffff`, `arg1`=target VA, `arg3=4`), the
breakpoint was re-armed after every hit (single-step, `EFlags.TF` at CONTEXT
offset `0x44`), the child survived and the detach was clean.

**On Matrix (pid 24852), three runs — 75 s, 240 s, 25 s:** the attach succeeded
(log header shows each armed address and its original prologue byte, `0x48` for
the kernel32 entries and `0x4c` for the ntdll ones), and the target produced
**zero** calls to all four APIs. Not one read, not one write, not one IOCTL.

That is a real measurement, not a tool failure, and it means one of two things,
which the next run separates:

1. **Matrix was idle.** No game action, no reads. ESP drawing does not touch the
   game process; aimbot/silent aim/triggerbot only act on input. This is the
   simpler explanation and the one to eliminate first.
2. **Matrix does not use those entry points.** It resolves its pointers itself
   (11.5) and could equally map its own ntdll and call that copy's stubs, or be
   on the driver path. The image contains no `mov eax, imm32; syscall` stubs
   (21 `0f 05` bytes in `.text`, all inside other instruction streams), so
   classic direct syscalls are ruled out.

Two strings worth noting from the snapshot: `NtReadVirtualMemory` also appears
inside two private 19 MB regions of Matrix (`0x03424900`, `0x046C5D00`), i.e.
inside copies of its own payload, alongside the name list it resolves from —
consistent with a runtime-resolved pointer table rather than the IAT.

Command for the next attempt, with the game in a match and a feature actually
firing:

```
python tools/write_watch.py 24852 --seconds 120
python tools/write_watch.py 24852 --seconds 120 --apis NtReadVirtualMemory,DeviceIoControl
```

### 11.8 Measured in game: Matrix does not touch the memory APIs

Run against `newuiv3.exe` pid 21032 with the player in a server and silent aim
armed, 120 s window, six breakpoints:

| API | hits in 120 s |
|---|---|
| `GetAsyncKeyState` (liveness control) | **64,945** (≈540/s) |
| `WriteProcessMemory` | 0 |
| `NtWriteVirtualMemory` | 0 |
| `NtReadVirtualMemory` | 0 |
| `DeviceIoControl` | 0 |
| `NtDeviceIoControlFile` | 0 |

The control numbers come from the same attach and the same log, so event
delivery into Matrix is proven: `GetAsyncKeyState` return addresses resolve to
Matrix RVAs `0x1c4e34`, `0x204e34` with `arg0` = `0x21`/`0x76`, i.e. its hotkey
polling loop. The five memory entry points were armed with correct prologues
(`0x48` kernel32, `0x4c` ntdll) and were never entered.

Two hypotheses were then eliminated directly:

* **Injected code in the client.** `tools/injection_check.py 24448` → 41 threads,
  **0** with an unbacked start address; every thread starts in
  `RobloxPlayerBeta.exe`, `ntdll.dll` or `nvwgf2umx.dll`.
* **A mapped copy of the game image inside Matrix.** 32 bytes from the live
  client's `.text` (`0x7ff7e2ae1000`: `4989c0488b4c2420…`) searched across the
  full 310 MB Matrix snapshot (`proc3`): **0 occurrences**. No view of the game
  image is mapped into Matrix.

What is left, in the order worth testing:

1. the driver path through file I/O — `NtReadFile` / `NtWriteFile` /
   `NtFsControlFile` on a `\Device\…` handle, plus `OpenFileMappingW` /
   `MapViewOfFile` for a driver-created section (all five are now armed in
   `tools/write_watch.py`);
2. a mapping of *game heap* pages rather than the image (a driver MDL view of a
   specific region), which no image-based probe would find.

Note on stability: Matrix restarted three times during this session (pids 24852 →
16300 → 12980 → 21032 → closed). One of those exits was caused by this tool
forwarding a single-step exception; that bug is fixed and re-verified (464 hits
in a 5 s self-test).

## 12. Corrected watcher, corrected measurements (this session)

Three defects in `tools/write_watch.py` invalidated every earlier run, and all
three are fixed and proven with children before touching Matrix again.

1. **int3 armed before the debug object existed.** A live `int3` in a routine the
   target polls (`GetAsyncKeyState`, ~578/s) is an unhandled breakpoint and
   terminates it. That is what killed pids 9516 and 15796: the console showed
   `target alive=False` at the attach attempt, right after "N breakpoints armed".
   The order is now attach → arm.
2. **RIP was not decremented on a hit.** A thread stopped by `int3` has RIP past
   it, so restoring the original byte and continuing resumed in the middle of the
   instruction. Now `RIP -= 1`.
3. **A thread could be released with TF set at detach**, which is a fatal
   single-step in the target. The watch window is now followed by a 1.5 s drain
   phase, then bytes are restored and a further 0.4 s is serviced before
   `DebugActiveProcessStop`.

Proof, child process calling `NtReadVirtualMemory` on itself in a loop and
validating the bytes: 1154 hits logged, child performed 2370 reads with 0
failures, child alive after detach. A child that only called `ReadProcessMemory`
produced 2373 correct reads and, correctly, no hits (kernel32 short-circuits the
self case).

### Run 5 — 140 s, target pid 14872, all 18 breakpoints armed

| API | hits |
|---|---|
| `GetAsyncKeyState` | 77 294 |
| `GetCursorPos` | 77 293 |
| `NtAllocateVirtualMemory` | 23 |
| `WriteProcessMemory`, `NtWriteVirtualMemory`, `NtReadVirtualMemory` | 0 |
| `DeviceIoControl`, `NtDeviceIoControlFile` | 0 |
| `NtReadFile`, `NtWriteFile`, `NtFsControlFile` | 0 |
| `OpenFileMappingW`, `MapViewOfFile` | 0 |
| `NtMapViewOfSection`, `NtCreateSection`, `NtOpenSection` | 0 |
| `NtOpenProcess`, `DuplicateHandle` | 0 |

Matrix survived the run and the detach, so the earlier "Matrix keeps dying"
pattern was this tool, not the target. The 23 allocation hits resolve inside
ntdll (`ret=0x7ff807437ade`, i.e. not Matrix code) and are the CRT/heap, not game
I/O.

`sc query nal` → 1060 (service does not exist); no Intel iQVW64-derived driver is
installed. So no driver channel exists on this machine at measurement time.

### What the zero means

Per-call hooks cover every documented way to reach another process's memory, and
a mapped view would have to be created (breakpointed) or already exist (a view of
the client image was searched for in a 310 MB snapshot: 0 matches for 32 known
bytes). All are empty, and the process does read the cursor and the keyboard at
~578 Hz. The remaining candidates are therefore: features are inert in this
configuration, or the game access happens in a process not yet identified.

`tools/who_holds.py` (new) answers that by resolving every process handle in the
system to its target pid. Unelevated it inspects ~21 000 candidate handles and can
only report handles owned by same-or-lower integrity processes; the elevated run
needs one UAC approval and is the next measurement.
