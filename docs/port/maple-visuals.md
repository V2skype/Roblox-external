# maple `hacks/visuals/` → roblox-external: port study (everything except esp/ and chams/)

Read-only study of `C:\Users\janos\OneDrive\Dokumente\Default Project\.scratch\refs\maple\src\source\hacks\visuals`,
compared against our build (`version-a6be0dc9d0dd480e`, dump in `docs/offsets.json`, measured
corrections in `src/offsets_roblox.hpp`).

Citations are relative to that visuals folder unless a different root is written out:
`lighting/lighting.cpp:75` means
`.scratch\refs\maple\src\source\hacks\visuals\lighting\lighting.cpp` line 75.

Two labels are used throughout, and nothing in this document is a measured in-game result of mine:

* **our dump** — value from `roblox-external/docs/offsets.json` (RbxDumperV2 2.2.5, 01/12/2026).
  Not validated live.
* **measured** — value already recorded as live-verified in `src/offsets_roblox.hpp` with a date.

Maple targets a slightly older client than our dump (its `VisualEngine::RenderView` is `0xC40`,
ours is `0xC50`), so every offset comparison below is a cross-build comparison, not a repro.

---

## 0. What is actually in the folder

| Path | Size | Kind |
|---|---|---|
| `lighting/lighting.h`, `lighting.cpp`, `lightinghelpers.h` | 6 KB / 11 KB / 38 KB | memory writes to Lighting + effect instances + Sky |
| `skyshader/skyshader.h`, `skyshader.cpp` | 0.3 KB / 84 KB | D3D11 pixel-shader replacement in the **game's** device, remote x64 thunks |
| `model/modelviewer.h`, `modelviewer.cpp` | 3.8 KB / 66 KB | own D3D11 renderer into an offscreen target, shown as an ImGui image |
| `model/default/defaultmodel.cpp` | 4.6 MB | GLB blob (binary glTF 2.0, generator `https://3dviewer.net`) |
| `model/custom/tung_tung/tung_tung_sahur_model.cpp` | 9.3 MB | GLB blob |
| `model/gltf/gltfloader.cpp`, `.h` | 43 KB | GLB/GLTF loader, D3D11 textures, bounds/normals |
| `model/3d/mainapi.cpp`, `.hpp` | 21 KB | avatar-3D fetch over WinHTTP (third-party proxy) + OBJ/MTL assembly |
| `model/3d/parsers/objparser.*`, `mtlparser.*` | 17 KB | OBJ/MTL text parsers |
| `model/3d/texture/texturecache.*` | 16 KB | async stb_image decode, 3 worker threads, 512 MB budget |
| `hit/hit.h`, `hit.cpp` | 0.9 KB / 19 KB | pure ImGui drawing (hit tracer / projected limb boxes / skeleton / damage text) |
| `manager/manager.h`, `.cpp` | 1.9 KB / 17 KB | Roblox thumbnail (2D headshot) fetch + SRV cache |

`manager/` is not named in the task but it is the only other thing present, so it is covered in §6.

---

## 1. lighting/ — property writes, no hooks

### 1.1 What runs

`lighting::run_all()` (`lighting.cpp:238-242`) detaches one worker thread (`lighting.cpp:227-235`,
`std::this_thread::sleep_for(50ms)`; `tick_hz()` returns 20 but is unused, `lighting.h:233-235`).
Each tick does `on_worker_tick()` under a `try/catch(...)`:

1. pushes the custom FOV into a second thread's atomics (`lighting.cpp:62-65`, `:24-57`);
2. bails if there is no `game::datamodel` (`:67-68`);
3. resolves `Lighting` as a **child of the DataModel** by class name (`:70-72`);
4. optional lock-lightning baseline (`:74-106`);
5. clock time, ambient, fog, exposure, shadows, then the four post-effect appliers and the skybox
   (`:108-193`).

### 1.2 FOV

`push_fov` clamps degrees to `[1.0, 120.0]`, multiplies by `k_deg2rad = 0.01745329251f` and writes
a float to `camera + Offsets::Camera::FieldOfView` in a tight loop while enabled
(`lighting.cpp:18`, `:46-57`, `:24-37`). **Value**: float radians, i.e. the engine property
`Camera.FieldOfView` stored as radians. UI range is 30–120 deg, default 90 (`gui.cpp:686-690`;
`lighting.h:59-60`).

Our build: `CameraFieldOfView = 0x128` measured (`offsets_roblox.hpp`), identical to maple's
`Camera::FieldOfView = 0x128` (`game/offsets/offsets.h:104`). Reachable externally, no blocker —
plain `WriteProcessMemory` of 4 bytes.

### 1.3 Lock lightning (the "restore what the server set" path)

`lock_lighting` snapshots the property block once (`:75-79` → `_world_capture_lighting`,
`lightinghelpers.h:171-208`) and then every tick rewrites the snapshot back for every field that no
other sub-feature owns: clock params, ambient/outdoor camera, fog start/end/color, exposure,
shadows, brightness (`lighting.cpp:81-103`). "Update Baseline" re-captures (`gui.cpp:753-756` →
`lighting.cpp:195-219`).

This is the single most useful idea in the file: it turns every property edit into a
"value we own" vs "value the place set" distinction, so toggling off restores the map instead of
leaving it corrupted. Port the pattern, not the numbers.

### 1.4 The property block: exact offsets, maple vs our build

All Lighting offsets maple uses (`game/offsets/offsets.h:313-334`) versus our dump:

| Property | maple | our dump | agree |
|---|---|---|---|
| ClockTime (int64, microseconds-of-day) | `0xB0` | `176` = 0xB0 | yes |
| Ambient (Vector3) | `0xB8` | `184` = 0xB8 | yes |
| OutdoorAmbient (Vector3) | `0xE8` | `232` = 0xE8 | yes |
| Brightness (float) | `0x100` | `256` = 0x100 | yes |
| EnvironmentDiffuseScale | `0x104` | `260` = 0x104 | yes |
| EnvironmentSpecularScale | `0x108` | `264` = 0x108 | yes |
| ExposureCompensation | `0x10C` | `268` = 0x10C | yes |
| FogColor (Vector3) | `0xDC` | `220` = 0xDC | yes |
| FogEnd | `0x114` | `276` = 0x114 | yes |
| FogStart | `0x118` | `280` = 0x118 | yes |
| GeographicLatitude | `0x11C` | `284` = 0x11C | yes |
| GlobalShadows (bool) | `0x12C` | `306` = 0x12C | yes |
| GradientTop | `0x138` | `320` = 0x138 | yes |
| LightColor | `0x144` | `332` = 0x144 | yes |
| LightDirection | `0x150` | `344` = 0x150 | yes |
| SunPosition | `0x168` | `360` = 0x168 | yes |
| MoonPosition | `0x16C` | `372` = 0x16C | yes |
| Source (uint32, 0=sun 1=moon) | `0x164` | `356` = 0x164 | yes |
| GradientBottom | `0x178` | `384` = 0x178 | yes |
| Sky (pointer to Sky instance) | `0x1B0` (432) | `440` = 0x1B8 | **no, +8** |
| ColorShift_Top | `0xC4` | `208` = 0xD0 | **no** |
| ColorShift_Bottom | `0xD0` | `196` = 0xC4 | **no** |

The last three rows are the disagreements, and none of them is load-bearing: `ColorShift_*` is two
3-float colours at `0xC4` and `0xD0` whose top/bottom labelling one of the two datasets has wrong
(our dumper lists properties alphabetically, so its order is no evidence of declaration order), and
`Sky` is a pointer we can resolve another way anyway (see below). **Fastest check** for the colour
pair: write `(1,0,0)` to `0xC4` and `(0,0,1)` to `0xD0`, look at the sky gradient, then swap. Until
that check the status is: addresses known within 12 bytes, semantics unverified.

Also note **our `Sky` shortcut**: our dump gives `Lighting+0x1B8` as a direct Sky pointer, where maple
resolves the Sky *child instance* by class name (`lightinghelpers.h:806-807`) with `Sky` at `0x1B0` on
its build. Use our pointer first, validate it as an Instance (`+0x18` class descriptor non-null and
its name reads `"Sky"`), and fall back to the child scan.

### 1.5 Clock time: what else it writes

`_world_apply_clock_time` (`lightinghelpers.h:140-161`):

* `ClockTime` = `hours * 3600 s * 1e6` as `int64`, hours clamped to `[0, 24]` (`:129-133`);
* recomputes the sun itself: `seconds = hours*3600`, `time_of_day = seconds mod 86400`,
  `source_angle = time_of_day * 2π / 86400`, then `_world_true_sun_position(source_angle, seconds,
  latitude)` with latitude read back from `Lighting+0x11C` (`:143-148`);
* `moon = -sun`, `use_sun = sun.y > -0.3f`, `Source = use_sun ? 0 : 1` (`:149-152`);
* writes `SunPosition`, `MoonPosition`, `LightDirection`, `LightColor` (spline over time of day),
  `GradientTop`/`GradientBottom` (two splines, `_world_sky_ambient` / `_world_sky_ambient2`) (`:154-160`).

Constants: sunrise 6 h, sunset 18 h, day 86400 s, solar year 365.2564 d (`:40-47`). Default clock
value 14.0 h (`lighting.h:18`), UI 0–24 h in 0.1 steps (`gui.cpp:691-695`).

The splines are hand-authored keyframe tables (`_world_sky_ambient` at
`lightinghelpers.h:73-99`, `_world_sky_ambient2`, `_world_light_color_for_time` at `:101-113`) —
no game data, so they are safe to copy verbatim, and they are what makes "14:00" actually look like
14:00. Sun altitude also gets the ±23.5° seasonal tilt plus the live latitude
(`_world_true_sun_position`, `:121-127`).

### 1.6 Ambient / fog / exposure / shadows

| Control | Writes | Defaults | UI range |
|---|---|---|---|
| Ambient | `Ambient`=ambient colour, `OutdoorAmbient`, `ColorShift_Top`=outdoor, `ColorShift_Bottom`=ambient; also `GradientTop`/`GradientBottom` when clock time is off (`lighting.cpp:122-134`) | `(0.5,0.5,0.5,1)` both (`lighting.h:20-22`) | colour pickers (`gui.cpp:696-700`) |
| Fog | `FogStart`, `FogEnd`, `FogColor` (`lighting.cpp:155-166`) | start 0, end 500, colour `(0.7,0.7,0.7)` (`lighting.h:42-45`) | 0–1000, 0–3000 (`gui.cpp:704-705`) |
| Exposure | `ExposureCompensation` (`:168-174`) | 0.0 | −5…+5 (`gui.cpp:711`) |
| Shadows | `GlobalShadows` bool (`:176-181`) | toggle off, value `true` (`lighting.h:56-57`) | checkbox |
| FOV | `Camera.FieldOfView` rad (`:46-57`) | 90 deg | 30–120 (`gui.cpp:689`) |

