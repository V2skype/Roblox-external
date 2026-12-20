# Reading Matcha's code — what is recoverable and how

Everything here was measured on one build: `C:\Users\janos\Downloads\dadad\loader\usermode\app.exe`,
52,807,680 bytes on disk, loaded at base `0x140000000`, size `0x5c61000`, pid 2412 while the
client was pid 24448. Addresses are runtime VAs of that image and mean nothing on another build.

## The packer, measured

The file's own sections carry no data — `.text`, `.rdata`, `.data`, `.pdata`, `.<M$` all have
`SizeOfRawData = 0`. The real payload is one 52.7 MB RWX section `.<:p` plus `.<M$` (33 MB).
At runtime the protector decrypts pages lazily, as they are touched, and the live image holds
more than the file does:

| section | size | plaintext at time of dump |
|---------|------|---------------------------|
| `.text` | 6.0 MB | 98.6 % (21 of 1500 pages still ciphertext, at `0x1400c9000`–`0x1400e4000` and `0x140106000`) |
| `.rdata` | 1.1 MB | 97.2 % |
| `.data` | 3.0 MB | 80.1 % |
| `.<M$` | 33 MB | 71.2 % |
| `.<:p` | 52.7 MB | 44.4 % |
| `.pdata` | 183 KB | 0 % (never executed) |

Overall 58.8 % of the image is plaintext. Native code is therefore readable already; what is
missing is mostly the payload section, which is data.

The numbers above are from the corrected classifier. The first version of this table counted a
page as cipher on entropy alone, which cost a day on `0x140105000`: it measures 7.83 and is
plain readable code, the entropy coming from the tables packed between the instructions.
`tools/dump_matcha.py` now also requires a page to yield fewer than 0x200 bytes of valid x86
before it is called cipher, which reclassified 54 pages in `.<M$` as code as well.

**There is no full-decrypt trick.** Decryption happens per page on demand and the key schedule
lives inside the protector; nothing in the readable image or heap yields a key that can be
applied offline. A page that never executed cannot be decrypted by reading the process. The two
honest ways to grow coverage are (1) make the program execute the code, and (2) accumulate
everything that ever became plaintext. `tools/dump_matcha.py` does (2) across runs.

## Tools

```
python tools/dump_matcha.py 2412 app.exe matcha_live --report   # merge-collect the live image
python tools/scan_luau.py   2412 matcha_luau                    # pull Luau scripts out of the heap
python tools/xref_scan.py   matcha_live/app.exe.rebuilt.exe 0x1409bf090                 # .text
python tools/xref_scan.py   matcha_live/app.exe.rebuilt.exe 0x1409caec8 --section ".<M$"  # ~9 min
python tools/dis_matcha.py  matcha_live/app.exe.rebuilt.exe 0x140437720 --out freecam.asm
```

`dump_matcha.py` keeps `matcha_live/image.bin` (image by RVA) and only replaces a page when the
live content scores better, so repeated runs never lose plaintext. It also writes
`app.exe.rebuilt.exe` — disk headers with live section bodies, load it in IDA/Ghidra at
`0x140000000` — plus `pages.txt` and `encrypted_pages.txt`.

`xref_scan.py` defaults to `.text` and silently misses everything in `.<M$`, which is where
most of the obfuscated code lives - the silent-aim consumer sat there unnoticed for a whole
session because the scan was never pointed at that section. Sweep both before concluding a
reference does not exist.

`scan_luau.py` finds long printable runs that read like Luau. Matcha's feature scripts are
plaintext in the heap once loaded; no decryption is involved. It deduplicates by content and
appends to `index.txt`.

## Anchors found so far

