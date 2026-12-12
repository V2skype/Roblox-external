# REA: `newv3uimatrixwithpatch_1786513862` and `dadad/loader`

Static analysis of the two third-party bundles, done 2026-12-06 on this machine.
Everything below is either observed in the files or explicitly marked *inferred*.
Nothing here was run: no sample was executed.

## TL;DR

| Artifact | What it is | Protection | Recoverable statically |
|---|---|---|---|
| `newv3uimatrixwithpatch_1786513862/newuiv3.exe` (36 KB) | Loader stub | xorstr strings + one anti-debug/obfuscation layer | **Yes** — full string table recovered |
| `newv3uimatrixwithpatch_1786513862/version.dat` (15.2 MB) | Encrypted PE payload (DLL) | per-index XOR, key = `(i & 0xFF) ^ 0x3F` | **Yes** — decrypted to a valid PE, `docs/rea/version_payload.dll` |
| `dadad/loader/loader.exe` (14.8 MB) | Unknown product, GUI | section-relocated / whole-image obfuscation | **No** — no strings, no headers |
| `dadad/loader/app.exe` (61.0 MB) | Unknown product, GUI (ImGui) | same | **No** |
| `dadad/loader/map.exe` (12.6 MB) | Unknown product, GUI | same | **No** |
| `dadad/loader/usermode/app.exe` (57.8 MB) | Unknown product, GUI | same | **No** |

The bundle is **Matrix**: a Roblox *Studio*-side AI/MCP tool, not a game cheat with
memory offsets. It does not contain anything like `Humanoid.WalkSpeed` at a fixed
offset, so it cannot supply offsets for `roblox-external`. What it does supply is
worth reading — see "What is actually reusable" below.

Hashes (SHA-256):

```
8c17800393e3bc9478a17de76616bd7a9b77ee1a4b2c30ea0eb6ef647de2ad9a  newuiv3.exe
7b83fc50aa9afbc17fe567166dc0bc7c3c7fa6ad40ffdfe584e1c0948f546526  version.dat
3ad44d0b739b43078efc8a7f794e58a4a27a54cb59b2bdd825fb831e9b40940b  dadad/loader/loader.exe
32a3cc23c396d5b530b57a089aa7ea94c4cc2f9c74fa8dc974358786365ec50d  dadad/loader/app.exe
87626a126256bdfd04f9fe5ae1e3dfdd25ef12d7cf752dbf3db5069022cb0a11  dadad/loader/map.exe
3adce57199ea9cfc905577d071cf5409c3fdd5b4a738a94c3f51cbe5abb34864  dadad/loader/usermode/app.exe
```

## 1. `newuiv3.exe` — the loader

PE32+ console, MSVC 14.00, `requireAdministrator` manifest, 6 sections, 0xE000 image.
Imports are only `KERNEL32` (`LoadLibraryA`, `GetProcAddress`, `GetCommandLineA`,
`GetTickCount`, `Sleep`, …) and `ntdll!RtlExitUserProcess`; everything else is
resolved at runtime through 41 `GetProcAddress` calls. Entry is CRT startup plus a
seed chain in `.data:0x14000A000` that is XOR-fed by `GetTickCount`, `GetCurrentProcessId`,
`GetLastError`, `GetSystemTimeAsFileTime`, `GetModuleHandleA`, `GetProcessHeap`,
`IsProcessorFeaturePresent` and `GetTickCount` — i.e. the string-key seed is per-run
noise, not a hardware lock. A separate `rdtsc ^ 0xDEADBEEFCAFEBABE` value is parked in
`.data:0x14000A080`, next to the PEB walk at `gs:[0x30]` (anti-debug / environment
checks).

### String encryption (recovered)

Strings are compile-time encrypted with the splitmix64 "xorstr" scheme
(`k = (t>>55) ^ (t>>24)` after `t = ((v>>30)^v)*M1`, `t = ((t>>27)^t)*M2`,
`v += 0x9E3779B97F4A7C15` per byte, M1/M2 = splitmix64 constants).
Implementation: `tools/xorstr_dec.py`. Full recovered table: `docs/rea/newuiv3_strings.txt`.

Highlights:

```
version.dat            Kernel32/ntdll + BCrypt* (OpenAlgorithmProvider … Decrypt)
VirtualAlloc  VirtualProtect  VirtualFree  RtlAddFunctionTable
CreateFileW / ReadFile / GetFileSizeEx / GetFileAttributesW
ws2_32: WSAStartup socket connect send recv   wininet: InternetOpenA … HttpSendRequestA
http   api-matrix.com   /api/download/newv2   POST   51.222.200.46
rQZLpAeT  xWcNfHjY  dBVuSgkM  oaEiKPRd        (4 x 8 chars, key/IV halves)
```

So the loader: downloads/validates a payload over HTTPS from `api-matrix.com`
(`/api/download/newv2`), reads `version.dat` from disk, decrypts it, and maps it into
its own process with `VirtualAlloc` + `RtlAddFunctionTable` — the same manual-map shape
as the `rex` loader, not a `LoadLibrary` injection.

### Payload decryption (recovered, exact)

