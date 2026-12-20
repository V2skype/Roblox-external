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
    kSilentRotation = 4,
    kSilentMethodCount = 5,
};

struct Config {
    std::wstring processName = L"RobloxPlayerBeta.exe";
    int menuKey = VK_NEXT;  // Page Down
    bool clickThroughWhenClosed = true;
    float uiScale = 1.0f;
    // Frame-rate cap for the whole loop (UI, ESP and the per-frame game reads). Lower means less
    // CPU taken from the game; the overlay is a full-screen layered blit, so 240+ costs real time.
    int overlayFps = 120;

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
    int espHealthTextPos = 3;        // 0 = above the name, 1 = under the box, 2 = right of the box, 3 = on healthbar

    // Per-element colours as 0xRRGGBB, used when espTeamColors is off.
    int espColorBox = 0xE8E8EE;
    int espColorFill = 0xE8E8EE;
    int espColorSkeleton = 0xFFFFFF;
    int espColorName = 0xF0F0F6;
    int espColorHealth = 0xFFFFFF;  // white, as in the reference preview's health bar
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
    int espColorChams = 0xFFFFFF;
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
    // Matcha's trigger_bot_hitboxmul, applied here to the cursor test radius: a bigger multiplier
    // accepts the target from further off the exact part point, the overlay-side equivalent of a
    // hitbox that grew. The memory hitbox module is separate and untouched by this.
    float triggerHitboxMul = 1.0f;
    // Matcha's triggerbot_release_delay_ms: the button is held down for this long after the press
    // instead of being sent as one press/release pair. Released on stand-down as well, so no run
    // can leave the button down.
    int triggerReleaseMs = 0;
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
    // Legacy switch for "only while the aim key is held". Kept so old ini files still load; it is
    // translated into silentKeyMode (true -> hold, false -> always) and the panel edits the mode.
    bool silentRequireKey = false;
    // Matcha's keybind modes for silent aim, in its own enum order (its enum-to-string converter
    // at 0x1400feaa0 maps 0 toggle, 1 hold, 2 always, 3 click). "always" is the mode Matcha drives
    // the aim on its own schedule instead of reacting to a key, which is what our silent pin did
    // before this setting existed, so it stays the default.
    int silentKeyMode = 2;
    // Matcha compares the equipped tool's name against `Bow` and `Crossbow` in its silent-aim tick
    // (self-projectile exclusion). We do the same by standing the pin down while one of those two
    // is equipped. Matcha's exact branch body is not readable, so this is our reading of the
    // intent, not a copy of its code - it is a switch so it can be turned off in one click.
    bool silentSkipProjectiles = true;
    // Which part the Rotation method writes is resolved from the live camera (its child named
    // "Part" -> BasePart.Primitive -> Primitive.Rotation, Matcha's destination shape), so the old
    // silent_basis_part selector is retired; the key is ignored so an old ini still loads.
    // Put the primitive's original 36 bytes back when the pin stops. Matcha broadcasts a zeroed
    // record instead; restoring is the safer undo and the difference is deliberate.
    bool silentBasisRestore = true;
    int aimKey = VK_RBUTTON;  // hold to aim
    float aimFov = 220.0f;    // pixels from the cursor
    float aimSmooth = 4.0f;   // higher is slower
    float aimMaxDistance = 500.0f;
    bool aimFovCircle = true;
    int aimTargetPart = 0;   // 0 = head, 1 = torso, 2 = root, 3..8 = limbs, 9 = weighted (see below)
    // Route every read and write through a raw `syscall` stub instead of the exported ntdll/Win32
    // entry points - the transport Matcha uses for all of its memory traffic. Automatic fallback
    // to the Win32 call when the stub is unavailable or the kernel refuses a call.
    bool directSyscalls = true;

