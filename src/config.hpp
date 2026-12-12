#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

// Silent-aim output paths, named after the reference client's Method dropdown. The numbers are the
// values stored in the ini, so the order below is also the on-disk order and the combo order.
enum SilentMethod : int {
    kSilentLegacy = 0,
    kSilentExperimental = 1,
    kSilentRedirection = 2,
    kSilentForcedMagicBullet = 3,
    kSilentMethodCount = 4,
};

struct Config {
    std::wstring processName = L"RobloxPlayerBeta.exe";
    int menuKey = VK_NEXT;  // Page Down
    bool clickThroughWhenClosed = true;
    float uiScale = 1.0f;
    // Frame-rate cap for the whole loop (UI, ESP and the per-frame game reads). Lower means less
    // CPU taken from the game; the overlay is a full-screen layered blit, so 240+ costs real time.
    int overlayFps = 180;

    bool speedEnabled = false;
    float speedValue = 100.0f;
    int speedKey = VK_F2;
    // Method names and their behaviour are taken from the reference tool in the 5:54 recording:
    // 0 = Velocity (AssemblyLinearVelocity), 1 = Position (root CFrame translation), 2 = Slippery
    // (velocity along the move direction with WalkSpeed left alone, so momentum is kept).
    int speedMethod = 0;
    // Measured 2026-12-06: Walkspeed alone gets the client kicked; writing WalkspeedCheck in
    // lockstep keeps it alive, so it defaults to on.
    bool syncWalkSpeedCheck = true;

    bool flyEnabled = false;
    // Hides your own character while it is in the way (fly, noclip). Client-side only: writes
    // BasePart.Transparency = 1 on the local character's parts and restores them on toggle-off.
    bool hideSelfEnabled = false;
    bool hideSelfWithFly = true;  // engage automatically while fly is on
    float flySpeed = 60.0f;
    int flyKey = VK_F3;
    // 0 = Velocity (AssemblyLinearVelocity, the proven path), 1 = Position (root CFrame translation).
    int flyMethod = 0;

    // Jump power. Written to Humanoid.JumpPower. This build exposes no JumpPowerCheck field (only
    // WalkSpeed has a lockstep check at 0x39C), so the write is unverified in game and off by
    // default for that reason.
    bool jumpEnabled = false;
    float jumpPower = 50.0f;
    int jumpKey = VK_F5;

    bool espEnabled = false;
    int espKey = VK_F4;
    bool espBoxes = true;
    bool espNames = true;
    bool espHealth = true;
    bool espDistance = true;
    bool espSkeleton = true;
    bool espTeamCheck = false;
    bool espTracers = false;
    bool espBoxFill = false;
    bool espHeadDot = true;
    float espMaxDistance = 500.0f;   // render distance: entities past this are skipped

    // New ESP presentation switches (ported from the maple/tea bases).
    bool espHealthText = true;      // numeric "73/100" under the name
    bool espTeamColors = false;     // hostile red / friendly green instead of one colour
    bool espOffscreenArrows = false;  // arrow at the screen edge for targets outside the view
    int espBoxStyle = 0;            // 0 = full box, 1 = corner brackets, 2 = 3D world box
    float espFillOpacity = 0.10f;   // 0..1, used when espBoxFill is on

    // ESP surface options (the group set the 12-11 reference menu exposes).
    bool espOutline = true;          // dark outline behind the box and skeleton strokes
    bool espGlow = false;            // soft outer glow around the box
    bool espTextBackground = false;  // filled plate behind the name / health text
    bool espTextGradient = false;    // name drawn as a gradient from espColorName to espColorName2
    int espColorName2 = 0xB607AE;
    bool espSelf = false;            // also draw the local character
    bool espHealthBased = false;     // bar colour follows the health ratio instead of espColorHealth
    bool espHeadDotGlow = false;
    int espHealthTextPos = 0;        // 0 = above the name, 1 = under the box, 2 = right of the box