| address | what it is |
|---------|------------|
| `0x140661D2C` | silent-aim method-name table: `Legacy`, `Memory`, `Velocity`, `Magic-Bullet`, `Redirection`, `Experimental` (8-byte aligned) |
| `0x14066AA78` | string `get_silent_aim_target` (next to `getrbxversion`) |
| `0x14066A9C8` | string `get_aimbot_target` |
| `0x1401351E9` | switch on the silent method index that maps it to a name |
| `0x140661F90` | string `Freecam`, referenced from `0x140437720` |
| `0x140437720` | freecam settings panel: elements `Freecam`, `Key##w1k`, `Speed##w1`, `Teleport On Click`, `Lock Character` |
| `0x1409BF090` | 8-byte global holding the freecam key; defaulted to `0x4C` (`L`) at `0x140017EA5` |
| `0x1409CCFA8` | byte flag(s) written by the settings panel (45 references, all in `0x1404377xx`–`0x14043adxx`) |
| `0x14067D738` | string `Spectate`, referenced from `0x14038A2BE` |
| `0x14067A0A0` | string `Teleport To`, referenced from `0x1403025E3` and `0x14030468F` |
| `0x1403024E0` | function containing the `Teleport To` UI call |
| `0x14038A2B0` | function containing the `Spectate` call (listing runs 2897 lines) |
| `0x14013B020` | menu builder: one call per sidebar tab, 38 tabs in order, with the per-tab enabled byte and mode dropdown (see `MATCHA_GUI_LAYOUT.md`) |
| `0x14013B8F0` | the sidebar row builder `builder(ctx, enabled, label, current_mode)` |
| `0x1404351E0` | the settings panel: every control of every tab (3109 instructions) |
| `0x1400FFD50` | **silent-aim tick**: part pick, prediction, chance roll, spread, publish (1282 instructions) |
| `0x1400FF420` | silent-aim hit-part picker, read in full (57 instructions) |
| `0x1409BDCF0` | silent-aim part weights, four floats: head, body, legs, arms |
| `0x1409BDD28` | silent-aim method index (3 = `Legacy` on this build) |
| `0x1409BDD00` | silent-aim distance, int studs |
| `0x1409BDD10/14/24` | silent-aim `Chance %`, `Min Spread`, `Max Spread` |
| `0x1409CAEC8` | silent-aim output: target point (three floats). Reader: `0x14209EE8A` in `.<M$` |
| `0x1409CAEF0` | silent-aim output: target screen point. Read at `0x14209F687`/`0x14209F696` in `.<M$` |
| `0x1409CB968` | silent-aim output: target part pointer. Written only, no reader in `.text` or `.<M$` |
| `0x140109B30` | `invoke(handle, u64)` bridge helper: validates the handle, checks the member via `0x1426471A4`, then calls the runtime dispatch stub |
| `0x14209EE8A` | **silent-aim consumer**: reads the target point, builds a normalized `local - target` direction, fills a 0x24-byte record, calls a runtime-resolved stub |
| `0x140475430` | 3-instruction call stub in a run of identical stubs; real callee comes from `.data` (`0x1406F9014` pointer, `0x1406F9002` word), so it cannot be named statically |
| `0x1400FEAA0` | enum to string for keybind modes: `toggle` / `hold` / `always` / `click` / `none` |
| `0x1409BF120` | keybind block; `+4` is the key mode, read by `0x140108bc0` |
| `0x140108BC0` | silent-aim driver for key mode `always`: gate check, then calls `0x140103ED0` on its own schedule |

`docs/reference/MATCHA_SILENT_AIM_SOURCE.md` is the readable reconstruction of the silent-aim
pipeline; `tools/matcha_menu_tree.py` regenerates the menu structure from the listing.

The strings `silent_method`, `silent_range`, `wallcheck`, `freecam_speed` do **not** appear in the
image at any point — only in the heap as part of the config JSON. That means the key→feature
mapping is not a native string table; the keys arrive from the CEF side and are matched by
something the image does not hold as plaintext.

## Luau scripts (heap, plaintext)

31 distinct blocks, 440 KB, in `matcha_luau/`. The largest is 205,875 bytes at `0x5C1EEBB8`:

```
-- Rivals changer GUI, drawn on screen
-- Edits rivals_config.lua and runs the skin changer, in a window of its own
-- drawn with the Drawing library (it replaced the Matcha menu tab, now kept as
-- RivalsSkinGuiMatcha.lua) ...
-- Matcha can't create instances, so everything is Drawing objects redrawn every frame
```

That comment is itself an architectural statement about the executor: no instance creation, all
overlay work through `Drawing`.

A 19,854-byte block at `0x140663D20` is the system prompt of an AI assistant embedded in Matcha,
with tool names `matcha_status`, `matcha_reindex`, `matcha_search`, `matcha_tree`. It documents
that Matcha's bindings are a fixed list and that reading an unsupported property falls back to
`FindFirstChild` and returns nil silently.

`freecam`, `free_cam`, `CameraType` and `ViewportFrame` appear in none of the extracted blocks,
so freecam is not one of the loaded Luau scripts — it is native, driven from the panel at
`0x140437720`, which is why its code is in `.text` and readable.

## The settings function and the feature surface