    // ---- ported from Matcha (docs/reference/PORTED_FEATURES.md) ----
    // Silent-aim hit-part weights: the four percentages Matcha's silent panel exposes as
    // Head % / Body % / Legs % / Arms %. They are used when aimTargetPart is 9 (Weighted) and a
    // part with weight 0 is never picked. A roll that lands on knees or shoulders picks one side
    // at random, because our part list has no "either" entry.
    float silentPartChance[4] = {60.0f, 30.0f, 8.0f, 2.0f};  // head, body, legs, arms
    // Silent-aim prediction, split per axis the way Matcha's silent panel splits it: X is the
    // horizontal plane (x/z), Y the vertical axis. Matcha's tick adds Primitive.AssemblyLinearVelocity
    // divided by these values (0x1401001a4 on the 2026-12-15 image), so they are lead-time
    // divisors in seconds (1.00 = one second of velocity), not percentages. 0 = no lead on that
    // axis. The video's slider defaults are 1.00 / 1.00.
    float silentPredictX = 0.0f;
    float silentPredictY = 0.0f;
    // Matcha's silent panel "Hit Chance" block (controls ##s2h): a roll separate from aimHitChance
    // above. It decides whether a shot is clean; when it is not, the aim point is deviated by a
    // random angle between Min Spread and Max Spread degrees, at a random azimuth. The roll is
    // repeated at most every 100 ms, which is the throttle Matcha applies, so one burst keeps its
    // deviation instead of the point moving every frame.
    bool silentHitChanceOn = false;
    float silentHitChance = 100.0f;  // %, share of shots that stay on the part
    float silentSpreadMin = 0.0f;    // degrees (Matcha slider range 0..10)
    float silentSpreadMax = 10.0f;   // degrees (Matcha slider range 0..20)
    // Bullet tracers for silent-aim hits (ported from the reference silent loop's health-drop
    // block): each health drop on the pinned target draws a short fading line from the camera to
    // that target. Colour is 0xRRGGBB, thickness in pixels. Off by default; the Feedback card on
    // the Options tab toggles it and colours it, the ini keys are silent_tracers /
    // silent_tracer_color / silent_tracer_thickness.
    bool silentTracers = false;
    int silentTracerColor = 0xE84E4E;
    float silentTracerThickness = 1.5f;
    // Silent aim gets its own FOV ring and radius (Matcha: silent_fov_on / _glow / _color).
    // `silentFov` is also the gating radius in silent mode, so the ring is the real gate.
    bool silentFovOn = false;
    bool silentFovGlow = false;
    int silentFovColor = 0xE84E4E;
    float silentFov = 220.0f;  // px from the cursor
    // Ring styling shared by the aim and silent rings.
    bool aimFovFilled = false;
    bool aimFovGlow = false;
    int aimFovColor = 0xE8E8EE;
    int aimFovColor2 = 0xB607AE;
    int silentFovStyle = 0;

    // Ported aimbot behaviour.
    int aimEaseStyle = 1;        // 1 linear .. 10 ease-in-out-sine, 0 = off (snap by 1/smooth)
    float aimPrediction = 0.0f;  // percent of target velocity added to the aim point
    // Matcha's Prediction and Smoothness cards split the gain per screen axis: X is horizontal,
    // Y vertical. aimPredictX/Y are percent of velocity like aimPrediction; aimSmoothY is the
    // vertical divisor for mouse mode (aimSmooth stays the horizontal one). The single-value
    // keys stay on disk so an older ini still loads (aim_prediction fills both axes).
    bool aimPredictOn = true;
    float aimPredictX = 0.0f;
    float aimPredictY = 0.0f;
    float aimSmoothY = 4.0f;
    // Silent aim gets the same Prediction card toggle; off passes 0/0 so the pair has no effect.
    bool silentPredictOn = true;
    // Prediction horizon in seconds and the acceleration term from Matrix's
    // motionHistory.Predict: point + v*t + 0.5*a*t^2, with the horizon capped at 2 s there. The
    // term is a second-order fit over the last two velocity samples, clamped below, so a strafing
    // target leads correctly instead of only linearly.
    float aimPredictHorizon = 0.12f;
    bool aimPredictAccel = false;
    bool aimSticky = false;      // keep the current target until it dies or leaves the FOV
    bool aimTeamCheck = false;
    bool aimHealthCheck = false;
    float aimMinHealth = 0.0f;
    // Matcha's aimbot_wallcheck: a target whose aim point is blocked by a cached world part from
    // the camera's eye is skipped. Uses the same occluder cache and ray test as the ESP
    // line-of-sight colour (Game::LineOfSight); invisible until the occluder list is built.
    bool aimVisCheck = false;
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
    int uiAccent = 0xA83A8C;     // 0xRRGGBB, used by every active control
    float uiOpacity = 0.94f;     // window + panel background alpha (the "glass" slider)
    float uiRounding = 6.0f;     // panel / field corner radius, px
    bool uiHighlight = true;     // 1 px accent line along the top of the menu