    // Per-element colours as 0xRRGGBB, used when espTeamColors is off.
    int espColorBox = 0xE8E8EE;
    int espColorFill = 0xE8E8EE;
    int espColorSkeleton = 0xFFFFFF;
    int espColorName = 0xF0F0F6;
    int espColorHealth = 0x60D676;
    int espColorTracer = 0xE84E4E;

    // Line-of-sight colouring: a target the geometric ray test cannot see (behind a wall) is
    // drawn in espColorHidden, a visible one in espColorVisible. Both feed every element, the
    // same way team colours do, so a box, skeleton and tracer never disagree.
    bool espVisCheck = false;
    int espColorVisible = 0x39FF6A;
    int espColorHidden = 0xFF3B3B;

    // Chams: a filled silhouette over each character's measured box. External, so it is a
    // body-sized fill on the overlay rather than a depth-buffer effect; the box follows the
    // character's real AABB, so it reads as a solid body through walls.
    bool espChams = false;
    int espColorChams = 0xFF40C8;
    float espChamsOpacity = 0.32f;  // 0..1
    int espChamsStyle = 0;          // 0 = solid fill, 1 = fill + bright rim

    // Radar: a top-down projection of the tracked entities drawn on the overlay.
    bool radarEnabled = false;
    float radarRange = 300.0f;      // studs from the local player to the radar edge
    float radarSize = 180.0f;       // pixels, square
    bool radarRotate = true;        // rotate so the camera forward points up

    // Triggerbot. Fires the left mouse button when a tracked body part is under the crosshair.
    bool triggerEnabled = false;
    int triggerKey = 'X';           // hold to arm (VK_LBUTTON would fight the game's own fire)
    float triggerFovPx = 8.0f;      // pixels around the cursor
    int triggerDelayMs = 0;         // wait before the click
    int triggerCooldownMs = 120;    // minimum time between clicks
    bool triggerKnockCheck = false;  // skip characters whose Humanoid.PlatformStand (0x1D5) is set
    bool triggerTeamCheck = false;
    float triggerRange = 1000.0f;   // studs
    int triggerTargetPart = 0;      // same part index as aimTargetPart

    bool aimEnabled = false;
    // 0 = mouse (visible cursor movement), 1 = camera (writes the Camera CFrame in memory),
    // 2 = silent (the camera is turned to the target only while the fire button is down and is
    // restored the moment it is released, so the view never visibly follows the target).
    int aimMode = 0;
    // Probability (1..100) that silent aim applies to a click. 100 = every shot. Rolled once per
    // left click in the silent writer thread; the mouse and camera modes never roll it.
    int aimHitChance = 100;
    // Silent aim output (aimMode 2 only). The four names are the ones the reference client shows;
    // each maps to a distinct write path, and a method whose path is not proven on this build says
    // so instead of writing somewhere guessed.
    //  kSilentLegacy           = MouseService.MousePosition at the dumped offset only.
    //  kSilentExperimental     = the same field, located at runtime (dump first, then a scan of the
    //                            service object), plus a readback liveness probe.
    //  kSilentRedirection      = click-time camera CFrame redirect (the view turns for the window).
    //  kSilentForcedMagicBullet= the tool-shot CFrame; not resolved on this build, issues no writes.
    // Forced Magic-Bullet by default: it is the only one of the four with a field verified on this
    // build (Camera+0x284, see offsets_roblox.hpp). Legacy and Experimental write a mouse field the
    // client holds but does not build the shot ray from on this client.
    int silentMethod = kSilentForcedMagicBullet;
    // When set, silent aim only pins while the aim key is held (extra safety for games where a
    // stray shot while idling would be noticed). Off by default: silent aim fires with LMB alone.
    bool silentRequireKey = false;
    int aimKey = VK_RBUTTON;  // hold to aim
    float aimFov = 220.0f;    // pixels from the cursor
    float aimSmooth = 4.0f;   // higher is slower
    float aimMaxDistance = 400.0f;
    bool aimFovCircle = true;
    int aimTargetPart = 0;   // 0 = head, 1 = torso, 2 = root, 3..8 = limbs / all parts, see AimPoint

