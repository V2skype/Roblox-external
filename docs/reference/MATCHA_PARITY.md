# Matcha config schema vs. ours

Source: `matcha_strings.txt`, a live heap dump of `C:\Users\janos\Downloads\dadad\loader\usermode\app.exe`
(pid 2412, 2026-12-13). 105 config keys were recovered verbatim, several with their live values
(`"silent_method":3`, `"silent_range":500`, `"silent_sticky_aim":false`, `"triggerbot_delay_ms":1`,
`"aimbot":true`, `"aimbot_range":500`, `"sensitivity":0.4`, …). Fragments are truncated at 160
characters each, so the values are partial; the key names are complete.

Our own key names differ in spelling only for the first group below, so a raw key diff is
misleading. Comparison is by meaning.

## Covered already (different key name)

| Matcha key | Ours |
|---|---|
| `silent_aim`, `silentkey`, `silentkeymethod` | `aim_enabled` (mode `silent aim`), `aim_key`, silent-require-key |
| `silent_range`, `silent_teamcheck`, `silent_wallcheck`, `silent_healthcheck`, `silent_hitpart` | `aim_max_distance`, `aim_team_check`, (no wallcheck / healthcheck for silent), `aim_target_part` |
| `silent_sticky_aim`, `sticky_aim` | `aim_sticky` |
| `aimbot`, `aimbot_range`, `aimbot_hitpart`, `aimkey`, `aimtype`, `targetmethod` | `aim_enabled` (mode camera/mouse), `aim_max_distance`, `aim_target_part`, `aim_key`, `aim_mode`, target selection is closest-to-cursor |
| `triggerbot`, `triggerbot_delay_ms`, `triggerbot_teamcheck` | `trigger_enabled`, `trigger_delay_ms`, `trigger_team_check` |
| `esp`, `distance_esp`, `render_distance`, `skeleton`, `tracers`, `tracers_color`, `self_esp`, `show_only_visible`, `esp_visible_color`, `esp_notvisible_color`, `fov`, `fov_filled`, `display_circle` | `esp_*` (boxes, names, health, distance, skeleton, tracers, colours, vis check with two colours), `esp_max_distance`, `esp_self`, `aim_fov`, `aim_fov_circle` |
| `hitbox_extend`, `hitbox_size`, `hitbox_part`, `hitbox_visualize` | `hitbox_enabled`, `hitbox_scale`, `hitbox_mode` |
| `fog_value`, `clocktime_value` (Lighting) | `world_*` fog/lighting keys, offsets `LightingFogStart/End`, `LightingClockTime` |
| `sizing_type`, `fontstyle`, `crosshair_color`, `crosshair_enabled` | `ui_*`, `crosshair_*` |

## Not implemented (real gaps)

| Matcha feature | Keys | What it needs |
|---|---|---|
| ~~Crosshair styles~~ | `crosshair_style`, `crosshair_segments`, `crosshair_rotation_speed`, `crosshair_length`, `crosshair_dot`, `crosshair_dot_color`, `crosshair_dot_radius`, `crosshair_outline_color`, `crosshair_outline_thickness`, `crosshair_follow_target` | **done** — styles 0–3, dot/outline styling and follow-target in `crosshair.cpp`; see `PORTED_FEATURES.md` §6. `crosshair_length` is the existing `crosshair_size`. |
| ~~Aim FOV ring styling~~ | `fov_filled`, `fov_glow`, `silent_fov_on`, `silent_fov_glow`, `silent_fov_color` | **done** — filled/glow/colour and a separate silent ring whose radius is also the silent gate; `PORTED_FEATURES.md` §3 |
| Desync (character position mismatch) | `desynctype`, `desyncwaittime`, `reset_on_desync_off` | local character CFrame write; needs the character's CFrame field measured |
| Freecam | `freecam`, `freecamkey`, `freecam_speed`, `freecamtype` | camera CFrame write (offsets `CameraRotation`/`CameraPosition` exist) |
| Third person | `thirdperson` | camera offset write |
| Anti-AFK | `anti_afk` | synthetic input (SendInput) |
| Rapid fire | `rapidfire` | tool cooldown field, not resolved on this build |
| Timer manipulation | `timer_manipulation`, `timer_method`, `timer_speed`, `timerkey`, `timertype` | scheduler step field, not resolved |
| Target strafe | `target_strafe`, `targetstrafekey`, `targetstrafedistance` | strafe around target: move direction write (`HumanoidMoveDirection` exists) |
| Target HUD | `targethud` | overlay + entity read, already available |
| Server position / resolver | `show_server_position`, `resolver`, `ragetype`, `raycastragebot`, `enable_raycast`, `raycast_update`, `sensitivity` | server-side replication data, not mapped |
| ~~Silent extras~~ | `silent_hitpart_chance` (4 weights), `silent_prediction`, `silent_prediction_x/y`, `silent_smoothing` | **mostly done** — per-axis silent prediction and the four part weights land on our own aim point (`PORTED_FEATURES.md` §1–2). `silent_smoothing` has no separate equivalent; the silent methods write a final point rather than a curve. |
| ~~Trigger extras~~ | `trigger_bot_hitboxmul`, `triggerbot_release_delay_ms` | **done** — radius multiplier and a held press with a guaranteed release; `PORTED_FEATURES.md` §5 |
| ~~Aimbot wallcheck~~ | `aimbot_wallcheck` | **done** — `aim_vis_check` skips targets whose aim point is blocked from the camera eye by a cached world part; `Game::LineOfSight` uses the same occluder cache and ray test as the ESP visibility colour; see `PORTED_FEATURES.md` "Round 5" |

The one that matters for "as good as Matcha" is the silent-aim write target. Everything above is
either overlay work or a field this build has not been measured for; none of it is blocked by
Matcha being closed source.
