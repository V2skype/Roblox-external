# Matcha reference recording, 2026-12-19 14:35 (2 min walkthrough)

Source: `C:\Users\janos\Videos\Screen Recordings\Screen Recording 2026-12-19 143554.mp4`
(1806x1076, 30 fps, 114 s). Frames were extracted with OpenCV and every menu screen was read at
native resolution; the kept stills are in `evidence/matcha_video_2026-12-19/` (`cNNN.png` = menu
crop at second N of the recording, `fNNN.jpg` = whole frame at second N, downscaled).

Provenance buckets used below:

* **observed** — read directly off a frame in this recording (still named).
* **unclear** — a label or value is too small/blurred to be certain; the closest reading is given.
* **assumed** — not visible in the recording; inferred from previous Matcha artefacts
  (`MATCHA_FEATURE_INVENTORY.md`, `MATCHA_PARITY.md`).

Everything about *our* build in §9 is from `src/config.hpp` as of this commit.

---

## 1. Session facts visible in the recording

| item | value | still |
|---|---|---|
| Product name | `Matcha` (header, watermark) | c000, f090 |
| Header text | `Matcha` / `Interface` / `Pro` (pill) / `Jano` (user, right) | c000 |
| Footer | `9452 online` (left), `matcha.pink/discord` (centre), `Build: Dec 16 2026` (right) | c019 |
| Game | Roblox, place with a lobby ("Win Streaks", "Daily Tasks") | f090 |
| Overlays visible in frame | Session Validated toast bottom-right (Roblox native), FPS counter top-right of the game (`105fps`, `106fps`) | c019, c017 |
| Session bar (top-left HUD) | `Hotkeys`, FPS, MB, elapsed `00:20:32`, `Freakfun am Main, DE` (server location), `Jano` | f090 |
| Array list (top-right HUD) | `FPS 240 / Min 237 / Max 241 / AVG 239` (values differ per frame) | f090 |
| Keybind list (left HUD) | `ESP` (bind `X`? unclear), `XButton1 Aimbot` | f090 |

## 2. Chrome and layout

* Menu is a **centred, translucent dark window** roughly 750 px wide, 990 px tall on a 1806 px
  frame (c019). It sits below a separate **top utility bar** that is horizontally centred over it.
* **Top utility bar**: a rounded pill strip (~370 px wide, ~38 px tall) with **11 icon buttons**
  (c044, c069, c086): brush/eyedropper, person, people group, duplicate/square, flask, gear,
  sliders, tray, music note, and a "magic" wand with sparkles. Tooltips observed while hovering:
  `ESP Preview` (c086), `Player List` (c091), `Explorer` (c095/096), `Output` (c098? see §7),
  `LuaU` (c102), `Music` (f110).
* **Main window header** (40 px): `Matcha` wordmark in the accent colour, small `Interface` chip,
  small `Pro` chip, and the account name `Jano` right-aligned.
* **Tab row** (36 px, 8 tabs, each with a 14 px glyph): Combat, Visuals, World, Character,
  Options, Configs, NPC, Teams. Active tab has a subtle raised bg and the accent colour.
* **Content**: two columns of rounded "cards"; card = heading (muted, 12 px) + controls.
  Card radius ≈ 8 px, 1 px outline slightly lighter than the fill.
* **Widgets**:
  * Toggle: 16x16 rounded-4 square at the left of its label; off = grey, on = accent fill.
    Rows that own a keybind show a rounded key chip at the far right (`xbutton1`, `o`, `rmb`, `j`,
    `f10`, ...).
  * Slider: label left, value right (e.g. `500`, `0.30`, `1.00`), thin track under with accent fill.
  * Dropdown: label above the field, field = full-width rounded bar with left text and ▼.
  * Colours: 18x18 rounded swatch(es) at the right of the row (many rows show two swatches).
  * Sub-tab bar: pill buttons (`Aimbot | Prediction | Smoothness | FOV`) inside the first card.