Hard-coded interaction: turning Atmosphere on force-disables Fog every tick
(`lighting.cpp:151-153`) — presumably because the atmosphere pass swallows fog. Keep or drop
deliberately.

Colour inputs are clamped to `[0,1]` per channel in `_world_to_color3`
(`lightinghelpers.h:163-169`).

### 1.7 Post-effect instances: the Luau dependency (important blocker)

Atmosphere, Bloom, Blur, ColorCorrection and DepthOfField are **not created by writing memory**.
If the child instance is absent, `_world_ensure_child` spawns a detached thread that calls
`LuaVM::Execute("... Instance.new('Atmosphere', l) ...")` (`lightinghelpers.h:236-306`, the script is
at `:268`). Teardown of instances maple itself created also goes through Luau
(`:344`, `:383`, `:424`, `:458`), with `creator::destroy` used in the DoF path instead (`:501`).

Everything else is plain writes. Exact values when the instance exists:

| Effect | Offsets (maple / our dump) | Values written |
|---|---|---|
| Atmosphere | Color `0xA0`/160, Decay `0xAC`/172, Density `0xB8`/184, Glare `0xBC`/188, Haze `0xC0`/192 — **identical** | Color `(0.78,0.78,0.82,1)`, Decay `(0.45,0.45,0.5,1)`, Density 0.3, then `Haze = clamp(density*2, 0, 10)`, `Glare = clamp(density, 0, 1)` (`lightinghelpers.h:335-341`; defaults `lighting.h:24-27`; UI density 0–1 `gui.cpp:717`) |
| Bloom | Enabled `0x98`, Intensity `0xA0`, Size `0xA4`, Threshold `0xA8` — **identical** | Enabled=true, intensity 0.4, size 24, threshold 0.95 (`lightinghelpers.h:376-379`; defaults `lighting.h:30-32`; UI 0–5 / 0–50 / 0–4 `gui.cpp:722-724`) |
| Blur | Enabled `0x98`, Size `0xA0` — **identical** | Enabled=true, size 8 (`lightinghelpers.h:415-416`; default `lighting.h:35`; UI 0–55 `gui.cpp:729`) |
| ColorCorrection | maple Enabled `0x98`, TintColor `0xA0`, Brightness `0xAC`, Contrast `0xB0`; **our dump: Enabled 152/0x98, TintColor 208/0xD0, Brightness 220/0xDC, Contrast 228/0xE4** | Enabled=true, brightness 0, contrast 0, tint `(1,1,1)` (`lightinghelpers.h:451-454`; defaults `lighting.h:38-40`; UI −1…+1 `gui.cpp:734-735`) |
| DepthOfField | maple Enabled `0x98`, Far `0xA0`, Focus `0xA4`, Radius `0xA8`, Near `0xAC`; **our dump identical** (`160/164/168/172`) | Enabled=true, far 0.1, focus 50, radius 50, near 0.1 (`lightinghelpers.h:493-497`; defaults `lighting.h:48-51`; UI 0–500, 0–1 `gui.cpp:740-743`) |

Our ColorCorrection offsets differ from maple's four floats by a uniform **+0x30**. That is a
plausible single insertion earlier in the class, but it is a cross-build inference — verify in
ReClass before writing (`Enabled` bool at `0x98` agrees in both, which is a mild sanity signal).

### 1.8 Skybox presets

`_world_apply_skybox` (`lightinghelpers.h:792-828`) fires only when `skybox_enabled` and
`preset in (0, count)`; otherwise it restores the captured values. Presets are an enum
`none, axis, galaxy, heaven, hell, matrix, storm, sunset, night_city, aurora, pink, custom`
(`lighting.h:80-94`); maple's menu declares the same label list (`gui.cpp:75`) but **never wires a
dropdown to `skybox_preset`** in the tree we have — only the sky *shader* checkbox exists
(`gui.cpp:769`). So the preset code is present and dead in this build; the UI you would port is your
own.

Mechanism per preset: write the six Skybox* string properties and sometimes `StarCount` and
`Lighting.Brightness`/`ClockTime`, then force the renderer dirty (`lightinghelpers.h:789`). Examples:

* `axis` — all six faces = `rbxassetid://130664341191149` (`:696-698`);
* `galaxy` — six ids, `StarCount = 10000` (`:700-706`);
* `heaven` — six ids, `Brightness = 1.5` (`:708-714`);
* `hell` — all six = `rbxassetid://128415603056471`, `Brightness = 0.6` (`:716-719`);
* `night_city` — `ClockTime = 22:00`, `StarCount = 8000` (`:755-757`).

Sky property offsets are **identical** to ours: `SkyboxBk 0xE0`, `Dn 0x110`, `Ft 0x140`,
`Lf 0x170`, `Rt 0x1A0`, `Up 0x1D0` (stride 0x30), `StarCount 0x230`, `SunAngularSize 0x224`,
`MoonAngularSize 0x22C`, `MoonTextureId 0xB0` (`game/offsets/offsets.h:565-577`; our dump
224/272/320/368/416/464/560/548/556/176).

Asset ids are normalised to `rbxassetid://<digits>` (`lightinghelpers.h:516-535`).

**String writes are the fiddly part** (`lightinghelpers.h:560-604`): the property is a Roblox
`std::string` with `{data, u32 size @+0x10, u32 cap @+0x18}`. Short values (<16) go inline with
cap=15; longer ones need a remote allocation via `VirtualAllocEx` and a rewrite of the data pointer,
length and capacity. Miss the capacity and the client reads freed memory on the next frame. There is
also no free path — repeated custom-id edits leak a remote page each time it grows.