    // Palette tokens. The token set and its presets live in the Rust core (core/src/theme.rs);
    // these are the persisted values so a restart reproduces the menu exactly. The accent token is
    // uiAccent above, kept separate so an ini written before the token set still loads its accent.
    int uiColorBackground = 0x181A22;
    int uiColorPanel = 0x202127;
    int uiColorField = 0x2B2C33;
    int uiColorBorder = 0x2F313A;
    int uiColorBorderStrong = 0x3D404B;
    int uiColorText = 0xE6E6EE;
    int uiColorMuted = 0x8B8B96;
    int uiThemePreset = 0;  // last built-in preset applied, shown by the appearance combo

    // MOCHA HUD shell drawn over the game while the menu is closed: the top-left info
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
    float worldBrightness = 0.0f;   // Roblox default is 1; >1 flattens the scene light
    bool worldClockEnabled = false;
    float worldClockTime = 1.21f;   // 0..24 hours
    // Lighting.ExposureCompensation. The reference menu exposes it as "Custom Exposure".
    bool worldExposureEnabled = false;
    float worldExposure = -0.75f;   // -5..5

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
    float crosshairGap = 0.0f;    // pixels between the centre and each arm
    float crosshairSize = 50.0f;   // arm length, pixels
    int crosshairColor = 0xE84E4E;  // 0xRRGGBB
    // Matcha's crosshair_* set. Style 0 is the four-arm cross this tool always drew; 1 dot only,
    // 2 ring, 3 segmented ring that rotates at `crosshairRotationSpeed` degrees per second.
    int crosshairStyle = 3;
    int crosshairSegments = 4;
    float crosshairRotationSpeed = 1.73f;  // degrees/s, style 3 only
    bool crosshairDot = true;
    int crosshairDotColor = 0xE84E4E;
    float crosshairDotRadius = 1.5f;
    int crosshairOutlineColor = 0x6E1B1B;
    float crosshairOutlineThickness = 2.0f;  // px added around every stroke
    // Draw the crosshair on the aimbot's current target screen point instead of the cursor, so
    // the aim point is visible while the mouse path travels toward it.
    bool crosshairFollowTarget = false;
    bool autoclickerEnabled = false;
    int autoclickerKey = 'C';
    int autoclickerCps = 10;      // clicks per second, 1..25
    bool watermarkEnabled = true;

