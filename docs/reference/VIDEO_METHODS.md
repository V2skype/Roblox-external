# Methods read off `20261212-1005-37.3563866.mp4` (5:54)

Source: `C:\Users\janos\AppData\Local\Packages\Microsoft.ScreenSketch_8wekyb3d8bbwe\TempState\Recordings\20261212-1005-37.3563866.mp4`,
1918x1078, 30 fps. Frames were extracted with ffmpeg and read at 1:1 (crops kept in `_vid5/`).
Everything below is transcribed from those frames; nothing in this file is a guess. Timestamps
are the second the frame was taken from.

## Shell

- Top-left: `Hotkeys` header, then a pill bar with FPS, MS, session timer, region (e.g. `London, GB`), user (`Jano`).
- Keybind list under it: `[Rmb] Aimbot`, `[F] Flight`, `[Z] No-Clip`, `[V] Speed`, `[xbutton1] Timer Manipulation`.
- Top-centre dock: nine icon buttons (brand mark, hotkeys/console, players, remote spy, console, script editor, server browser, music, settings).
- Window header chips: `Matcha` `Interface` `Pro`. Right side of the header: user name.
- Tabs (t=12, t=120): `Combat`, `Visuals`, `World`, `Character`, `Options`, `Configs`, `NPC`, `Teams`.

## Character (t=12, t=42, t=48)

**Hitbox Expander** — `Enabled`, `Visualize Hitbox`, `Team Check`, `Health Check`, `Hitbox Size`
(slider, shown 2.0), `Type` (dropdown, `Old`).

**Target Hovering** — `Enabled`, `Display Circle`, `Target Method` (`Closest To Mouse`), `Radius`
10.00, `Speed` 5.00.

**Desync** — `Enabled` (keybind `xbutton1` shown on the row), `Remove Walk Animation`,
`Display Server Position`, `Reset on Desync Off`, `Use Tick`, `Desync Interval` 10.

**Movement** — `No-Clip`, `Inf Jump`, `Click TP`, `Speed`, **`Speed Method`** (`Velocity`,
`Position`, `Slippery`), `Speed Amount`, `Flight`, **`Fly Method`** (`Velocity`, `Position`),
`Fly Amount` (162), `Jump`, `Jump Power` (50), `Float`, `Height` (10).

**Exploit** — `Timer Manipulation`, **`Method`** (`Steps`, `Multiply`), `Multiply` (3.34).

## Combat (t=120, t=240)

**Aimbot** — `Enabled`, `Team Check`, `Visible Check`, `Health Check`, `Sticky Aim`, `Distance`
500, `Sensitivity` 0.40, `Hit Part` (`Head`), `Aim Type` (`Mouse`), `Rage Method`, `Type`
(`Camera Teleport`).

**Misc** — `Resolver`.

**Silent Aim** — `Enabled`, `Team Check`, `Visible Check`, `Health Check`, `Sticky Aim`,
`Hit Chance`, `Distance` 500, `Hit Part` (`Head`), **`Method`** (`Experimental`).

**Trigger Bot** — `Enabled`, `Visible Check`, `Team Check`, `Hitbox Mul` 1.00, `Delay (ms)` 1,
`Release (ms)` 10.

## World (t=216)

**Camera Modification** — `Camera Field Of View`, `Amount` 62.

**Freecam** — `Enabled`, `Teleport on click`, `Lock Character Position`, `Speed`.

**World Lighting** — `Ambience`, `Custom Fog`, `Glow`, `Distance`, `Custom Exposure`,
`Exposure Compensation`, `Custom Brightness`.

## Options (t=192)

**Theme** — `Menu Key` (`pgdn`), `Accent Color` (swatch), `Preset` (`One Dark`).

**General** — `Streamproof`, `Vertical Sync`, `Auto Rescan Game`, `InGame Input Detection`,
`Set Roblox FPS` / `FPS` 60, `Raycast Enable`, `Raycast update (ms)` 2500, `Allow Unsafe Luau`,
`Hybrid Mode`, `Usage` (`Mid`).

**User Interface** — `Style` (`Classic`), `Dark Background`, `Snow Effect`, `Blur`, `Glass`.

**Session** — `Game ID`, `Place ID`, `Rejoin`, `Server Hop`, `Rescan`, `Eject`, `Eject Bind`
(`F10`).

**UI Elements** — `Watermark`, `Watermark Style` (`Single Row`), `View Explorer`,
`Explorer update (ms)` 500, `Keybind List`, `Notification Sound`, `Music Overlay`, `Keystroke`,
`Lag Notifier`, `Array List`.

## Teams (t=264)

`Use Custom Teams`, `Auto Detect Allied Team`, a `Team / Owner` table, `Quick Actions`
(`All Enemy`, `Reset to Enemy`).

## Method dropdowns, and what this build implements

The only *methods* (as opposed to toggles) the recording shows are these. They are the ones wired
now; none of the names were invented on our side.

| Where | Options in the video | Implementation |
|---|---|---|
| Speed Method | `Velocity`, `Position`, `Slippery` | `Movement::Tick`, `Config::speedMethod`, SPEED panel combo |
| Fly Method | `Velocity`, `Position` | `Movement::Tick`, `Config::flyMethod`, FLY panel combo |
| Timer Manipulation Method | `Steps`, `Multiply` | not implemented (needs a scheduler step write) |
| Aimbot Aim Type / Type | `Mouse`, `Camera Teleport` | camera write path exists as `aimMode 1`; no "Camera Teleport" variant |
| Silent Aim Method | `Legacy`, `Experimental`, `Redirection`, `Forced Magic-Bullet` (screenshot of the panel, 12 Dec) | `Legacy` = the dumped offsets only (`InputObject+0xBC`, then `MouseService+0xBC`); `Experimental` = same fields located at runtime plus a liveness probe; `Redirection` = click-time camera CFrame write (12 ms, view turns); `Forced Magic-Bullet` = camera viewport point (`Camera+0x2AC` candidate, packed pair), located by identity. Sources and reasoning: `docs/reference/SILENT_AIM.md` |
| Hitbox Expander Type | `Old` | one implementation, no Type switch |
| Target Method (hovering) | `Closest To Mouse` | target selection is closest-to-cursor already |
| Watermark Style | `Single Row` | single-row watermark only |
| Usage | `Mid` | not implemented |

### Behaviour of the three speed methods (defined, not styled after a guess)

- `Velocity`: writes `Humanoid.WalkSpeed` (plus `WalkSpeedCheck` in lockstep on this build).
- `Position`: leaves WalkSpeed alone and adds `speed * dt` to the root part's
  `Primitive.Position` along the move direction.
- `Slippery`: leaves WalkSpeed alone and writes `AssemblyLinearVelocity` along the move
  direction, so the engine keeps the momentum between ticks.

### Fly methods

- `Velocity`: re-writes `AssemblyLinearVelocity` every tick with `PlatformStand` set and
  `EvaluateStateMachine` cleared (the proven path on this build).
- `Position`: same flags, but translates `Primitive.Position` by `velocity * dt` and zeroes the
  assembly velocity so switching between the two cannot double the speed.