### 1.9 Reachability, lighting

| Part | External? | Note |
|---|---|---|
| FOV, clock time, ambient, fog, exposure, shadows, brightness, gradient/light vectors | **yes**, pure `WriteProcessMemory` | offsets verified against our dump for everything except ColorShift_Top/Bottom and ColorCorrection |
| Sky string properties | **yes**, but needs the custom string writer + remote alloc | ours has `VirtualAllocEx`/`WriteProcessMemory` already for chams-style work |
| Creating missing Atmosphere/Bloom/Blur/CC/DoF/Sky instances | **no, not from an external without a remote call** | maple uses an in-process Luau VM; we have no equivalent |
| Cache invalidation (`RenderView::LightingValid`, `RenderView::SkyValid`) | **unknown on our build** | our dump has both at `0`; maple's are `0x325` and `0x2DC` on its build (`game/offsets/offsets.h:532-533`). If our build also caches, writes may not show until the client re-evaluates on its own |

That invalidation row is the practical risk of the whole lighting port: the writes are trivial, the
"did it take effect" part is not guaranteed. Cheap empirical test: write `ClockTime` to 06:00 with a
worker at 20 Hz and watch whether the sun moves; if not, the flag is required and must be found
(string `LightingValid` is not a thing — find it by diffing the RenderView struct before/after a
server-side lighting change, or by looking for a `bool` that flips when `Lighting.ClockTime` is set
through a client-side test place).

---

## 2. skyshader/ — replacing the game's sky pixel shader

This is the heaviest module (84 KB of source, ~2.7 k lines). Summary: it compiles its own HLSL, creates
the `ID3D11PixelShader` **inside the game process**, and swaps it in only for the sky pass by
patching the game's `ID3D11DeviceContext` vtable.

### 2.1 Shader source handling

* Source is one embedded C string literal `k_hlsl` (`skyshader.cpp:37-261`), entry point `ps_main`,
  target `ps_5_0`, `D3DCOMPILE_OPTIMIZATION_LEVEL3`, compiled with `D3DCompile` from *our own*
  `d3dcompiler` (`:1870-1897`). The DXBC blob is then written into the target process
  (`RemoteState.dxbc`, `:294`) and materialised by remote code.
* Constant buffer contract (must match byte for byte on both sides): `cbuffer SkyCB : register(b13)`
  with `row_major float4x4 inv_vp` (packoffset c0), `float3 camera` (c4), `float time` (c4.w),
  `float2 res` (c5), `float mode` (c5.z), `float4 tint` (c6) — `:37-47`. The C++ mirror is
  `struct SkyCB` with `#pragma pack(8)`, 112 bytes total (`:269-278`), and the upload stub copies
  exactly 14 qwords (`mov ecx, 0x0E` loop at `:1493-1504`) and then binds that buffer at constant
  register **13** (`mov edx, 0x0D`, `NumBuffers = 1`, buffer array = `state+0x20`, call through
  `[rax+0x30]` on the wrapped context, `:1550-1560`).
* `inv_vp` is the **inverse view-projection**, built on the CPU from `VisualEngine+ViewMatrix`
  (16 floats) and inverted with a local `invert`, guarded by a finite check and a
  read-twice-and-compare stability check (`:2139-2163`). Resolution comes from
  `VisualEngine+Dimensions` (`:2164-2169`), fallback in-shader `float2(1920,1080)` if `< 2`
  (`:92-95`).
* `ps_main` reconstructs a ray per pixel by unprojecting `(uv, 0, 1)` and `(uv, 1, 1)`
  (`:90-109`), so the sky is view-dependent and follows the camera for free. Seven procedural styles
  selected by `mode`: 0 nebula, 1 aurora, 2 starfield, 3 galaxy, 4 synthwave grid, 5 sunset,
  6 plasma (`:112-253`; names in `gui.cpp:76`; count `k_sky_style_count = 7`, `:35`). Multiple
  styles reuse a `yaw()` wrapper so the sky drifts with time (`:68-74`).
* Output is `max(col * tint.rgb, float3(0.04,0.045,0.07))` — the tint multiply is skipped if the
  tint vector is ~0 (`:255-259`).

### 2.2 Installing it (the actual mechanism)

1. Find the game's D3D11 `ID3D11Device` and immediate `ID3D11DeviceContext` **by scanning memory**
   rather than trusting one offset: candidates are `VisualEngine + {0xc40, 0xc38, 0xc30, 0xc48}`
   (`:1350-1370`), then `RenderView+DeviceD3D11` (`:1393-1405`), then every pointer inside
   VisualEngine up to `0x1500` (`:1408-1421`). A candidate counts as a device if slot 15 is a valid
   `CreatePixelShader`-looking function, as a context if slot 9 looks like `PSSetShader`; the
   locator compares against the *local* `d3d11.dll` export addresses after remapping
   (`:1306-1332`, `collect_dev_fns`, `remap_fn`).
2. Resolve the sky pass address range by string search: it looks for `"SkyFS"`, `"SkyVS"`,
   `"AdvSkyFS"`, `"SkyLinearVColorFS"`, `"SkyRGBEFS"`, `"BloomFS"` in the module, then finds RIP-relative
   references to those strings in `.rdata`/`.data` and walks the `.text` references to bracket the
   function that draws the sky (`:968-1182`). Fallback: use static RVAs `Sky::DrawCubeCallB` /
   `Sky::DrawStarsB` widened by `-0x2000` / `+0x20000` (`:1184-1196`).