    // Ported aimbot behaviour.
    int aimEaseStyle = 1;        // 1 linear .. 10 ease-in-out-sine, 0 = off (snap by 1/smooth)
    float aimPrediction = 0.0f;  // percent of target velocity added to the aim point
    bool aimSticky = false;      // keep the current target until it dies or leaves the FOV
    bool aimTeamCheck = false;
    bool aimHealthCheck = false;
    float aimMinHealth = 0.0f;
    float aimHumanize = 0.0f;    // legacy straight-path jitter; kept so old ini files still parse

    // Humanizer (mouse mode). Shapes the whole path instead of adding jitter to one step:
    // curved approach, minimum-jerk timing, hand tremor, overshoot + settle, reaction delay and
    // continuous pursuit of a moving target. Ignored while Instant is on.
    bool aimHumanizer = false;
    int aimHmnStyle = 1;          // 0 straight, 1 curved, 2 tracing, 3 flick + settle
    float aimHmnCurve = 0.35f;    // 0..1 curvature as a fraction of the pull distance
    float aimHmnTremor = 1.0f;    // px of hand noise
    float aimHmnOvershoot = 8.0f; // px past the target before the settle (style 3)
    float aimHmnReaction = 0.0f;  // ms before the first movement
    float aimHmnVariance = 0.35f; // 0..1 per-engagement randomness
    float aimHmnMaxSpeed = 1400.0f;  // px/s
    float aimHmnDuration = 1.0f;  // >1 slower, <1 faster

    // ---- menu appearance ----------------------------------------------------
    int uiAccent = 0xE4B85F;     // 0xRRGGBB, used by every active control
    float uiOpacity = 0.94f;     // window + panel background alpha (the "glass" slider)
    float uiRounding = 6.0f;     // panel / field corner radius, px
    bool uiHighlight = true;     // 1 px accent line along the top of the menu

    // Palette tokens. The token set and its presets live in the Rust core (core/src/theme.rs);
    // these are the persisted values so a restart reproduces the menu exactly. The accent token is
    // uiAccent above, kept separate so an ini written before the token set still loads its accent.
    int uiColorBackground = 0x121017;
    int uiColorPanel = 0x1A1820;
    int uiColorField = 0x15131A;
    int uiColorBorder = 0x2C2833;
    int uiColorBorderStrong = 0x3F3948;
    int uiColorText = 0xF0E9DD;
    int uiColorMuted = 0x9C94A2;
    int uiThemePreset = 0;  // last built-in preset applied, shown by the appearance combo

    // ILLUMINATI HUD shell drawn over the game while the menu is closed: the top-left info
    // pill (emblem, FPS, frame ms, session timer, local player), the active-bind list under it
    // and the centred quick-launch dock. All three are drawn from live state only; nothing here
    // changes what the tool reads or writes.
    bool hudEnabled = true;
    bool hudShowBinds = true;
    bool hudShowDock = true;

    // Bottom-right character figure: a backgroundless PNG over the game, no card or controls. It is
    // drawn from the overlay's own draw list, so it follows the client window's rect and never
    // covers the menu. `figureMenuOnly` limits it to the time the menu is open; off means it stays
    // up over the game like the reference.
    bool figureEnabled = true;
    bool figureMenuOnly = false;
    float figureHeight = 0.30f;   // fraction of the client height
    float figureOffsetX = 0.0f;   // px added to the default bottom-right anchor
    float figureOffsetY = 0.0f;
    bool figureFlip = false;      // mirror horizontally
    float figureOpacity = 1.0f;   // 0..1
    bool figureKeyWhite = true;   // cut a plain white background out of the image
    bool figureShadow = true;     // soft drop shadow behind the figure so it reads on any scene
    std::wstring figurePath;      // empty = assets\figure_girl.png next to the exe