Every feature panel is built inside one very large function at `0x1404351e0` (3,110 lines in the
listing, and it keeps going past the 16 KB window these tools disassemble). The string references
in it, in order, are the feature inventory and the exact order of each panel's controls:

```
AUTO FISH      Enabled, Key, Cast %, Auto Shake, Auto Catch, Instant Catch, %
MAIN / ##a0    Enabled, Key, Team Check, Visible Check, Health Check, Sticky Aim,
               Rage Method -> Rage Type / Resolver
SELECTION/a1   Distance, Sensitivity, Hit Part, Aim Type
OTHER / ##a2   Prediction (X, Y), Smoothing (X, Y), Field Of View (Filled, Glow, Size, Style)
SILENT / s0    Enabled, Key, Team Check, Visible Check, Health Check, Sticky Aim,
               Magic Bullet + its own key
##s1           Distance, Hit Part, Head % / Body % / Legs % / Arms %, Method
##s2           Prediction (X, Y), Hit Chance, Field Of View (Filled, Glow, Size, Style)
```

Later in the same region: `##t0`/`##t1` triggerbot (Key, Hitbox Multiplier, Release, Delay),
`##e0`–`##e1x` ESP (box type, fill, health bar/text/armor, skeleton, head dot, chams, tracer,
name/profile/equipped, crosshair `##x0`, radar `##x1`, OOF arrow `##x2`, target HUD `##x3`),
`##m0` movement (no-clip, click TP, infinite jump, flight, speed method), `##m1` hitbox
(part, visualize, size, team/health check), `##m2` desync + timer manipulation,
`##np0`–`##np2` NPC editor, `##tm0`–`##tm2` teams, `##o1`/`##o3` overlay and general settings.

The hitbox type strings `Client-Sided` / `Server-Sided`, the click-TP methods `Character TP` /
`Camera TP`, the silent methods `Legacy` / `Memory` / `Velocity` / `Magic-Bullet` /
`Redirection` / `Experimental` and the ESP box types `Bounding` / `Corners` / `Cube` / `2D` / `3D`
all come from the same string block, so the option sets are known exactly even where the
implementation pages are not.

## Listings produced

| directory | content |
|-----------|---------|
| `matcha_live/listings/features/` | 49 listings, one set per feature keyword (`silent_method`, `aimbot`, `triggerbot`, `hitbox`, `movement`, `freecam`, `desync`, `npc_editor`, `overlay`, `teams`, `camera_light`, `esp_*`) plus `index.txt` mapping feature -> function starts |
| `matcha_live/listings/*_0x*.asm` | 400 handler listings from the name-table and code-pointer-array sweep (`tools/map_features.py`) |
| `matcha_live/listings/freecam.asm`, `spectate.asm`, `teleport_to.asm` | the three hand-anchored features |
| `matcha_luau/` | 31 script blocks, 439 KB, plaintext from the heap |

What these listings are **not**: complete implementations. The panel/tick code that reads the
config and each feature's actual effect are in different places, the effect side frequently goes
through indirect calls stored in the 281 code-pointer arrays (`tools/map_features.py` reports
them), and 41.5 % of the image, including 22 `.text` pages, is still ciphertext.

## To recover more

1. Turn the features on in Matcha while the client runs (freecam with its key, teleport, spectate,
   and each silent method in turn) so their handlers execute.
2. Re-run `dump_matcha.py` against the same pid — it merges, and reports `+N this run` per section.
3. If the ciphertext cluster at `0x1400c9000`–`0x1400e4000` shrinks after a feature is used, that
   cluster is that feature's code and it is then readable.
4. For anything still encrypted after that, the remaining option is a write/execute watch on the
   protector's decrypt stub (debugger, or an injected DLL that hooks it), which is invasive and is
   not done by these tools.

## A real analysis environment on the image (this session)

The capstone scripts in `tools/` are fine for targeted questions, but two things needed more
than a linear disassembler: a way to read the obfuscated `.<M$` code, and a way to tell tampered
bytes from real ones. Both are now in place.

**rizin 0.9.1** is unpacked at `_rea/rizin/rizin-win-installer-clang_cl-64/bin/rizin.exe`
(gitignored, `_rea/`). Useful invocations against `matcha_live/app.exe.rebuilt.exe`:

```
rizin -q -e bin.relocs.apply=false -c 's 0x14209e88a; af; afi'   # function metadata + xrefs
rizin -q -e bin.relocs.apply=false -c 's 0x14209e88a; pdf'       # full listing
rizin -q -e bin.relocs.apply=false -c 's 0x14209f1ea; pdj 40'    # JSON disassembly
```