3. Patch the **game's context vtable** (in the remote process) at
   slot 9 (`PSSetShader`), 8 (`PSSetShaderResources`), 13, 12, 21, 20 (`:539-546`). Each patched slot
   gets a hand-assembled x64 thunk in a remote code cave (`find_dll_cave`, `:2324-2405`, or
   `VirtualAlloc`+`PAGE_EXECUTE_READWRITE` as a last resort `:2391-2404`), with CFG registration
   (`mark_cfg`) and `FlushInstructionCache`.
4. The `PSSetShader` thunk (`make_psset_thunk`, `:1573-1675`) scans the caller's stack for a return
   address inside `[sky_lo, sky_hi)` (`:1584-1600`). If found: set `sky_draw=1`, bump a counter, call
   the cached `CreatePixelShader` once (lazily, from the stored DXBC), upload the CB, and tail-call
   the original `PSSetShader` with **our** shader instead of the game's; otherwise tail-call the
   original untouched. `PSSetShaderResources` is wrapped so the sky cubemap SRV is not left bound
   when our shader runs (`make_srv_thunk`, `:1788-1827`).
5. `Tick()` runs every 33 ms (`:2505-2540`, `:2644-2652`): if `sky_shader_enabled` is false it
   tears the patches down and repairs any orphaned thunk slots (`repair_orphans`, `:548-575`);
   otherwise it refreshes the CB and re-checks module identity (`:2570-2595`).
6. Everything (state, thunks, cave) is remote memory; the host side only writes `RemoteState`
   fields (`write_enabled`, `update_cb` → `:2093-2175`) and logs counters (`:2600-2641`).

Safety behaviour worth keeping: module base change → full teardown and re-install
(`:2571-2595`); process death → teardown; a "repair" pass runs even when the feature is off so a
crashed previous instance cannot leave a dangling vtable entry (`:2519-2539`).

### 2.3 Values / defaults

| Setting | Default | Range |
|---|---|---|
| `sky_shader_enabled` | `false` (`lighting.h:73`) | checkbox |
| `sky_shader_mode` | `0`, i.e. Nebula (`lighting.h:75`) | 0–6, clamped in `update_cb` (`:2128-2133`) |
| `sky_shader_tint` | `false` (`lighting.h:76`) | checkbox; colour `(1,1,1,1)` (`:77`) |
| `sky_shader_paused` | `false` (`lighting.h:74`) | freezes `cb.time` at the last value (`:2119-2127`) |
| time | `GetTickCount64() % 600000 * 0.001` → wraps every 10 min (`:2120`) | seconds |

### 2.4 Reachability, skyshader

| Step | External? |
|---|---|
| Compile HLSL → DXBC | yes, locally, `D3DCompiler` in our own process |
| Create the `ID3D11PixelShader` **on the game's device** | **no, not by writing memory** — `CreatePixelShader` must be called in the target. Requires a remote-call runner (your own shellcode + `CreateRemoteThread`, or a suspended-thread hijack) |
| Vtable patch of the remote context | yes (plain pointer writes + `VirtualProtectEx`), assuming read/write access |
| Finding device/context | yes, by pointer scan; the `remap_fn`/`local_d3d()` trick (comparing against our own `d3d11.dll` exports) works from an external as long as the target uses the same system `d3d11.dll` |
| Resolving the sky pass range | yes — pure string xrefs in the target module's `.text`/`.rdata` |
| Thunk caves | needs executable remote memory; `VirtualAllocEx` with `PAGE_EXECUTE_READWRITE` in the target is normally fine, and CFG must be registered (`SetProcessValidCallTargets` from the target) or the indirect call fails on Win10+ |

So the whole thing is *portable* but needs one capability we do not yet have in the external: a
reliable remote-call primitive. That is the same primitive that would unblock §1.7's instance
creation and any "call a game function" feature, which is why it is worth building once.