* **Palette** (sampled pixels, c019; translucent over game so values shift): window ≈ `#181a22`,
  cards ≈ `#202127`, fields ≈ `#2b2c33`, accent (active text/fill) ≈ plum/violet `#7a2a85` to
  `#b03a8c`, text ≈ `#e6e6ee`, muted ≈ `#8b8b96`. Toggle-on fill sampled around `#3a1238`
  (dim plum).

## 3. Tab: Combat (c000, c004..c028)

Two columns, each with its own pill sub-tab bar.

### Left column — sub-tabs `Aimbot | Prediction | Smoothness | FOV`

**Aimbot** (c008, c012, c019, c020, c023, c024)
* `Enabled` + key chip `xbutton1`
* `Team Check`, `Visible Check`, `Health Check`, `Sticky Aim`
* `Distance` slider = `500`
* `Sensitivity` slider = `0.30`
* `Hit Part` dropdown = `Closest Part` — options seen in the open list (c021, c024):
  `Head`, `Body`, `Left Leg`, `Right Leg`, `Left Arm`, `Right Arm`, `Closest Part`
* `Aim Type` dropdown = `Mouse` — options seen in the open list (c018, c020): `Mouse`, `Memory`
* `Rage Method` toggle with `?` help glyph; below it `Type` dropdown = `Camera Teleport`, options
  `Camera Teleport`, `Character Teleport` (c024)
* card `Misc` → `Resolver` toggle

**Prediction** (c006, c007)
* `Enabled` + `?` toggle
* `X (Division)` slider = `1.00`
* `Y (Division)` slider = `1.00`
* card `Misc` → `Resolver` toggle

**Smoothness** (c012, c013, c014)
* `Smoothness X (Division)` slider = `8.0`
* `Smoothness Y (Division)` slider = `8.0`
* `Enabled` toggle, `Resolver` toggle

**FOV** (c016, c017)
* `Enabled` + two colour swatches (white, plum)
* `Glow` toggle
* `Filled` toggle
* `Size` slider = `75`
* `Style` dropdown = `Smooth`
* card `Misc` → `Resolver` toggle

### Right column — sub-tabs `Silent Aim | Prediction | FOV`

**Silent Aim** (c000, c008, c019)
* `Enabled` + key chip `o`
* `Team Check`, `Visible Check`, `Health Check`, `Sticky Aim`, `Hit Chance`
* `Distance` slider = `500`
* `Hit Part` dropdown = `Head` — same option list as above plus (from `MATCHA_GUI_LAYOUT.md`)
  a weighted part mode; not opened in this recording
* `Method` dropdown = `Experimental` — open list seen in c017/c018: `Legacy`, `Experimental`,
  `Redirection`, `Magic-Bullet`
* card `Trigger Bot`: `Enabled` + key chip `rmb`, `Visible Check`, `Team Check`,
  `HitboxMul` = `1.00`, `Delay (ms)` = `1`, `Release (ms)` = `10`

**Prediction** (c022, c026)
* `Enabled` + `?`, `X (Division)` = `1.00`, `Y (Division)` = `1.00`

**FOV** — not opened in this recording; per `MATCHA_GUI_LAYOUT.md` it holds
`Enabled`, `Size`, `Filled`, `Glow`, `Style`.

## 4. Tab: Visuals (c032..c054)

Left column sub-tabs `ESP | Crosshair | Misc | Flags`; right column sub-tabs
`Indicators | OOF Arrow | Radar`. An **ESP Preview** floating window opens to the right of the menu
(c032, c038).

### ESP (c038, c040, c046, c048)
* card `Box`: `Box` toggle `Enabled` + two colour swatches; `Fill Box` toggle;
  `Box Type` dropdown = `2D`
* card `Name`: `Enabled` + swatch; `Type` dropdown = `Name`
* card `Health`: `Health Bar` + swatch (plum) + swatch (white); `Health Based`; `Health Text`;
  `Text Pos` dropdown = `On Healthbar`