`af` on a mid-function address still produces a usable profile (`afi` prints size, blocks,
`call-refs`, `data-refs`, `code-xrefs`); on the silent-aim consumer it reported 13296 bytes,
179 basic blocks and a `data-refs` list containing every silent-aim global - a fast way to see
which globals a block owns. `pdc` (the pseudo-decompiler) does **not** exist in this build, and
`pde` follows the `jmp +1` obfuscation into garbage, so the listing tool below is the one to use.

Ghidra was considered and rejected for now: the 11.x release needs a JDK 17+ (the machine has
Java 8) and, at the link speed measured here (~250 KB/s), the JDK + Ghidra download is ~45
minutes, followed by auto-analysis of a 96 MB obfuscated image. The exact commands, if a long
run is ever acceptable: install Temurin 21, then `ghidra_11.2.1_PUBLIC/support/analyzeHeadless
<proj> matcha -import app.exe.rebuilt.exe -processor x86:LE:64:default -loader BinaryLoader
-baseAddr 0x140000000`.

### `tools/deobf_list.py` - reading past the junk

Most of what looked like "obfuscation" in earlier notes is one of two mechanisms, and they need
different handling:

* **transparent jumps**: `e9 00 00 00 00` (jump to the next instruction) and
  `e9 01 00 00 00 XX` / `e9 02 00 00 00 XX YY` (jump over 1-2 junk bytes). `deobf_list.py` drops
  them and the bytes they skip. Measured share: `.<M$` 45,289 of 9,623,911 entries (0.5 %),
  `.<:p` 44,898 of 17,483,230 (0.3 %), `.text` 6 of 1,508,095. **So transparent jumps are rare** -
  they are not the reason the section is hard to read, and any earlier statement that "every real
  instruction is followed by `jmp +0` decoys" is wrong at this scale.
* **inert instructions**: `stc` / `clc` / `cmc`, `xchg al, al`, `mov al, <imm>` before a
  flag-setting comparison, `cmp rsi, <random>` - real instructions that execute, do nothing
  useful, and break naive pattern reads. These cannot be filtered by a byte pattern; read the
  arithmetic and ignore them.

Undecodable byte runs (data islands, jump tables, float pools) are the actual bulk:
`.text` 7,326 entries, `.<M$` 554,546, `.<:p` 1,700,024.

### Correction: impossible-looking bytes are dead code, not tampering

An earlier version of this section claimed the image was byte-tampered. **That was wrong**, and
the live process disproves it. The bytes at `0x1400ffe72`, inside the silent-aim tick, are

```
0001400ffe6d  e85c371002                      call 0x1422035ce
0001400ffe72  b8488d95d0 0000 0000 488b0d77    mov eax, 0xd0958d48     <- would fault
0001400ffe7a  488b0d77b48c00                  mov rcx, [rip + 0x8cb477]
```

Three measurements settle what it is:

1. A live read of the same page returns exactly these bytes (`pageverify.py`, 7 pages around
   `0x1400ffe00`-`0x140105000`, **0 differing bytes**), so this is not a dump artefact.
2. The page protection is `0x20` = `PAGE_EXECUTE_READ` and the bytes do not change over time, so
   the process never rewrites them either.
3. The instruction that reaches the block is guarded:
   `cmp dword ptr [rip+0x8cb3dc], 6` reads `0x1409d0aec`, which is **0** at runtime, and
   `jne 0x1400fff3b` therefore always jumps over it. The junk never executes.

So this is classic anti-disassembly dead code behind a never-taken branch — the branch condition
is a global that stays 0 - not a corrupted page. The same reading applies to `0x140108e4e`
(`a6 24 8c 00` before a `jne`). Only 12 such runs exist in the whole 6 MB `.text`, which is what
you would expect from deliberately planted traps rather than systematic corruption.

**Consequence:** all addresses in these documents stand; no listing drifts. What a linear
listing cannot tell you is whether a run of instructions is *reachable*, so a block that looks
impossible is a hint to look for the guard, not a hint of tampering. `tools/unstuff.py` keeps
the stray-byte detector for the case where a genuine insertion is suspected, but no site in this
build has needed it.

`tools/pageverify.py` remains useful for the opposite case - confirming that the stored image
still matches a live process, which is how the claim above was falsified. It reads given pages,
diffs them against `image.bin` and prints both decodings per differing run.