Cheaper fallback if you do not want that: draw the sky yourself in the overlay with a fullscreen
gradient pass, masked to the region above the horizon (using the horizon line projected through
`VisualEngine+0x1B0`). It loses the "inside the game's render" look (no fog interaction, no depth
occlusion by the far plane, covers the game's UI unless clipped), but it needs no injection.

---

## 3. model/ + modelviewer — local 3D preview, not a game feature

### 3.1 What it is

A self-contained D3D11 renderer (`modelviewer.cpp`) that draws a mesh into an offscreen
`DXGI_FORMAT_R8G8B8A8_UNORM` target with `RENDER_TARGET | SHADER_RESOURCE` bind flags, recreated
whenever the requested size differs by ≥2 px (`:276-306`), shows that target as an ImGui image in a
floating window anchored to the menu (`:792-921`, `~340 px` wide, menu height or 580), and optionally
overlays a simulated ESP on top of it (`RenderESPOverlay`, `:950`). It writes **nothing** to the game.

Shader: one VS/PS pair, `vs_4_0`/`ps_4_0` (`:168`), CB at `b0` with
`World, View, Projection, LightDir, LightColor, ObjectColor, AmbientLight` (`:26-35`); Lambert +
ambient + texture, with optional wireframe rasteriser and a depth state (`:204-230`).

### 3.2 Model sources

`Render3D` picks the source from `settings::misc::preview_model` (`:512`) except for
`g_player_model_viewer`, which is always forced to type 1 (`:512`):

| index | meaning | implementation |
|---|---|---|
| 0 | "Arsenal" | `g_default_model_bytes`, 4.6 MB binary glTF 2.0 baked into the exe (`default/defaultmodel.cpp`, generated by `https://3dviewer.net`) |
| 1 | Roblox avatar | fetches OBJ+MTL+textures for the local user's avatar from a **third-party** API (`model/3d/mainapi.cpp`), converted to `ModelData` (`LoadOBJModelFromCache`, modelviewer.cpp) |
| 2 | Tung Tung Sahur | `g_tung_tung_tung_sahur_bytes`, 9.3 MB GLB (`custom/tung_tung/...`) |
| 3 | Custom (Resources) | path from `settings::misc::custom_model_path`, GLB/GLTF via `LoadModelAny` (`gltfloader.cpp:1100-1113`) |

Loaded formats: `.glb`, `.gltf`, plus OBJ/MTL through `objparser`/`mtlparser`. Textures decode
asynchronously through `texturecache` (3 workers, priority queue, 512 MB budget, stb_image).

Camera: `cam_fov = 45` (`modelviewer.h:52`), `cam_distance = 1.9`, `cam_yaw = cam_pitch = 0`, target
`(0,0,0)` (`modelviewer.cpp:119-125`), left-handed look-at, auto-rotate on at `0.5` rad/s
(`modelviewer.h:56-57`, UI 0.1–3.0 at `gui.cpp:2282`), Orbit/Pan on drag (`:890-915`).

Settings in the menu: `preview_model` default **2** (Tung Tung), `custom_model_path` empty,
`model_viewer_window` false, `sticky_preview` false (`hacks/system/settings/settings.h:423-428`);
dropdown labels at `gui.cpp:2251-2252`, sticky/auto-rotate at `:2278-2284`.

### 3.3 The one game read

`GetLocalPlayerUserId` (`modelviewer.cpp:926-940`): DataModel → child `Players` →
`Players + Offsets::Player::LocalPlayer` → `rbx::c_player::get_user_id()`.

For us: `PlayersLocalPlayer = 0x118` is **measured**. `Player.UserId = 184` (0xB8) is **dump only** —
verify before use (read it, compare with the id in the place's player list or with
`avatar-headshot?userIds=`).

`RefreshAvatar` just clears the cache entry (`:942-948`).

### 3.4 The ESP preview overlay

`RenderESPOverlay` (`:950-...`) rebuilds the same view matrix on the CPU, projects the model's
world-space AABB, and draws with `ImGui::GetWindowDrawList()`: box with two-stop or three-stop
gradient (top/mid/low colours), inline/outline mode, fill, health bar with its own colour ramp and
transition-to-low animation plus optional HP text, name label with `name_transform` casing and a
4-direction 1 px black outline, and a distance string — all driven by the live `settings::visuals`
values so the user can tune ESP appearance against a rotating mannequin (`:1000-1080`,
`:1191-1257`, health bar `:1428-1514`). `selected_preview_condition` 0–3 switches the label text
("Player"/"Visible"/"Invisible"/"Hostile Enemy", `:1041-1046`) purely cosmetically.

**This is the cheapest high-value item in the whole folder for an ImGui overlay**: our overlay
already owns a D3D11 device, so the same code runs unmodified, and it removes the "tune ESP
blindfolded" problem.

### 3.5 Reachability, modelviewer

Yes, almost verbatim: everything runs in **our** process against **our** device. Only two things
touch the game: the local user id read (measured chain) and, for preview model 1, the avatar fetch.

Blocker for preview model 1: the fetch goes through `https://rblxapi.vercel.app/api/avatar?userId=…`
with a hard-coded `x-api-key` (`model/3d/mainapi.cpp:200-210`). That is a third party's proxy with a
shipped key — treat it as unreliable, and prefer the first-party route instead: the same avatar-3D
JSON is served by Roblox's own endpoints, or just skip live avatars and ship the baked GLB.
(Also note `fetch_api_data` writes a debug log to a hard-coded `C:\Users\8\...` path, `:201`.)

The GLB blobs are 14 MB of static data — fine to ship, but they need to be excluded from Git LFS
decisions consciously.

---

## 4. hit/ — pure ImGui drawing, driven by a health-delta watcher

### 4.1 Data flow

`hitvisuals::on_hit(target, local_pos, hit_pos, damage, is_kill)` (`hit.cpp:21-87`) is called from
the hit-sound module's poll loop (`hacks/exploits/audio/hitsound/hitsounds.cpp:246`), which watches
each cached player's `Humanoid.Health` between ticks, computes `damage = prev - now`, and decides
"this was my hit" from a 300 ms window after LMB went down while the cursor was over that entity
(`hitsounds.cpp:131-246`). `local_pos` is the Camera position read through
`Camera::Position` (`hitsounds.cpp:236-244`).

On record creation it snapshots **all 21 possible limbs** with world position, world 3×3 rotation and
size (`hit.cpp:32-79`), so the box/skeleton can be drawn even after the player leaves the screen or
dies. `is_r15` is detected by the presence of `UpperTorso`+`LowerTorso` (`:29`). Records are capped at
33 (`:81-84`, pops front when `> 32`).

Note maple reads the tracer origin from `Camera::Position = 0xEC` on its build; our dump reports
`Camera.Position` and `Camera.Rotation` as `0x0` (unresolved), so on our build the substitute is the
measured `CameraPosition = 0x1A0` (which the project already validated against the view-matrix
translation).

Render is one call per frame from the ESP renderer into `ImGui::GetBackgroundDrawList()`
(`menu/render/render.cpp:2559`), gated on `dims > 50` and a live `VisualEngine`.

### 4.2 Three independent features

| | Tracer | Hit boxes ("hit chams") | Skeleton |
|---|---|---|---|
| enable | `hit_tracers::enabled` = false | `hit_chams::enabled` = false | `hit_skeleton::enabled` = false |
| duration | 1.5 s | 1.2 s | 1.5 s |
| defaults | origin 0, style 2, thickness 2.0, colour `(1,0.25,0.45)`, outline `(0,0,0,0.8)`, outline on, damage text on | style 0, fade_easing 1, scale 1.0, fill `(0.2,0.6,1,0.45)`, outline `(0.5,0.85,1,0.9)`, thickness 1.5 | style 1, easing 1, thickness 2.0, joint radius 3.5, colour `(1,0.3,0.3)`, outline `(0,0,0,0.8)`, joint colour `(1,0.9,0.3)`, joints+outline on |

Defaults from `hacks/system/settings/settings.h:1134-1174`.

* **Tracer** (`hit.cpp:116-219`): start point is screen centre for `origin_type 0`, bottom-centre for
  1, projected `local_pos` for 2 (`:127-138`); end is `hit_pos` projected. `draw_outline` draws a
  `thickness + 2` line underneath first (`:147-150`). Styles: 0 and 1 are identical plain lines
  (`:152-159` — dead variant), 2 is a three-pass glow (3.5×/2×/0.8× width with a white core,
  `:160-167`), 3 is laser (2.5× glow + 1.0× white core, `:168-173`), 4 is 16 pulsing segments, 5 is
  dashed (12 segments, every other one, `:190-201`), anything else falls through to outline-only.
  Damage text is `"-<int damage>"` plus `" [KILL]"`, floating up 35 px over the tracer's life, black
  shadow offset by 1 px (`:203-219`).
* **Hit boxes** (`:224-356`): per-limb OBB. Builds 8 corners from the stored rotation axes and half
  size × `scale`, requires all 8 to project, fills 6 faces with `AddQuadFilled` unless style == 1,
  then 12 edges. Styles: 1 = wireframe only, 3 = fill + 3 interior scanlines, 4 = rainbow by height,
  5 = pulsing fill; style 2 is plain fill with no extra pass. Fade easing: 1 = quadratic, 2 = 12 Hz
  pulse on the colours, 3 = linear with shrink to 30 % (`:231-251`, `:306-338`).
* **Skeleton** (`:358-521`): R15 gets a proper 15-node chain (head→upper→lower torso, both arms
  Upper→Lower→Hand off the upper torso, both legs Upper→Lower→Foot off the lower torso, `:436-479`);
  R6 gets head→Torso top/bottom with single arms and legs off the torso's ±0.5 Y offsets (`:481-501`).
  Styles: 1 = bone glow (2.8× under the line), 2 = 3 Hz pulse, 3 = rainbow; joints are a 1.5× glow
  circle, a solid circle and an outline ring (`:403-432`, `:504-520`). Easing 2 delays the start until
  30 % of the life (`:372-375`).

All three are driven by one `apply_alpha(colour, alpha_scale)` helper and a rainbow helper
(`:89-110`); nothing reads game memory except the snapshot taken in `on_hit`.

### 4.3 Reachability, hit

Yes, fully — it is 100 % drawing plus a driver. What you need on our side:

* per-frame or 20 Hz poll of every cached entity's `Humanoid.Health` (`HumanoidHealth = 0x184`
  measured, `HumanoidMaxHealth = 0x1A0` measured) to synthesise the delta — no game call, no hook;