* card `Chams`: `Mode` dropdown = `Engine`; `Enabled`; `Effect` dropdown = `Solid`;
  `Color` = `White` (dropdown, c048/c049)
* card `Tracer`: `Enabled` + swatch (white); `Origin` dropdown = `Middle`

### Crosshair (c040, c041)
* `Enable` + swatch (red)
* `Style` dropdown = `Spin`
* `Rotation Speed` = `1.73`
* `Follow Target` toggle
* `Length` = `50.00`, `Gap` = `0.00`, `Thickness` = `0.50`, `Segments` = `4`
* `Outline` + swatch (dark red), `Center Dot` + swatch (red)

### Misc (c042, c043)
Not fully read (unclear); the card list matches the matcha inventory's crosshair/misc group
(assumed: colour/dot/outline extras already covered above).

### Flags (c049, c050)
* `Display Team`, `Damage Reticles`
* card `Box` (toggle set for a second box style), card `Name`

### Right column
* **Indicators** (c032): `Distance` + swatch, `Equipped Item` + swatch, `Skeleton` + swatch,
  `Head Dot` + swatch, `Head Dot Glow` + swatch, `Profile Picture` + swatch
* **OOF Arrow** (c050): `Enabled`, `Radius` = `100`, `Arrow Size` = `7.50`
* **Radar** (c046, c056): `Enabled`, `Type` dropdown = `2D`

Tracer `Origin` open list (c056): `Top`, `Middle`, `Bottom`, `Mouse`.

### ESP Preview window (c032, c038, c046)
Floating rounded card anchored to the right edge of the menu, header `ESP` + `Preview` + a close
glyph at the right. Content: a **live 3D render of the local avatar** (R15 blocks, yellow/blue
limbs), with a vertical **health bar** on the left (white fill, dark backing), the box-style
overlay applied to it in real time, and `Wea...` (weapon/equipped-item label) clipped at the bottom
right of the preview.

## 5. Tab: World (c056, c058, c059)

Left column:
* card `Camera Modification`: `Camera Field Of View` toggle with `?` glyph; `Amount` slider = `70`
* card `Waypoint`: pill filter `All` + `+` button; `Name` field; `Create` button; `Search...`
  field; list header `Waypoints` / `Sort: Oldest`; list box empty-state `No saved waypoints`;
  buttons `Remove` / `Goto`; `Tween goto` toggle; `Tween speed` = `200.00`;
  `Visualize waypoint` toggle

Right column:
* card `Freecam`: `Enabled` + key chip `l`; `Teleport on click` + key chip `n`;
  `Lock Character Position`; `Speed` = `1.50`
* card `World Lighting`: `Ambience` + swatch (red); `Custom Fog` + swatch (grey) + `Distance` = `0`;
  `Glow`; `Custom Exposure` + `Exposure Compensation` = `-0.75`; `Custom Brightness` + `Brightness` = `0.00`;
  `Custom Time` + `Clock Time` = `1.21`

## 6. Tab: Character (c066, c068, c069, c072, c073, c074, c108, c110)

Cards:
* `Hitbox Extender`: `Enabled` + key `j`, `Visualize Hitbox`, `Team Check`, `Health Check`,
  `Hitbox Size` = `20`, `Type` dropdown = `Old` (options `Old`, `New`?)
* `Target Hovering`: `Enabled` + key `x`? (chip reads `x`), `Display Circle` + swatch,
  `Target Method` dropdown = `Closest To Mouse`, `Radius` = `10.00`, `Speed` = `5.00`
* `Desync`: `Enabled` + key `xbutton1`, `Remove Walk Animation`, `Display Server Position`,
  `Reset on Desync Off`, `Use Tick`, `Desync Interval` = `10`