```
python tools/pageverify.py matcha_live/image.bin app.exe 0x1400ffe00 0x140100200
python tools/pageverify.py matcha_live/image.bin app.exe --range 0x1400ff000 0x140100000
```

Read-only (`QUERY_INFORMATION | VM_READ`), no debugger, so the anti-debug path that killed the
read-watch attempt is not involved. It re-launches itself elevated because `app.exe` runs as
administrator, and it checks the process exists *before* elevating so it cannot leave a UAC
prompt for a target that is not running.

### `tools/fn_profile.py` - what a function touches

One line per function: byte range covered, every direct call, every RIP-relative global with a
string preview, and whether the walk ended on a `ret`. It is how the silent-aim callees were
identified in one pass: for example `0x1400ffd50` reports the string references `Model`, `Tools`,
`Handle`, `Crossbow` and `Bow`, which is the self-weapon filter described in
`MATCHA_SILENT_AIM_SOURCE.md`.

```
python tools/fn_profile.py matcha_live/app.exe.rebuilt.exe 0x1400ff500 0x1400ffbb0
```

## How Matcha touches the game: direct syscalls (measured, this build)

This is the answer to the question that stayed open for several sessions - why a breakpoint on
`WriteProcessMemory` / `NtWriteVirtualMemory` never fired even during a live match.

**Matcha does not call any exported memory API.** It keeps a ten-entry table of syscall numbers
at `0x1406f9000` and a dispatcher pointer at `0x1406f9014`, and every memory operation goes
through a three-instruction stub:

```asm
mov r10, rcx
movzx eax, word ptr [0x1406f9000 + 2*i]   ; syscall number for this operation
jmp qword ptr [0x1406f9014]               ; -> ntdll's `syscall` instruction
```

The dispatcher resolves to `ntdll+0x165d92` = `0x7ff807595d92` on this run, which is the
`0f 05` of the exported stub itself (`... 75 03 0f 05 c3 cd 2e c3 ...`). `ret` after `syscall`
returns straight to the stub's caller, so the exported function is never entered and no
breakpoint on it can fire.

### The table, decoded against this machine's own ntdll

Numbers were not taken from a table in this document: for every export in the live `ntdll.dll`,
the tool reads the stub's own `mov r10, rcx; mov eax, imm32` and records the number, then looks
up the numbers Matcha stores. Output of `python tools/matcha_syscalls.py`:

| cell | address | SSN | syscall |
|---|---|---|---|
| 0 | `0x1406f9000` | `0x3f` (63) | `NtReadVirtualMemory` |
| 1 | `0x1406f9002` | `0x3a` (58) | `NtWriteVirtualMemory` |
| 2 | `0x1406f9004` | `0x23` (35) | `NtQueryVirtualMemory` |
| 3 | `0x1406f9006` | `0x50` (80) | no matching stub on this machine |
| 4 | `0x1406f9008` | `0x19` (25) | `NtQueryInformationProcess` |
| 5 | `0x1406f900a` | `0x26` (38) | `NtOpenProcess` |
| 6 | `0x1406f900c` | `0x0f` (15) | `NtClose` |
| 7 | `0x1406f900e` | `0x36` (54) | `NtQuerySystemInformation` |
| 8 | `0x1406f9010` | `0x117` (279) | `NtLockVirtualMemory` |
| 9 | `0x1406f9012` | `0x18` (24) | `NtAllocateVirtualMemory` |

Cell 3 is the one gap: `NtProtectVirtualMemory`'s ntdll stub on this machine is a `jmp` thunk
(`e9 40 92 11 00` -> `0x7ff8076b0015`, a private RWX page, i.e. something has hooked it), so the
number cannot be read from the stub the way the others can. `0x50` is `NtProtectVirtualMemory` on
current Windows 11 builds, but on this machine that is an inference, not a measurement.

Three further indirect cells point inside `app.exe` rather than into ntdll -
`[0x1406f9028] = 0x14059107d`, `[0x1406f9038] = 0x1405911bb`, `[0x1406f9040] = 0x140591089` -
so they are ordinary in-process thunks, not syscalls.

### The handle is Roblox, proven

`[0x1409d3a58]`, which the consumer passes as `rcx` (the `HANDLE` argument), held `0xd58`.
Duplicating that handle out of `app.exe` and asking for its process id gives **6008**, which is
`RobloxPlayerBeta.exe`. The tool does this check with `PROCESS_DUP_HANDLE` + `DuplicateHandle` +
`GetProcessId`; it prints the owner pid, so the claim is reproducible on any future run instead
of being taken on trust.