* camera world position: use `CameraPosition = 0x1A0` (measured) or the matrix translation from
  `VisualEngine+0x1B0`;
* "was this my hit": LMB state + the entity under the cursor, both already available to our aimbot;
  `hit_pos` in maple is just the target's `Head` position, falling back to the entity origin
  (`hitsounds.cpp:229-234`), so the tracer ends on the head, not on the actual hit point. That is fine
  and much cheaper than ray-casting.

Known weakness to fix while porting: maple's "did I hit" test is a 300 ms window keyed on LMB and the
cursor, so splash/explosion damage or a kill by another player after you fired will produce a false
tracer. Our project already computes a target under the crosshair per frame; use that.

---

## 5. Where the "reached in the game" boundary actually is

| Mechanism | maple uses | external equivalent |
|---|---|---|
| property writes (Lighting, Sky strings, effect instances) | direct memory writes | `WriteProcessMemory` — **works** |
| creating instances | in-process `LuaVM::Execute` | none without remote call |
| sky pixel shader | remote vtable patch + remote thunks + remote `CreatePixelShader` | patch part works; call part needs a remote-call runner |
| rendering (tracers, boxes, skeleton, damage text, model viewer) | ImGui in our own process | **works as-is** |
| avatar 2D headshots | WinHTTP → `thumbnails.roblox.com` | **works as-is**, only needs a user id |

---

## 6. manager/ — avatar thumbnails (2D images for ESP/scoreboard)

`CAvatarManager` (`manager/manager.h:22-53`) is a singleton with a WinHTTP fetch thread and an SRV
cache keyed by user id, plus a username→id map.

* headshot: `thumbnails.roblox.com` `GET /v1/users/avatar-headshot?userIds=<id>&size=150x150&format=Png&isCircular=false`
  (`manager.cpp:235-240`);