* `Movement`: `No-Clip` + key `z`, `Inf Jump` + `?`, `Click TP` + key `control`,
  `Speed` + key `v`, `Speed Method` = `Velocity`, `Speed Amount` = `1`,
  `Flight` + key `xbutton1`, `Fly Method` = `Velocity`, `Fly Amount` = `4444`,
  `Jump` + swatch, `Jump Power` = `50`, `Float`, `Height` = `10`
* `Exploit`: `Timer Manipulation` + key `y`, `Method` = `Steps`, `Multiply` = `1.00`

## 7. Tab: Options (c069, c075, c076)

* card `Theme`: `Menu Key` chip = `pgdn`; `Accent Color` swatch (dark plum); `Preset` dropdown =
  `Dark`
* card `General`: `Streamproof`, `Vertical Sync`, `Auto Rescan Game`, `InGame Input Detection`,
  `Set Roblox FPS`, `FPS` = `253`, `Raycast Enable`, `Raycast update (ms)` = `2500`,
  `Allow Unsafe LuaU`, `Hybrid Mode`, `Usage` dropdown = `Mid`
* card `User Interface`: `Style` dropdown = `Classic` (options seen: `Classic`, `Compact`, `Blur`,
  `Glass`); `Dark Background`; `Snow Effect`; `Blur`; `Glass`
* card `Session`: avatar + username `freakfun`, `Pro` badge, `Game ID` = `6035872082` (copy icon),
  `Place ID` = `117398147513099` (copy icon), buttons `Rejoin`, `Server Hop`, `Rescan`, `Eject`,
  `Eject Bind` = `f10`
* card `UI Elements`: `Watermark`, `Watermark Style` (dropdown, options `Single Row` / `Two Row`),
  `View Explorer`, `Explorer update (ms)` = `500`, `Keybind List`, `Notification Sound`,
  `Music Overlay`, `Keystroke`, `Lag Notifier`, `Array List`

## 8. Tab: Configs (c080, c081, c057)

* `Search Configs` field
* buttons `Share w/ Link`, `Load`, `Save`, `Refresh`, `Delete`
* `Config Name` text field = `Config_test`
* `Open Folder`, `Tooltip` toggles
* `Create Config` button, `Download` button

## 9. Tab: NPC (c082, c083)

* list header `NPCs [0]`, column `Name` / `Status`
* `Search NPC` field, `Refresh` button
* `Use Enabled` toggle, `Auto` toggle
* empty-state text `No NPCs in this game`

## 10. Tab: Teams (c086, c091, c102)

* `Teams [0]`, `Search team...`
* `Use Custom Teams` toggle, `Auto Detect Allied Team` toggle
* table `Team` / `Status` with empty-state `No teams in this game`
* card `Editor`: `Select a team to edit`
* card `Quick Actions`: `All Enemy`, `All Ally`, `Reset to Default`

## 11. Floating windows and drawers

* **Explorer** (c091, f096): separate window with `Search Instances`, `Pause` toggle, bold
  `Instances` list, `Properties` inspector with `Select an instance`. Live services list observed:
  `Players`, `CollectionService`, `JointService`, `PhysicsService`, `BadgeService`, `FriendService`,
  `InsertService`, `GamePassService`, `Workspace` interleaved; right pane for the selected instance.
* **Player List** (f090): floating window `Player List` with `Search player`, `List | Grid`
  switch, player rows (avatar, display name `Jizhead`, handle `@jwxiccee`, a small badge icon),
  right pane `Select a player`.
* **Output** (f096, f103): bottom console window `Output` with `Copy`, `Clear`, filter field,
  log lines prefixed by `[HH:MM:SS]` and source tag (`[Matcha]`), scrollback.
* **LuaU / Script editor** (f103): large window with top tabs `Luau | Scripts | Strings`, left rail
  `Documents` / `Scripts` with a `+` button and a tree, editor tab `untitled.lua`, line gutter,
  right quick-tool buttons (`Execute`, ...), bottom `Output` dock with `Copy`/`Clear` and log.
  Observed log lines mention `RbxDumperV2`, `DarkDumper`, `checking ...`, `Startup` — the panel is
  a Luau runner, not part of our external.