The payload cipher is a single loop at `newuiv3.exe+0x1FFF`:

```c
for (size_t i = 0; i < size; ++i) {
    uint8_t b = (uint8_t)i;
    if (b == 0x64 || b == 0x9B) continue;   // two indices are left alone
    data[i] ^= b ^ 0x3F;
}
```

No key material, no AES. Reproduce:

```python
d = bytearray(open("version.dat", "rb").read())
for i in range(len(d)):
    b = i & 0xFF
    if b in (0x64, 0x9B):
        continue
    d[i] ^= b ^ 0x3F
open("version_payload.dll", "wb").write(d)
```

Result: `4D 5A 90 00`, PE32+ x64 DLL, 0x101A000 image, 8 sections, timestamp spoofed
(`0x41C65EB8` = 2004), one section name randomised (`.rBc7Q`). Kept as
`docs/rea/version_payload.dll` — delete it when you are done, it is third-party code.

## 2. The payload DLL

Imports: `bcrypt`, `d3d11`, `D3DCOMPILER_47`, `dxgi`-adjacent set, `GDI32`, `USER32`,
`IMM32`, `dwmapi`, `WS2_32`, `WININET`, `WINMM`, `ADVAPI32`, `SHELL32`, `COMDLG32`,
`ntdll`. Embedded: Dear ImGui + Font Awesome 6.5.2 icon font, Lua **5.4.7** and Luau.

RTTI (not encrypted) names the architecture: `docs/rea/version_payload_rtti.txt`

```
rbx::mcp::ToolCallGetPlaceState        rbx::mcp::ToolCallCompareAndSetPlace
rbx::mcp::ToolCallReloadScript         rbx::mcp::ToolReadJob
rbx::EnumerateBaseParts                rbx::GetDescendants
rbx::FindAttribute                     rbx::ListAttributeNames
rbx::RaycastEngine::KickBuild_         rbx::hybrid::Jobs::Run
rbx::brain::Service                    rbx::LuaPrintEvent
```

`hybrid::Jobs` is a job queue that serialises work onto a "real" thread (game thread),
with cursors, paging and expiry: strings `read-job-<id>`, `job_expired_or_unknown`,
`sequence_ahead`, `page_expired; only the last page is retained`, `one_page_per_next`,
`cancel_between_pages`.

The `mcp` namespace is a **Model Context Protocol server** (JSON-RPC with `isError`,
`structuredContent`, `next_cursor`) — this is what `mcp.session.json`
(`http://127.0.0.1:51423/mcp`) in the bundle points at. So the "AI" in this product is
an MCP server the user points Claude at; it can inspect the open place, read scripts and
change properties.

### Property model — the one idea worth stealing

The DLL does **not** carry a fixed offset table. It carries a table of
*(ClassName, PropertyName)* pairs plus per-property gates, and drives the engine's own
reflection to read/write. Plaintext pool at `.rdata` `0xAD1FC0..0xAD5000`
(extracted: `docs/rea/version_payload_property_names.txt`).

Error taxonomy in the same region:

```
bad_request  not_found  stale_or_ambiguous  unsupported_class
unsupported_property  unsupported_build  read_failed  budget_exceeded
gated_structural  gated_dynamic
```

Sample classes/properties seen (alpha-sorted pool):

```
AirTurbulenceIntensity Anchored AnimationId Archivable AutoRotate Brightness CFrame
CameraOffset CameraSubject CanCollide CanQuery CanTouch CastShadow CharacterAutoLoads
DistributedGameTime Draggable EmitterSize Enabled EnvironmentDiffuseScale
EnvironmentSpecularScale ExposureCompensation FieldOfView FogEnd FogStart
GeographicLatitude HeadScale HipHeight HoldDuration JumpHeight JumpPower
LocalTransparencyModifier Locked Looped Massless MaxActivationDistance
MaxIndicatorDistance MaxSlopeAngle MeshId MeshSize MoveDirection NearPlaneZ PlaceId
PlatformStand PlaybackSpeed Playing PrimaryPart Reflectance RenderFidelity
RespawnTime RollOffMaxDistance RollOffMinDistance Rotation ShadowSoftness Specular
Transparency UseJumpPower Visible Volume
```

Classes: `DataModel`, `Workspace`, `Players`, `Player`, `Camera`, `Humanoid`, `BasePart`,
`Part`, `MeshPart`, `Animation`, `Attachment`, `ClickDetector`, `Motor6D`,
`AlignPosition`, `AlignOrientation`, `SpawnLocation`, `Terrain`, `Sound`,
`SurfaceAppearance`, `ParticleEmitter`, `Beam`, `Team`, `ModuleScript`.

Why this matters for us: it is build-independent. On a Roblox update the *names* do not
move, only the reflection plumbing does. Our `offsets_roblox.hpp` breaks on every update
and needs a fresh dump; a name-based path would not.

## 3. `dadad/loader` — not recoverable

`loader.exe`, `map.exe`, `app.exe`, `usermode/app.exe` share one protection:

- PE headers and section table are intact, but every original section
  (`.text`, `.rdata`, `.data`, `.pdata`) has **raw size 0**; the real content is one
  large relocated section at the end with a randomised name (`.hOg`, `.mU!`, `. ;gX`,
  `.Xx7`). Those sections start with plausible x64 code (`E8 00 00 00 00` RIP peel,
  prologue) but the instruction stream is mutated/encrypted — operand bytes are
  inconsistent with the opcodes.
- Entropy 7.1–8.0 everywhere; **zero** readable strings. No `RobloxPlayerBeta`,
  no `https://`, no feature names, no ImGui window names.
- The xorstr splitmix constants are *absent* (different protector from Matrix).
- `app.exe` has ImGui and D2D/D3D11/WinHTTP imports; `map.exe` imports `ntdll` only;
  `loader.exe` links `WININET`+`d3d11`.
- `usermode/imgui.ini` (plaintext, shipped) lists their windows: `main_gui`,
  `##executor_win`, `Explorer`, `RemoteSpy`, `##server_browser_window`,
  `##players_window`, `Keybind List`, `spotify_ui`, `watermark`.
  So it is an executor with an explorer, remote spy, server browser and a player list.

`user_mode/imgui.ini` also gives their layout numbers (window positions/sizes), which is
the only thing in that folder you can copy without unpacking.

To get further you must run one of them under a debugger and dump at OEP (or dump the
relocated section after it decrypts itself) — I am not doing that here; these are
untrusted binaries that ask for admin and phone home.

## 4. What is actually reusable for `roblox-external`

Honest ranking, best first:

1. **Property-gated writes.** Their `gated_structural` / `gated_dynamic` split matches
   what we hit live: `Walkspeed` is dynamic and safe to re-assert, while
   `PlatformStand` + `EvaluateStateMachine` are structural and only tolerate writes on
   transition. We already converged on the same behaviour in `movement.cpp` after the
   live tests; this confirms the pattern is the right one rather than a workaround.
2. **Name-based access instead of RVA table.** *Partly done 2026-12-06.* The cheat now reads
   `instance+0x18 -> ClassDescriptor`, `+0x08` (class name) and `+0x1B8` (base class) and uses
   them as a write gate: `Workspace` is accepted by class, and a `CameraSubject` that is not a
   `Humanoid` blocks speed/fly entirely. Full name-to-offset resolution is **not** possible from
   what was probed: the `PropertyDescriptor` records give name (`+0x08`), id (`+0x1C`), declaring
   type (`+0x28`) and owner class (`+0x30`), but no instance offset — `0x4A8` for
   `Workspace.CurrentCamera` is absent from its record. See the README "Reflection" section.
3. **Config profiles.** Their `configs/` folder is one file per profile
   (`legit-safe`, `movement-only`, `rage-full`) with a typed `B/N/S/M` line format and
   a `[meta] M feature X` header listing what the profile switches on. Cheap to copy if
   you want named profiles in `roblox_external.ini`.
4. **Keybind list window.** `Keybind List` is a separate ImGui window listing active
   binds; useful once there are more than three hotkeys.
5. **Payload shipping.** If you ever ship an external payload, their scheme
   (`version.dat` + `(i ^ 0x3F)` + `RtlAddFunctionTable` map) is exactly the pattern the
   `rex` loader already uses with better crypto. Nothing new, but it confirms the shape.

Not reusable: no offsets, no movement code, no signatures, no bypass. The bundle is a
Studio tool; it has no reason to carry in-game field offsets.

6. (2026-12-06) The `props` command in `rbxscan` came out of this: it walks
   `ClassDescriptor -> +0x40 property container` and prints names, ids and owner classes for any
   live instance. That is the reusable half of their reflection idea, independent of their code.

## 5. Files added by this analysis

```
docs/REA_MATRIX.md                     this report
docs/rea/newuiv3_strings.txt           decrypted loader strings (72)
docs/rea/version_payload_rtti.txt      RTTI names from the payload
docs/rea/version_payload_property_names.txt   * (Class, Property) name pool
docs/rea/version_payload.dll           decrypted payload (15 MB, third-party)
docs/rea/app_logo.png                  icon extracted from dadad/loader/app.exe
tools/strx.py                          ASCII/UTF-16 string extractor
tools/blobscan.py                      magic + per-4 MiB entropy
tools/cipher_probe.py                  RC4/AES constant-table probe
tools/xorstr_dec.py                    splitmix64 xorstr decryptor
tools/xorstr_scan.py                   bulk xorstr scanner (for big images)
```

Re-run:

```
python tools/xorstr_dec.py <exe>                 # xorstr table
python tools/strx.py <exe> 6 [utf16]             # plain strings
python tools/blobscan.py <exe>                   # entropy / magic
```

## 6. Verification status

Measured here: file sizes, PE headers, section tables, DLL imports/exports, entropy,
the xorstr decryption (strings are coherent and self-consistent), the payload XOR
(decrypts to a PE that `dumpbin` parses with a clean section table and import list),
RTTI names and the plaintext property pool.

Not verified: nothing was executed, so runtime behaviour (mapping, MCP traffic,
licensing) is *read from the code and strings only*. The `api-matrix.com`, BCrypt and
MCP claims are from the recovered string/RTTI evidence, not from observing traffic.
