# Matcha live dump 2026-12-15 — what is recoverable

Dump: `dadad_live/proc/dump.bin` (+ `map.txt`, `regions.txt`, `strings.txt`, `strings16.txt`).
Target: `C:\Users\janos\Downloads\dadad\loader\usermode\app.exe`, PID 32308, 60,557,824 bytes on
disk, elevated. Read-only snapshot via `tools/proc_dump.py`: 1047 regions, 578,596,864 bytes.

## TL;DR

There is **no silent-aim Lua source** in this dump. The built-in silent aim is native engine code.
The Luau name `get_silent_aim_target` is an engine binding (a getter), not a script function.
`tools/carve_lua.py` recovered 44 plaintext Lua blocks (357,876 bytes -> see
`dadad_live/scripts/manifest.txt`); the only block mentioning silent aim is the AI prompt
(`034_does.lua`), which lists executor APIs and contains no aim logic. The big block is the
Rivals skin-changer GUI (209,937 bytes), unrelated to aim.

The best source-level description of Matcha's silent-aim pipeline remains
`docs/reference/MATCHA_SILENT_AIM_SOURCE.md` (previous build, base `0x140000000`). This dump is a
newer build (60.5 MB vs 52.8 MB) with shifted addresses; the same architecture is present.

## New dump: measured addresses (this build, base `0x140000000`)

PE sections (from the mapped image at `0x140000000`):

| section | VA | vsize |
|---|---|---|
| `.text` | `0x140001000` | `0x5dd248` |
| `.rdata` | `0x1405df000` | `0x11a424` |
| `.data` | `0x1406fa000` | `0x2e73a8` |
| `.$4A` | `0x140a10000` | `0x24b7a58` |
| `.)[n` | `0x142ec9000` | `0x39bd398` |

### Engine bindings exposed to Luau

- Registration table (pairs `{const char* name, void* fn}`) at `0x14063a8d0`.
  - `0x14063a920` `get_aimbot_target` -> `0x1401d92a0`
  - `0x14063a930` `get_triggerbot_target` -> `0x1401d92e0`
  - `0x14063a940` `get_silent_aim_target` -> `0x1401d9320`
- The three functions are identical getters. Example `0x1401d9320`:

```asm
sub rsp, 0x28
mov rax, qword ptr [rip + 0x7f3025]   ; 0x1409cc350
test rax, rax
jne ok
call 0x14052e0d0                      ; no result
mov eax, 1
add rsp, 0x28
ret
ok:
lea rdx, [rsp + 0x38]
mov qword ptr [rsp + 0x38], rax
call 0x1401b0b80                      ; Lua push of the target handle/value
mov eax, 1
add rsp, 0x28
ret
```

- Globals returned by the getters: `0x1409cc350` (silent-aim target), `0x1409cc370` (aimbot
  target), `0x1409cc380` (triggerbot target). All were 0 in this snapshot (no engagement).

### Writers of the silent-aim target global (`0x1409cc350`) in `.text`

Found by scanning RIP-relative operands in `0x140001000..0x1405de248`:

```
0x140106288  mov rbx, [0x1409cc350]
0x14010a243  mov [0x1409cc350], r13      ; clear (no candidate)
0x14010a2d3  mov [0x1409cc350], r13      ; clear (no candidate)
0x14010a544  mov [0x1409cc350], rbx
0x14010a5b2  mov [0x1409cc350], r13
0x14010a5d4  mov [0x1409cc350], r13
```

Aimbot target (`0x1409cc370`) writers: `0x1401092db`, `0x1401093e0`, `0x1401098ab`,
`0x140109bf7`, `0x140109d87`.
Triggerbot target (`0x1409cc380`) writers: `0x14010a9a1`, `0x14010aa4f`, `0x14010aa6e`.
These sit in the per-frame native targeting code `0x140106000..0x14010b000`.

### Method name pool

`0x140662dd0`: `Experimental`, `Legacy`, `Memory`, `Position`, `Velocity`, `Magic-Bullet`,
`Redirection` (adjacent pools `Static/Slippery/...`, `Bounding/Bottom`, `Server-Sided/Client-Sided`).

### Syscall dispatch stubs

Old build used one stub at `0x140475430`. This build has a run of 10 stubs from `0x1404765e0`
(stride `0x10`), each the same shape: `mov r10, rcx; movzx eax, word [rip+...]; jmp qword [rip+...]`.
All ten have callers in `.text` (the engine's own memory read/write path), so the stub location
alone does not identify a silent-aim writer.

### Live settings (from the config JSON blocks in the dump, `~0x6405xxxx` / `0x3c2xxxx`)

`silent_aim: true`, `silent_method: 3`, `magic_bullet: true`, `magic_bullet_keykey: 1`,
`magic_bullet_keymethod: 2`, `silent_fov: 754`, `silent_range: 10000`, `silent_hitpart: 0`,
`silent_hitpart_chance: [25, 25, 25, 25]`, `silent_prediction: false`, `silent_smoothing: 0.0`,
`silent_sticky_aim: false`, `silent_teamcheck: true`, `silent_wallcheck: false`,
`silent_healthcheck: false`, `silentkey: 69`, `silentkeymethod: 2`.

## What was not recovered

- No plaintext Lua implementation of silent aim, aimbot, triggerbot, ESP or the panel.
- The names `get_silent_aim_target` etc. are exposed by the native engine for user scripts; the
  built-in features' logic is compiled into the engine image and `.text` is not decompiled here.
- The destination / record details from `MATCHA_SILENT_AIM_SOURCE.md` (the 0x24-byte record and
  `ReadPtr([base] + 0x178) + 0xB0` formula) were measured on the previous build; they were **not**
  re-verified on this 2026-12-15 build.