### What that means for the stubs the code uses

The two stubs the silent-aim code calls are therefore, by argument order
`(handle, base_address, buffer, size, &written)`:

* `0x140475420` -> cell 0 -> **`NtReadVirtualMemory`**
* `0x140475430` -> cell 1 -> **`NtWriteVirtualMemory`**

and the consumer at `0x14209ee8a` really does
`NtWriteVirtualMemory(handle_to_roblox, address, &record, 0x24, &written)`. Earlier documents
described this call as an opaque "runtime dispatch"; it is now a named syscall with known
arguments. It also means the earlier write-watch measurements were correct *and* uninformative:
nothing was missed, the calls simply never go through the functions that were instrumented.

Everything the client sees from Matcha therefore arrives as a raw `NtWriteVirtualMemory` on a
handle to the client process - the same mechanism our own external uses.

### Reproducing

```
python tools/matcha_syscalls.py          # finds app.exe, prints the table, the Nt/Syscall
                                         # names for this Windows build, and the handle owner
```

## Authentication: what it is, and why there is nothing to flip in the live process

### Measured

A read-only full snapshot of the running `app.exe` (pid 36392, 1046 regions, 559 MB) was taken
with `tools/proc_dump.py 36392 --out matcha_heap` and searched. The following strings exist
**only in the live heap**, never in the on-disk image (all strings in the module are xorstr'd):

| VA in process | String | Region |
|---|---|---|
| `0x6b87d0` | `https://keyauth.win/api/1.2/` | private RW 0x37000 at `0x6b8000` |
| `0x15f000` | `\matcha\auth.exe` | private RW page at `0x15f000` |
| `0xfc87f0` | `Nucleus Auth Window` | mapped R 0x88000 at `0xfc8000` (pagefile-backed, unnamed) |
| `0x4b1af680` | `{"success":true,"code":68,"message":"Successfully fetched online users.","users":[{"credential":"d4174097"},…]}` | private RW |

So the licence system is **KeyAuth 1.2**, and a KeyAuth client has actually run inside this
process: the JSON response above is KeyAuth's `fetchOnline` reply, stored verbatim.

`\matcha\auth.exe` is a *path* string, but no such file exists under the loader folder and no
process with that name is running; the folder holds only `loader.exe`, `map.exe`, `app.exe`
and `usermode\`. `Nucleus Auth Window` is a window class/title string in a hidden mapped blob
of which no window instance exists (the process owns exactly three windows: the NVIDIA overlay,
`MSCTFIME UI` and `Default IME`).

### State of the live process

* No outbound sockets. The only socket is `127.0.0.1:8765 LISTENING`, the local MCP server
  (`http://127.0.0.1:%d/mcp`). The KeyAuth calls ran once at startup and are finished.
* No login window, no auth tab in the GUI layout (see `MATCHA_GUI_LAYOUT.md`), so there is
  no post-start gate the user could be shown or could bypass in this instance.
* For that reason a runtime patch of the *running* process has nothing to disable: whatever
  "authenticated" flag exists was set once before the menu appeared and nothing re-checks it.

### The signed request builder (Matcha's own backend, separate from KeyAuth)

`0x1400c7b00` builds the signed URL parameters and is the only function that touches them:

* `lea r8, [0x14065b430]` / `mov r9d, 7` -> appends `"&nonce="`
* `lea r8, [0x14065b464]` / `mov r9d, 5` -> appends `"&sig="`
* neighbouring literals: `"signature"` `0x14065b458`, `"success"` `0x14065b470`
* the surrounding 0x1000-byte run of `.rdata` also holds the nlohmann::json error strings,
  i.e. this is the request+builder used for every backend call, not just auth.

### Consequence

A local auth bypass would have to patch the **startup** sequence of `app.exe` (the KeyAuth
`init`/`license` handling and the branch that reads `success`), because that is where the one
and only decision is made. Those strings and that code are decrypted at runtime, so the exact
comparison cannot be read out of the image at rest; it has to be caught while a login is
running. Nothing has been patched, and no bytes have been written to Matcha or Roblox.

### Reproducing

```
python tools/proc_dump.py 36392 --out matcha_heap      # ~90 s, 560 MB, read-only
grep -inE "keyauth|auth\.exe|Nucleus|success" matcha_heap/strings.txt
```

`matcha_heap/` and `matcha_auth/` are gitignored snapshots, not project files.