    // ---- Matcha UI parity (reference video 2026-12-19) -------------------------------
    // Aimbot card.
    float aimSensitivity = 0.30f;   // mouse step multiplier; 0.30 is neutral (x1.0)
    bool aimResolver = false;       // Aimbot card -> Misc -> Resolver
    bool aimPredictResolver = false;  // Prediction card -> Misc -> Resolver
    bool aimSmoothOn = true;        // Smoothness card -> Enabled
    bool aimSmoothResolver = false;
    bool aimFovResolver = false;
    int aimFovStyle = 0;            // 0 = Smooth
    bool rageMethod = false;        // Rage Method (write path not resolved on this build)
    int rageType = 0;               // 0 Camera Teleport, 1 Character Teleport
    // Silent Aim card has its own checks in the reference layout.
    bool silentTeamCheck = false;
    bool silentVisCheck = false;
    bool silentHealthCheck = false;
    bool silentSticky = false;
    float silentDistance = 500.0f;
    bool silentFovFilled = false;
    bool triggerVisCheck = false;
    // Visuals.
    int espNameType = 0;            // 0 = Name
    bool espFlagBox = true;
    bool espFlagName = true;
    int espColorHealthText = 0xFFFFFF;
    int espChamsMode = 0;           // 0 = Engine
    int espChamsEffect = 0;         // 0 = Solid, 1 = Wireframe, 2 = Glow, 3 = Outline
    int espChamsColorName = 0;      // legacy key; the combo now writes espColorChams directly
    // ESP customization (video Visuals tab: Box / Chams / Skeleton / Tracer detail rows).
    float espBoxThickness = 1.2f;        // px, 0.5..4
    float espCornerLength = 0.25f;       // corner bracket arm as a share of the shorter side
    float espSkeletonThickness = 1.4f;   // px, 0.5..4
    int espSkeletonStyle = 0;            // 0 = Lines, 1 = Joints, 2 = Wireframe (part boxes)
    bool espSkeletonHead = true;         // head circle around the Head part
    float espTracerThickness = 1.4f;     // px, 0.5..4
    float espHeadDotSize = 3.0f;         // px radius, 1..8
    int espDistanceUnit = 0;             // 0 = Meters, 1 = Studs
    // Online presence endpoint (contract in presence.hpp). Empty = online count unknown.
    std::string presenceUrl;
    int espTracerOrigin = 1;        // 0 Top, 1 Middle, 2 Bottom, 3 Mouse
    bool espEquippedItem = false;
    bool espProfilePicture = false;
    int espColorDistance = 0xFFFFFF;
    int espColorEquippedItem = 0xFFFFFF;
    int espColorHeadDot = 0xFFFFFF;
    int espColorHeadDotGlow = 0xFFFFFF;
    int espColorProfilePicture = 0xFFFFFF;
    float espOofRadius = 100.0f;
    float espOofSize = 7.50f;
    int radarType = 0;              // 0 = 2D
    float crosshairThickness = 0.50f;
    bool crosshairOutlineOn = true;
    // World.
    bool worldGlowEnabled = false;
    float worldFogDistance = 0.0f;  // Custom Fog -> Distance (0 = keep FogStart/FogEnd as stored)
    bool freecamEnabled = false;
    int freecamKey = 'L';
    bool freecamTeleportClick = false;
    int freecamTeleportKey = 'N';
    bool freecamLockCharacter = false;
    float freecamSpeed = 1.50f;
    bool waypointTween = false;
    float waypointTweenSpeed = 200.0f;
    bool waypointVisualize = false;
    // Character.
    int hitboxKey = 'J';
    bool hitboxVisualize = false;
    bool hitboxTeamCheck = false;
    bool hitboxHealthCheck = false;
    float hitboxSize = 20.0f;       // percent growth; 20 -> 1.2x (see Exploits::TickHitbox)
    int hitboxType = 0;             // 0 = Old, 1 = New
    int hoverKey = 'X';
    int hoverCircleColor = 0xFF40C8;
    bool desyncEnabled = false;
    int desyncKey = VK_XBUTTON1;
    bool desyncNoWalkAnim = false;
    bool desyncShowServer = false;
    bool desyncResetOnOff = false;
    bool desyncUseTick = false;
    int desyncInterval = 10;
    int noclipKey = 'Z';
    bool infJump = false;
    int clickTpKey = VK_LCONTROL;
    bool jumpFloat = false;
    float jumpHeight = 10.0f;
    int jumpColor = 0xFFFFFF;
    bool explodeEnabled = false;
    int explodeKey = 'Y';
    int explodeMethod = 0;          // 0 = Steps
    float explodeMultiply = 1.00f;
    // Options.
    bool optStreamproof = false;
    bool optVSync = false;
    bool optAutoRescan = true;
    bool optIngameInput = true;
    bool optSetRobloxFps = false;
    int optRobloxFps = 253;
    bool optRaycast = false;
    int optRaycastMs = 2500;
    bool optUnsafeLuau = false;
    bool optHybrid = false;
    int optUsage = 1;               // 0 Low, 1 Mid, 2 High
    int uiStyle = 3;                // 0 Classic, 1 Compact, 2 Blur, 3 Glass (reference's translucent look)
    bool uiDarkBackground = true;
    bool uiSnow = false;
    bool uiBlur = false;
    bool uiGlass = false;
    int ejectKey = VK_F10;
    int watermarkStyle = 0;         // 0 Single Row, 1 Two Row
    bool uiViewExplorer = false;
    int explorerUpdateMs = 500;
    bool hudKeybindList = true;
    bool hudNotificationSound = true;
    bool hudMusicOverlay = false;
    bool hudKeystroke = false;
    bool hudLagNotifier = false;
    bool hudArrayList = true;
    // NPC / Teams.
    bool npcUseEnabled = false;
    bool npcAuto = false;
    bool teamsCustom = false;
    bool teamsAutoAllied = false;
    bool configTooltip = false;
    std::wstring userDisplayName;   // empty = local player name

    static std::filesystem::path DefaultPath();

    void Load(const std::filesystem::path& path);
    void Save(const std::filesystem::path& path) const;
};