    // Skips smoothing, the settle tick and (mouse mode) any edge relayout: the crosshair lands on
    // the target on the first tick it is seen. Aim assist smoothing is ignored while this is on.
    bool aimInstant = false;
    // Mouse mode only: when the cursor is about to hit the client edge (Windows clips the motion
    // there and the camera stops turning) it is recentred first. On by default because without it
    // a fast flick silently stops tracking.
    bool aimEdgeRelayout = true;

    // Feedback.
    bool hitsoundEnabled = false;
    float hitsoundVolume = 0.6f;             // 0..1
    std::wstring hitsoundPath;                // empty = built-in click
    bool killsoundEnabled = false;
    std::wstring killsoundPath;               // empty = built-in double click
    float killsoundVolume = 0.7f;             // 0..1
    bool hitmarkerEnabled = true;
    float hitmarkerScale = 1.0f;
    bool notificationsEnabled = true;
    float notificationsDuration = 3.0f;      // seconds a toast stays
    bool performanceOverlay = false;

    // ---- character exploits -------------------------------------------------
    // Noclip clears Primitive.Flags.CanCollide on the local character's own primitives. Client-
    // side only: a server that re-simulates collision still stops you at the wall.
    bool noclipEnabled = false;

    // Hitbox expander multiplies the Primitive.Size of every other character's parts. Off by
    // default because the engine may rewrite Size from the assembly each frame; the module
    // re-applies at 20 Hz to fight it and reports how many parts it holds.
    bool hitboxEnabled = false;
    float hitboxScale = 1.6f;  // 1.0 = untouched, 3.0 = triple size
    // Which parts grow: 0 = every part, 1 = body (head / torso / root), 2 = head only. Modes 1
    // and 2 need the part names from the Players scan; a character found only through the
    // primitive walk has no names and falls back to every part.
    int hitboxMode = 0;

    // Wall bang clears Primitive.Flags.CanQuery on the world parts the client's own raycasts
    // would stop at. Only effective in games whose hitscan runs on the client.
    bool wallbangEnabled = false;

    // ---- world (Lighting service) -------------------------------------------
    bool worldFogEnabled = false;
    float worldFogStart = 0.0f;
    float worldFogEnd = 250.0f;
    int worldFogColor = 0xB8B8C0;   // 0xRRGGBB
    bool worldAmbientEnabled = false;
    int worldAmbientColor = 0xE8E8F0;
    bool worldBrightnessEnabled = false;
    float worldBrightness = 2.0f;   // Roblox default is 1; >1 flattens the scene light
    bool worldClockEnabled = false;
    float worldClockTime = 12.0f;   // 0..24 hours
    // Lighting.ExposureCompensation. The reference menu exposes it as "Custom Exposure".
    bool worldExposureEnabled = false;
    float worldExposure = 2.0f;     // 0..5

    // Camera modification: Camera.FieldOfView in degrees, the "Camera Modification" panel.
    bool worldFovEnabled = false;
    float worldFov = 70.0f;         // 20..120 degrees

    // ---- target hovering (CHARACTER tab) ------------------------------------
    // Soft cursor pull toward the character nearest to the cursor inside `hoverRadius` pixels,
    // `hoverSpeed` pixels per tick. Method 0 is "Closest To Mouse", the only method the reference
    // menu lists.
    bool hoverEnabled = false;
    bool hoverCircle = false;       // draw a ring on the hover target
    int hoverMethod = 0;
    float hoverRadius = 10.0f;      // pixels around the cursor
    float hoverSpeed = 5.0f;        // pixels per tick

    bool allowOtherBuild = false;

    // Overlay dressing: custom crosshair, clicker, watermark.
    bool crosshairEnabled = false;
    float crosshairGap = 5.0f;    // pixels between the centre and each arm
    float crosshairSize = 9.0f;   // arm length, pixels
    int crosshairColor = 0x39FF88;  // 0xRRGGBB
    bool autoclickerEnabled = false;
    int autoclickerKey = 'C';
    int autoclickerCps = 10;      // clicks per second, 1..25
    bool watermarkEnabled = true;

    static std::filesystem::path DefaultPath();

    void Load(const std::filesystem::path& path);
    void Save(const std::filesystem::path& path) const;
};