* **Music** (f110): small floating panel at the right: `Not playing` / `Play something...`.
* **ESP Preview** (see §4).

## 12. HUD while the menu is open/closed

* Watermark top-left: `Matcha` + avatar + cart glyph + `Shop` + `Online: 4`.
* Session bar: `Hotkeys ^` | FPS | memory MB | session timer | server location | user.
* Keybind list, array list and the top-right FPS overlay are drawn independently.

---

## 13. Mapping to our build (`src/config.hpp`, `src/app.cpp`)

"exists" = config field + behaviour wired in the backend; "partial" = field exists but semantics
differ from what the video shows; "missing" = no field/behaviour at all.

| Matcha control (video) | our field | status |
|---|---|---|
| Aimbot Enabled / key | `aimEnabled` / `aimKey` | exists (UI is in Aimbot tab, not Combat cards) |
| Aimbot Team/Visible/Health/Sticky | `aimTeamCheck`, `aimVisCheck`, `aimHealthCheck`, `aimSticky` | exists |
| Distance / Sensitivity | `aimMaxDistance` / `aimSmooth` | partial (single smoothness; video splits X/Y) |
| Hit Part list | `aimTargetPart` 0..9 | partial (extra parts exist; video list is Head/Body/L/R leg/L/R arm/Closest) |
| Aim Type Mouse/Memory | `aimMode` | exists (our 2 = silent) |
| Rage Method, Type (Camera/Character TP) | — | missing (part of ragebot) |
| Aimbot Prediction X/Y division | `aimPrediction` (single %) | partial |
| Smoothness X/Y division | `aimSmooth` (single) | partial |
| Aimbot FOV Enabled/Glow/Filled/Size/Style | `aimFovCircle`, `aimFovGlow`, `aimFovFilled`, `aimFov`, `aimFovColor` | exists; `Style` missing |
| Silent Aim Enabled/key/mode (4 methods) | `aimMode==2`, `silentKeyMode`, `silentMethod` | exists |
| Silent Team/Visible/Health/Sticky | `aimTeamCheck` only | partial (no per-silent flags) |
| Silent Hit Chance, Distance, Hit Part, Method | `silentHitChanceOn/silentHitChance`, `aimMaxDistance`, `aimTargetPart`, `silentMethod` | exists |
| Trigger Bot Enabled/key/Visible/Team/HitboxMul/Delay/Release | `triggerEnabled`/`triggerKey`/`triggerVisCheck`? /`triggerTeamCheck`/`triggerHitboxMul`/`triggerDelayMs`/`triggerReleaseMs` | exists (check visible field name in code) |
| ESP Box / Fill Box / Box Type 2D | `espBoxes`, `espBoxFill`, `espBoxStyle` | exists |
| Healthy bar / based / text / text pos | `espHealth`, `espHealthBased`, `espHealthText`, `espHealthTextPos` | exists |
| Chams Mode/Enabled/Effect/Color | `espChams`, `espChamsStyle`, `espColorChams` | partial (no Mode Engine/Default, no Effect list, no colour combo) |
| Tracer Enabled/Origin | `espTracers` (origin fixed bottom-centre) | partial |
| Indicators: Distance/Equipped Item/Skeleton/Head Dot/Head Dot Glow/Profile Picture | `espDistance`, `espSkeleton`, `espHeadDot`, `espHeadDotGlow`; no Equipped Item, no Profile Picture | partial |
| OOF Arrow Enabled/Radius/Arrow Size | `espOffscreenArrows` | partial |
| Radar Enabled/Mode | `radarEnabled`, `radarRange`, `radarSize`, `radarRotate` | exists; Mode 2D only |
| Flags: Display Team / Damage Reticles | `espTeamColors`, `hitmarkerEnabled` | partial |
| Crosshair (Spin, rotation speed, follow, length, gap, thickness, segments, outline, dot) | `crosshair*` fields | exists |
| World Lighting: Ambience/Custom Fog+Distance/Glow/Exposure/Brightness/Time | `worldFog*`, `worldAmbient*`, `worldBrightness*`, `worldExposure*`, `worldClock*` | exists (UI is a flat panel, no card layout) |
| Camera Modification (FOV Amount) | `worldFovEnabled`, `worldFov` | exists |
| Waypoint panel (Name/Create/Search/Remove/Goto/Tween) | `waypoints.cpp` (`waypoints.ini`) | partial (no tween, no sort) |
| Freecam (Enabled/Teleport on click/Lock Character Position/Speed) | — | missing |
| Hitbox Extender Enabled/key/Visualize/Team/Health/Size/Type | `hitboxEnabled`, `hitboxScale`, `hitboxMode` | partial (no key chip/visualize/checks/type) |
| Target Hovering | `hoverEnabled`, `hoverCircle`, `hoverMethod`, `hoverRadius`, `hoverSpeed` | exists |
| Desync | — | missing |
| Movement Speed/Fly/Noclip/Inf Jump/Jump Power | `speed*`, `fly*`, `noclipEnabled`, `jump*` | exists; Click TP, Float/Height, Inf Jump, key chips partial |
| Timer Manipulation | — | missing (see `exploits.cpp`, timer field not resolved) |
| Theme preset / Accent / Menu key | `uiThemePreset`, `uiAccent`, `menuKey` | exists |
| General: Streamproof/VSync/Auto Rescan/FPS/Raycast/Unsafe LuaU/Hybrid/Usage | — (`overlayFps` only) | missing |
| UI Style Classic/Compact/Blur/Glass, Dark Background, Snow, Blur, Glass | `uiOpacity`, `uiRounding`, `uiHighlight` | missing the style list |
| Session (Game ID/Place ID/Rejoin/Server Hop/Rescan/Eject) | — | missing (Eject/unload exists in old Settings) |
| UI Elements: Watermark (+style), Keybind List, Array List, Keystroke, Lag Notifier, Music Overlay, Notification Sound | `watermarkEnabled`, `hudShowBinds`, `hudEnabled` | partial |
| Configs tab | — (ini only, no config folder) | missing |
| NPC tab | — | missing |
| Teams tab | `friends.ini` friend list | partial (no teams/whitelist) |
| Top icon bar 11 buttons | — | missing |
| ESP Preview (live 3D avatar) | `DrawFigure` (static PNG) | different |
| Player List floating window | `playerlist.cpp` data + old Players tab | partial |
| Explorer / Output / LuaU / Music windows | — | missing/out of scope (LuaU editor is internal to Matcha) |
| HUD session bar / watermark | `DrawHud` (ILLUMINATI pill) | different look |

## 14. What the recording changes in our priorities

1. The video confirms the menu is **8 tabs + top utility bar**, not our 9-tab left rail — the UI
   rework is a shell + card/sub-tab rewrite, not a re-skin.
2. Several option *names and value shapes* differ from what we built from the binary strings:
   smoothness/prediction are **X/Y division pairs**, FOV has a **Style** combo, Chams has
   **Mode/Effect/Color** combos, Tracer has an **Origin** combo, OOF Arrow has **Radius/Arrow
   Size**, and the box has its own **Enabled** toggle separate from the master ESP toggle (master
   ESP is not visible on this screen and is assumed to live in a parent panel).
3. Configs, NPC and Teams are real tabs with concrete controls; our configs are ini-only and
   Teams only has a friend list.
4. All of the above are UI/config-layer gaps except `Rage Method / Type`, Chams Mode/Engine,
   Desync, Timer Manipulation, and "Set Roblox FPS" — those touch game memory or process state
   and stay gated until measured.