* full body: same host, `/v1/users/avatar?userIds=<id>&size=420x420&format=Png&isCircular=false` (`:235-237`);
* username lookup: `users.roblox.com` `POST /v1/usernames/users` with a JSON body (`:164-184`);
* no cookies/CSRF: published, unauthenticated endpoints; a Chrome UA string is set, timeouts 3/5 s
  (`:72`, `:161`, `:179`);
* decode via stb_image, SRV creation happens on the render thread from a decoded queue
  (`ProcessPendingTextures`, `:285-...`); `Clear()` releases every SRV (`:27-45`).

Reachability: yes, entirely. Blocker: none functionally; the only cost is rate limiting on those
endpoints and the need for `Player.UserId` (dump-only offset on our build). This is the natural
companion to ESP avatars if you ever want images in the overlay.

---

## 7. Ranked: five items most worth porting, with mechanism and blocker

1. **Hit tracer + damage numbers + hit skeleton (`hit/`).**
   Mechanism: poll `Humanoid.Health` per cached entity at 20 Hz; on any decrease (> 0.1) spawn a record
   if that entity was under the crosshair when LMB went down within the last 300 ms, snapshot the 21
   limbs (position, 3×3 rotation, size) once, then each frame project the stored world points through
   `VisualEngine+0x1B0` and draw with `ImGui::GetBackgroundDrawList()`, expiring on a timer.
   All of it is drawing, so nothing can crash the game.
   Blocker: none technical. Only the "was it my hit" gate is missing on our side, and our aimbot
   already knows the crosshair target — use that instead of maple's 300 ms LMB window.

2. **Lighting property control + Lock Lightning (`lighting/`).**
   Mechanism: resolve `Lighting` from the DataModel service/child list, write `ClockTime` (int64 µs),
   `Ambient`/`OutdoorAmbient`/`ColorShift_*`/`Gradient*`, `FogStart`/`FogEnd`/`FogColor`,
   `ExposureCompensation`, `GlobalShadows`, and `Camera.FieldOfView` (radians); keep a per-field
   snapshot so toggling off restores the map.
   Blockers: (a) `ColorShift_Top`/`Bottom` disagree between maple and our dump — one 12-byte probe
   settles it; (b) whether the renderer needs `RenderView`'s dirty flags, which our dump reports as 0
   — unverified, and without them night/noon may not repaint; (c) creating Atmosphere/Bloom/CC/DoF
   when the place has none needs an in-process call, so ship only the "place already has one" branch
   and grey out the rest.

3. **Sky shader (`skyshader/`).**
   Mechanism: compile `k_hlsl` locally to DXBC, inject it, remote-call `ID3D11Device::CreatePixelShader`,
   then patch the game context's vtable slot 9 with a thunk that swaps the shader only when the
   caller's return address lies inside the sky-pass range found by `"SkyFS"` string xrefs; feed a CB
   at `b13` with the inverse view-projection from `VisualEngine+0x1B0` and dimensions from `0xB10`.
   Blocker: the remote `CreatePixelShader` call (and CFG-registered executable caves). That is one
   reusable primitive — build it once and it also unblocks instance creation in item 2. Scale of work:
   the biggest of the five.

4. **Model viewer / live ESP preview (model + modelviewer).**
   Mechanism: reuse our overlay's D3D11 device to render a GLB into an offscreen RTV, present it as an
   ImGui image in a docked window, and draw the actual ESP style over the projected mesh bounds so
   colours, bar geometry and label layout can be tuned against a mannequin.
   Blocker: none beyond effort; ship the baked 4.6 MB GLB and skip the third-party avatar proxy
   (`rblxapi.vercel.app`, hard-coded key) unless you replace it with a first-party call.

5. **Skybox presets (`lighting/` §1.8) — plus avatar thumbnails as the free extra.**
   Mechanism: write the six Skybox* std::string properties (`0xE0/0x110/0x140/0x170/0x1A0/0x1D0`) and
   `StarCount` (`0x230`), with a remote-string writer that honours `{data, size@+0x10, cap@+0x18}`
   and allocates when the new id exceeds capacity; force a refresh.
   Blocker: string lifetime — allocate once per unique id, keep the allocation, and never free while
   the game still points at it; maple leaks one page per growth, and its preset UI is not even wired,
   so you write the UI. Behind it, the same effort buys thumbnail ESP images via
   `thumbnails.roblox.com` with no offsets at all.

---

## Deliberately not covered here

* `esp/` and `chams/` (other documents).
* `hacks/exploits/environment/skybox/skybox.cpp`, which also consumes `skybox_preset` — outside the
  visuals subtree.
* `creator::` / `rbx::` internals (`hacks/system/...`, `game/...`): referenced only where they explain
  whether a step is an in-process call.

## Things noticed in passing (not changed, not requested)

* `_world_write_sky_string` (`lightinghelpers.h:560-604`) allocates remote pages for long ids and
  never frees the old ones — a slow leak that also leaves the game pointing at pages you must then
  never release.
* `_world_apply_blur` still destroys instances through Luau (`:424`) while the sibling DoF path uses
  `creator::destroy` (`:501`) — two teardown mechanisms for the same job.
* `hit_tracers::style` values 0 and 1 render identically (`hit.cpp:152-159`), so one of the two UI
  entries is dead.
* `world_feature_t::tick_hz()` returns 20 (`lighting.h:233-235`) but the worker sleeps 50 ms
  (`lighting.cpp:233`) and nothing reads `tick_hz()`.
* `model/3d/mainapi.cpp:201` writes a debug log to a hard-coded `C:\Users\8\...` path.
