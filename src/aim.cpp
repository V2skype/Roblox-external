#include "aim.hpp"

#include "friends.hpp"
#include "offsets_roblox.hpp"
#include "parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

namespace {

const char* g_state = "idle";

// Uncalibrated: how much of the target's velocity is folded into the aim point at 100 %.
constexpr float kPredictionHorizon = 0.12f;  // seconds of travel added
constexpr float kMaxPredictedSpeed = 400.0f;  // studs/s, clamped so a teleport cannot throw the aim

float Length(const Vec3& value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 Cross(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Returns false for a zero or non-finite vector instead of producing a NaN basis.
bool Normalize(Vec3& value) {
    if (!parts::Finite(value)) return false;
    const float length = Length(value);
    if (!(length > 1e-5f) || !std::isfinite(length)) return false;
    value = value * (1.0f / length);
    return true;
}

bool ClientSize(HWND window, float& width, float& height) {
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client)) return false;
    width = static_cast<float>(client.right - client.left);
    height = static_cast<float>(client.bottom - client.top);
    return width >= 64.0f && height >= 64.0f;
}

bool CursorInClient(HWND window, float& x, float& y) {
    POINT cursor{};
    if (!GetCursorPos(&cursor) || !ScreenToClient(window, &cursor)) return false;
    x = static_cast<float>(cursor.x);
    y = static_cast<float>(cursor.y);
    return true;
}

bool Usable(const Game& game, const Entity& entity) {
    if (!entity.valid || game.IsSelf(entity) || entity.model == 0) return false;
    if (!(entity.health > 0.0f) || !(entity.maxHealth > 0.0f)) return false;
    return parts::Finite(entity.center);
}

// A field holds the cursor when its two floats are the cursor's client position. The tolerance is
// a few pixels because the client only refreshes MousePosition when the mouse moves, so the value
// can lag the real cursor by a frame or two.
bool TracksCursor(const float pair[2], float cursorX, float cursorY) {
    if (!std::isfinite(pair[0]) || !std::isfinite(pair[1])) return false;
    return std::fabs(pair[0] - cursorX) <= 4.0f && std::fabs(pair[1] - cursorY) <= 4.0f;
}

// Scans the MouseService object for the Vector2 that holds the cursor. Returns false unless
// exactly one aligned pair matches, so an ambiguous object is refused rather than guessed at.
bool FindCursorField(const Game& game, uintptr_t service, float cursorX, float cursorY,
                     uintptr_t& offset) {
    unsigned char block[0x200]{};
    if (!game.ReadBytes(service, block, sizeof(block))) return false;
    uintptr_t found = 0;
    int matches = 0;
    for (std::size_t at = 0; at + sizeof(float) * 2 <= sizeof(block); at += sizeof(float)) {
        float pair[2];
        std::memcpy(pair, block + at, sizeof(pair));
        if (!TracksCursor(pair, cursorX, cursorY)) continue;
        found = at;
        ++matches;
    }
    if (matches != 1) return false;
    offset = found;
    return true;
}

bool TeamAllows(const Game& game, const Entity& entity) {
    const GameStatus& status = game.Status();
    if (!status.localTeamKnown || status.localTeam == 0) return true;
    if (!entity.teamKnown || entity.team == 0) return true;
    return entity.team != status.localTeam;
}

}  // namespace

const char* AimStateName() { return g_state; }

const char* Aimbot::EaseName(int style) {
    switch (style) {
        case 0: return "off (1 / smooth)";
        case 1: return "linear";
        case 2: return "ease-out quad";
        case 3: return "ease-in-out sine";
        case 4: return "ease-out cubic";
        case 5: return "smoothstep";
        case 6: return "smootherstep";
        case 7: return "ease-out back";
        case 8: return "exponential";
        case 9: return "ease-out quart";
        case 10: return "ease-in-out quad";
        default: return "linear";
    }
}

// Every curve maps [0,1] -> [0,1] with f(1) = 1, so a full step always closes the remaining gap
// when smooth is 1. They differ only in how much of the gap is taken early or late.
float Aimbot::Ease(int style, float t) const {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (style) {
        case 2: return 1.0f - (1.0f - t) * (1.0f - t);
        case 3: return 0.5f * (1.0f - std::cos(3.14159265f * t));
        case 4: { const float u = 1.0f - t; return 1.0f - u * u * u; }
        case 5: return t * t * (3.0f - 2.0f * t);
        case 6: return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
        case 7: {  // overshoots slightly, clamped back into range so it never passes the target
            const float c = 1.70158f;
            const float u = t - 1.0f;
            return std::clamp(1.0f + (c + 1.0f) * u * u * u + c * u * u, 0.0f, 1.05f);
        }
        case 8: return t >= 1.0f ? 1.0f : 1.0f - std::pow(2.0f, -10.0f * t);
        case 9: { const float u = 1.0f - t; return 1.0f - u * u * u * u; }
        case 10: return t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
        case 1:
        default: return t;
    }
}

void Aimbot::UpdateTracks(const Game& game, double now) {
    if (m_lastTrackUpdate >= 0.0 && now - m_lastTrackUpdate < 0.008) return;
    const double dtWindow = m_lastTrackUpdate < 0.0 ? 0.0 : now - m_lastTrackUpdate;
    m_lastTrackUpdate = now;

    for (const Entity& entity : game.Entities()) {
        if (entity.model == 0) continue;
        Track& track = m_tracks[entity.model];
        if (track.lastTime >= 0.0 && dtWindow > 0.001) {
            const Vec3 delta = entity.rootPosition - track.lastPosition;
            Vec3 velocity{delta.x / static_cast<float>(dtWindow),
                          delta.y / static_cast<float>(dtWindow),
                          delta.z / static_cast<float>(dtWindow)};
            const float speed = Length(velocity);
            if (speed > kMaxPredictedSpeed) velocity = velocity * (kMaxPredictedSpeed / speed);
            // Smoothed so one bad sample does not jerk the aim point.
            track.velocity = track.velocity * 0.6f + velocity * 0.4f;
        } else {
            track.velocity = Vec3{};
        }
        track.lastPosition = entity.rootPosition;
        track.lastTime = now;
    }

    // Drop tracks for models that are no longer tracked, bounded so the map cannot grow forever.
    if (m_tracks.size() > 512) m_tracks.clear();
}

Vec3 Aimbot::PredictPoint(const Vec3& point, uintptr_t model, float percent) const {
    if (percent <= 0.0f) return point;
    const auto it = m_tracks.find(model);
    if (it == m_tracks.end()) return point;
    const Vec3 offset = it->second.velocity * (percent * 0.01f * kPredictionHorizon);
    const Vec3 predicted = point + offset;
    return parts::Finite(predicted) ? predicted : point;
}

void Aimbot::Tick(Game& game, const Config& config, HWND window, bool running) {
    const bool silentMode = config.aimMode == 2;
    // Nothing stays written between ticks: a silent window left open by a lost focus, a dead
    // target or a missing chain is closed here before anything else runs.
    if (!silentMode) SilentDisarm(game, true);
    if (silentMode && m_silentMouseActive && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
        SilentDisarm(game, true);
    }

    if (!running || !config.aimEnabled) {
        g_state = config.aimEnabled ? "waiting for chain" : "disabled";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        SilentDisarm(game, true);
        m_humanizer.Reset();
        return;
    }
    if (!game.Status().viewUsable || !game.Status().resolved) {
        g_state = "waiting for view matrix";
        CameraRelease(game);
        SilentDisarm(game, true);
        m_humanizer.Reset();
        return;
    }
    if (window == nullptr || GetForegroundWindow() != window) {
        g_state = "game not foreground";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        SilentDisarm(game, true);
        m_humanizer.Reset();
        return;
    }
    // Silent aim fires on the fire button, not on the aim key: it has to be armed before the click
    // arrives, so it cannot be gated behind a key the player holds while shooting.
    if (!silentMode && (GetAsyncKeyState(config.aimKey) & 0x8000) == 0) {
        g_state = "key up";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        m_humanizer.Reset();
        return;
    }

    float width = 0.0f;
    float height = 0.0f;
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    if (!ClientSize(window, width, height) || !CursorInClient(window, cursorX, cursorY)) {
        g_state = "no client rect";
        CameraRelease(game);
        SilentDisarm(game, true);
        m_humanizer.Reset();
        return;
    }

    UpdateTracks(game, static_cast<double>(GetTickCount64()) * 0.001);

    const GameStatus& status = game.Status();
    const float fov = std::clamp(config.aimFov, 4.0f, 2000.0f);

    auto project = [&](const Entity& entity, float& px, float& py, Vec3& worldPoint) -> bool {
        worldPoint = parts::PointFor(entity, config.aimTargetPart);
        worldPoint = PredictPoint(worldPoint, entity.model, config.aimPrediction);
        if (!parts::Finite(worldPoint)) return false;
        if (Length(worldPoint - status.cameraPosition) > std::max(config.aimMaxDistance, 1.0f)) return false;
        float sx = 0.0f;
        float sy = 0.0f;
        if (!game.WorldToScreen(worldPoint, width, height, sx, sy)) return false;
        if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
        px = sx;
        py = sy;
        return true;
    };

    // Sticky: keep the previous target while it is still valid, inside the FOV and alive.
    const Entity* best = nullptr;
    Vec3 bestPoint{};
    float bestScreenX = 0.0f;
    float bestScreenY = 0.0f;
    float bestDistance = 0.0f;

    if (config.aimSticky && m_stickyModel != 0) {
        for (const Entity& entity : game.Entities()) {
            if (entity.model != m_stickyModel) continue;
            if (!Usable(game, entity)) break;
            if (config.aimTeamCheck && !TeamAllows(game, entity)) break;
            float px = 0.0f;
            float py = 0.0f;
            Vec3 point{};
            if (!project(entity, px, py, point)) break;
            const float dist = std::hypot(px - cursorX, py - cursorY);
            if (dist > fov) break;
            best = &entity;
            bestPoint = point;
            bestScreenX = px;
            bestScreenY = py;
            bestDistance = dist;
            break;
        }
    }

    if (best == nullptr) {
        for (const Entity& entity : game.Entities()) {
            if (!Usable(game, entity)) continue;
            if (config.aimTeamCheck && !TeamAllows(game, entity)) continue;
            if (config.aimHealthCheck && entity.health < config.aimMinHealth) continue;
            if (m_friends != nullptr && !entity.name.empty() && m_friends->IsFriend(entity.name)) continue;
            float px = 0.0f;
            float py = 0.0f;
            Vec3 point{};
            if (!project(entity, px, py, point)) continue;
            const float dist = std::hypot(px - cursorX, py - cursorY);
            if (dist > fov) continue;
            if (best == nullptr || dist < bestDistance) {
                best = &entity;
                bestPoint = point;
                bestScreenX = px;
                bestScreenY = py;
                bestDistance = dist;
            }
        }
    }

    if (best == nullptr) {
        g_state = "no target in fov";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        SilentDisarm(game, true);
        m_humanizer.Reset();
        return;
    }
    m_stickyModel = config.aimSticky ? best->model : 0;

    // One settle tick on a new target, skipped in instant mode (the first tick already fires) and
    // in silent mode (there is no cursor pull to settle).
    if (!config.aimInstant && !silentMode && m_armedModel != best->model) {
        m_armedModel = best->model;
        m_armedSince = static_cast<double>(GetTickCount64()) * 0.001;
        g_state = "locking on";
        CameraRelease(game);
        m_humanizer.Reset();
        return;
    }

    // aim_hit_chance belongs to silent aim only, and it is rolled per click inside the writer
    // thread so a 50 % setting means half the shots are aimed and the rest leave the barrel where
    // the player pointed it. The mouse and camera modes never roll it.
    if (config.aimMode == 2) {
        // Silent aim leaves the camera and the visible crosshair alone. Each method below is a
        // different place the shot is taken from, and a method whose target is not proven on this
        // build refuses out loud instead of writing into a guessed field.
        CameraRelease(game);
        const int method = std::clamp(config.silentMethod, 0, kSilentMethodCount - 1);
        const bool mousePathMissing = game.MouseServiceAddress() == 0;

        if (method == kSilentForcedMagicBullet) {
            // The reference client's fourth method forces the tool's MagicBullet CFrame - the value
            // a projectile weapon copies its shot from. This build exposes no verified location
            // for it, so the method is selectable but inert, and the state line says why.
            SilentDisarm(game, true);
            g_state = "silent: magic bullet not resolved";
            m_silentNote =
                "Forced Magic-Bullet needs the tool's MagicBullet CFrame, which this build has no "
                "verified location for; nothing is written. Select Experimental to redirect.";
            return;
        }

        if (method == kSilentRedirection) {
            // Redirection turns the view for the duration of the click instead of moving the point
            // the shot is taken from. Click-triggered and visibly not silent, which is why it is a
            // separate method instead of a fallback.
            SilentDisarm(game, true);
            const bool lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const bool click = lmb && !m_lmbWasDown;
            m_lmbWasDown = lmb;
            if (!click) {
                g_state = lmb ? "silent: redirection held" : "silent: redirection ready";
                return;
            }
            if (!RollChancePercent(config.aimHitChance)) {
                g_state = "silent: chance miss";
                return;
            }
            if (!SilentCameraShot(game, bestPoint)) return;
            m_silentWindows.fetch_add(1, std::memory_order_relaxed);
            static char flashBuffer[128];
            std::snprintf(flashBuffer, sizeof(flashBuffer), "redirected shot %s (%.0f px)",
                          best->name.c_str(), bestDistance);
            g_state = flashBuffer;
            return;
        }

        m_lmbWasDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (mousePathMissing) {
            // Both mouse-position methods read and write MouseService. Without it there is nothing
            // to pin, and quietly switching to the visible redirection would contradict the method
            // the user picked, so the refusal is reported instead.
            SilentDisarm(game, true);
            g_state = "silent: MouseService not resolved";
            m_silentNote =
                "MouseService is not in the DataModel child list yet; the mouse-position methods "
                "write nothing until it resolves. Redirection does not need it.";
            return;
        }
        if (!game.CanWrite()) {
            SilentDisarm(game, true);
            g_state = "silent: no write access";
            return;
        }
        if (config.silentRequireKey && (GetAsyncKeyState(config.aimKey) & 0x8000) == 0) {
            SilentDisarm(game, true);
            g_state = "silent: hold the aim key";
            return;
        }
        m_silentReal[0] = cursorX;
        m_silentReal[1] = cursorY;
        // Experimental is the only method allowed to scan for MousePosition. Legacy writes the
        // dumped offset or nothing, which is what "legacy" means when the reference tool's field
        // layout differs from this client's.
        if (!SilentArm(game, width, height, cursorX, cursorY, bestPoint, config.aimHitChance,
                       method == kSilentExperimental))
            return;
        static char silentBuffer[128];
        const int clickResult = m_silentClickResult.load(std::memory_order_relaxed);
        const char* verdict = clickResult < 0 ? ", no click yet"
                              : clickResult == 0 ? ", last click left alone (chance)"
                                                 : "";
        std::snprintf(silentBuffer, sizeof(silentBuffer), "silent %s pinning %s (%.0f px)%s",
                      method == kSilentExperimental ? "experimental" : "legacy",
                      best->name.c_str(), bestDistance, verdict);
        g_state = silentBuffer;
        return;
    }

    if (config.aimMode == 1) {
        if (CameraStep(game, config, bestPoint, status.cameraPosition)) {
            static char cameraBuffer[96];
            std::snprintf(cameraBuffer, sizeof(cameraBuffer), "camera aim %s (%.0f px)",
                          best->name.c_str(), bestDistance);
            g_state = cameraBuffer;
        }
        return;
    }
    CameraRelease(game);

    // ---- mouse mode ----------------------------------------------------------
    //
    // Two paths share the same target:
    //   * humanizer: a planned path (curve, minimum-jerk timing, tremor, overshoot, reaction
    //     delay) advanced every tick, so the cursor travels like a hand instead of jumping.
    //   * direct: the single eased step, kept for Instant and for users who want no path shaping.
    //
    // Windows clips relative motion at the client edge and the camera stops turning there, so both
    // paths recentre the cursor first when it is close to an edge and the target is not. The
    // target's screen point is world-derived, so it survives the jump.
    const double now = static_cast<double>(GetTickCount64()) * 0.001;

    if (!config.aimInstant && config.aimHumanizer) {
        if (config.aimEdgeRelayout && config.aimMode == 0) {
            constexpr float kEdgeMargin = 12.0f;
            const bool cursorAtEdge = cursorX < kEdgeMargin || cursorY < kEdgeMargin ||
                                      cursorX > width - kEdgeMargin || cursorY > height - kEdgeMargin;
            if (cursorAtEdge && std::hypot(bestScreenX - cursorX, bestScreenY - cursorY) > 30.0f) {
                POINT center{};
                center.x = static_cast<LONG>(width * 0.5f);
                center.y = static_cast<LONG>(height * 0.5f);
                if (ClientToScreen(window, &center) && SetCursorPos(center.x, center.y)) {
                    cursorX = static_cast<float>(width) * 0.5f;
                    cursorY = static_cast<float>(height) * 0.5f;
                }
            }
        }

        Humanizer::Settings settings;
        settings.enabled = true;
        settings.style = std::clamp(config.aimHmnStyle, 0, 3);
        settings.curve = std::clamp(config.aimHmnCurve, 0.0f, 1.0f);
        settings.tremor = std::clamp(config.aimHmnTremor, 0.0f, 12.0f);
        settings.overshoot = std::clamp(config.aimHmnOvershoot, 0.0f, 80.0f);
        settings.reactionMs = std::clamp(config.aimHmnReaction, 0.0f, 500.0f);
        settings.variance = std::clamp(config.aimHmnVariance, 0.0f, 1.0f);
        settings.maxSpeed = std::clamp(config.aimHmnMaxSpeed, 100.0f, 8000.0f);
        settings.durationScale = std::clamp(config.aimHmnDuration, 0.25f, 3.0f);

        int stepX = 0;
        int stepY = 0;
        if (m_humanizer.Step(now, bestScreenX, bestScreenY, cursorX, cursorY, settings, stepX,
                             stepY)) {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dx = stepX;
            input.mi.dy = stepY;
            input.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &input, sizeof(INPUT));
        }

        static char humanBuffer[128];
        std::snprintf(humanBuffer, sizeof(humanBuffer), "%s %s (%.0f px)",
                      Humanizer::StyleName(settings.style), best->name.c_str(), bestDistance);
        g_state = humanBuffer;
        return;
    }
    m_humanizer.Reset();

    float originX = cursorX;
    float originY = cursorY;
    if (config.aimEdgeRelayout) {
        constexpr float kEdgeMargin = 12.0f;
        const bool atEdge = bestScreenX < kEdgeMargin || bestScreenY < kEdgeMargin ||
                            bestScreenX > width - kEdgeMargin || bestScreenY > height - kEdgeMargin;
        if (atEdge) {
            POINT center{};
            center.x = static_cast<LONG>(width * 0.5f);
            center.y = static_cast<LONG>(height * 0.5f);
            if (ClientToScreen(window, &center) && SetCursorPos(center.x, center.y)) {
                originX = static_cast<float>(width) * 0.5f;
                originY = static_cast<float>(height) * 0.5f;
            }
        }
    }

    const float deltaX = bestScreenX - originX;
    const float deltaY = bestScreenY - originY;
    if (std::fabs(deltaX) < 0.5f && std::fabs(deltaY) < 0.5f) {
        g_state = "on target";
        return;
    }

    // Instant means the whole remaining offset is sent this tick; smoothing and easing are ignored.
    const float smooth = std::clamp(config.aimSmooth, 1.0f, 40.0f);
    const float fraction = config.aimInstant
                               ? 1.0f
                               : std::clamp(Ease(std::clamp(config.aimEaseStyle, 0, 10), 1.0f / smooth),
                                            0.0f, 1.0f);
    float stepX = deltaX * fraction;
    float stepY = deltaY * fraction;

    const float humanize = std::clamp(config.aimHumanize, 0.0f, 50.0f);
    if (humanize > 0.0f) {
        static std::mt19937 rng{0x5eed1234};
        std::uniform_real_distribution<float> jitter(-humanize, humanize);
        stepX += jitter(rng);
        stepY += jitter(rng);
    }

    // Cap one step so a large flick cannot teleport the cursor across the screen. Instant mode is
    // meant to land in one tick, so the cap is replaced by the edge-safe travel when relayout ran.
    const float stepLength = std::hypot(stepX, stepY);
    const float maxStep = config.aimInstant
                              ? (config.aimEdgeRelayout ? std::max(std::min(width, height) * 0.5f - 12.0f, 1.0f)
                                                        : 4000.0f)
                              : 90.0f;
    if (stepLength > maxStep) {
        const float scale = maxStep / stepLength;
        stepX *= scale;
        stepY *= scale;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(std::lround(stepX));
    input.mi.dy = static_cast<LONG>(std::lround(stepY));
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    if (input.mi.dx == 0 && input.mi.dy == 0) {
        g_state = "on target";
        return;
    }
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        g_state = "SendInput rejected";
        return;
    }

    static char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "engaging %s (%.0f px)", best->name.c_str(), bestDistance);
    g_state = buffer;
    (void)bestPoint;
}

// ---- camera (memory) aim ---------------------------------------------------

Aimbot::~Aimbot() {
    m_cameraRun.store(false);
    if (m_cameraThread.joinable()) m_cameraThread.join();
    m_silentRun.store(false);
    if (m_silentThread.joinable()) m_silentThread.join();
}

void Aimbot::Shutdown(Game& game) {
    SilentDisarm(game, true);
    CameraRelease(game);
}

void Aimbot::SilentWriterLoop() {
    // MousePosition is rewritten by the client from real input on every frame it processes, so a
    // single write per UI tick is not enough: this loop re-pins the aimed pair at ~1 kHz while a
    // target is held. Running at this rate also lets the per-click hit chance be decided here, at
    // about one millisecond after the button edge, instead of up to one UI frame later.
    //
    // The loop stops pinning the moment the service object changes, so a respawn or place change
    // cannot leave it writing into a freed MouseService.
    //
    // Two guards keep this from becoming a blind hammer (the write journal showed it was issuing
    // hundreds of 8-byte writes per second while the field never changed):
    //   * the write is paced to one per ~8 ms rather than the kernel's 1 ms Sleep floor;
    //   * every ~250 ms the field is read back. In a live MousePosition the client rewrites it from
    //     real input, so the value we wrote will not still be there. If it is still exactly ours
    //     for a whole second of continuous pinning, the field is not driven by the client on this
    //     build and pinning it aims nothing, so the loop disarms instead of writing into it.
    bool suppressed = false;
    bool wasDown = false;
    float lastWritten[2]{0.0f, 0.0f};
    bool haveWritten = false;
    bool clientTouchesField = false;
    ULONGLONG pinStart = 0;
    ULONGLONG lastProbe = 0;
    while (m_silentRun.load(std::memory_order_relaxed)) {
        uintptr_t address = 0;
        float value[2]{};
        float restore[2]{};
        int chance = 100;
        bool active = false;
        {
            std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
            active = m_silentWrite.active;
            address = m_silentWrite.address;
            value[0] = m_silentWrite.value[0];
            value[1] = m_silentWrite.value[1];
            restore[0] = m_silentWrite.restore[0];
            restore[1] = m_silentWrite.restore[1];
            chance = m_silentWrite.chance;
        }
        if (!active || address == 0 || m_silentGame == nullptr) {
            suppressed = false;
            wasDown = false;
            // Reset the liveness window so a new arm starts its own one-second observation.
            pinStart = 0;
            lastProbe = 0;
            haveWritten = false;
            clientTouchesField = false;
            Sleep(1);
            continue;
        }
        const uintptr_t service = m_silentGame->MouseServiceAddress();
        const uintptr_t offset = m_silentOffset.load(std::memory_order_relaxed);
        if (service == 0 || offset == 0 || address != service + offset) {
            std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
            m_silentWrite.active = false;
            Sleep(1);
            continue;
        }

        const ULONGLONG nowTick = GetTickCount64();
        if (pinStart == 0) pinStart = nowTick;

        // Readback probe: does the client overwrite what we write?
        if (nowTick - lastProbe >= 250) {
            lastProbe = nowTick;
            if (haveWritten) {
                float back[2]{};
                if (m_silentGame->ReadBytes(address, back, sizeof(back))) {
                    const float dx = back[0] - lastWritten[0];
                    const float dy = back[1] - lastWritten[1];
                    if (std::fabs(dx) > 1.0f || std::fabs(dy) > 1.0f) clientTouchesField = true;
                }
            }
            if (!clientTouchesField && nowTick - pinStart > 1000) {
                // One full second of pinning and the field still holds exactly our bytes: it is not
                // the live mouse position here. Stop instead of writing into an unrelated field.
                m_silentGame->WriteTagged(Game::WriteTag::Silent, address, restore, sizeof(restore));
                {
                    std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
                    m_silentWrite.active = false;
                }
                m_silentFieldDead.store(true, std::memory_order_relaxed);
                Sleep(1);
                continue;
            }
        }

        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (down && !wasDown) {
            const bool pass = RollChancePercent(chance);
            m_silentClickResult.store(pass ? 1 : 0, std::memory_order_relaxed);
            if (pass) m_silentWindows.fetch_add(1, std::memory_order_relaxed);
            suppressed = !pass;
            // A missed roll has to leave the shot where the player pointed it: the real position
            // goes back before the client reads the field for this click.
            if (suppressed)
                m_silentGame->WriteTagged(Game::WriteTag::Silent, address, restore, sizeof(restore));
        }
        if (!down && wasDown) suppressed = false;
        wasDown = down;

        if (!suppressed) {
            // Skip the write when the field already holds our pair. The client rewrites it from
            // real input on every frame it processes, so a value still in place means nothing has
            // overwritten it since the last pass and writing it again changes nothing. This is
            // what keeps a held target from turning into a blind 125 Hz hammer.
            float back[2]{};
            const bool already = m_silentGame->ReadBytes(address, back, sizeof(back)) &&
                                 std::fabs(back[0] - value[0]) < 0.01f &&
                                 std::fabs(back[1] - value[1]) < 0.01f;
            if (!already) {
                m_silentGame->WriteTagged(Game::WriteTag::Silent, address, value, sizeof(value));
                lastWritten[0] = value[0];
                lastWritten[1] = value[1];
                haveWritten = true;
            }
        }
        // A suppressed click is not re-pinned: the failed roll already put the remembered position
        // back at the button edge, and continuing to write it here would freeze the field for the
        // whole click, so a normal flick during that shot would be ignored by the client.
        //
        // Pacer: the field only has to be correct in the frame the client samples it for the shot,
        // which is while the fire button is down, so that window gets 2 ms (500 Hz). Between
        // clicks 16 ms is plenty and drops the write rate to about 60/s.
        Sleep(down ? 2 : 16);
    }
}

void Aimbot::CameraWriterLoop() {
    // The engine's camera script runs at frame rate, so the aimed block has to be re-asserted
    // faster than one write per UI tick. It previously ran as a Sleep(0) spin, i.e. thousands of
    // 48-byte cross-process writes per second, each one able to land in the middle of the render
    // thread's read of the same CFrame. Torn floats in a view basis are exactly what turns into a
    // NaN projection or a renderer fault, so the loop now writes only when the frame actually
    // changed, with a 5 ms (200 Hz) heartbeat while it has not. The lock is held for the 48-byte
    // copy only, never around the syscall.
    float last[12]{};
    bool haveLast = false;
    ULONGLONG lastWrite = 0;
    while (m_cameraRun.load(std::memory_order_relaxed)) {
        uintptr_t address = 0;
        float frame[12]{};
        {
            std::lock_guard<std::mutex> lock(m_cameraWrite.mutex);
            if (m_cameraWrite.active) {
                address = m_cameraWrite.address;
                std::memcpy(frame, m_cameraWrite.frame, sizeof(frame));
            }
        }
        if (address == 0 || m_cameraGame == nullptr) {
            haveLast = false;
            Sleep(1);
            continue;
        }
        const bool same = haveLast && std::memcmp(last, frame, sizeof(frame)) == 0;
        const ULONGLONG nowTick = GetTickCount64();
        if (same && nowTick - lastWrite < 5) {
            Sleep(1);
            continue;
        }
        if (m_cameraGame->WriteTagged(Game::WriteTag::Camera,
                                      address + RbxOffsets::CameraRotation, frame, sizeof(frame))) {
            std::memcpy(last, frame, sizeof(last));
            haveLast = true;
            lastWrite = nowTick;
        } else {
            // The gate refused it (camera object changed); try again next pass.
            haveLast = false;
        }
        Sleep(1);
    }
}

bool Aimbot::CameraStep(Game& game, const Config& config, const Vec3& point, const Vec3& fallbackOrigin) {
    const GameStatus& status = game.Status();
    if (status.camera == 0 || !game.CanWrite()) {
        g_state = "camera aim: no write access";
        return false;
    }
    if (!parts::Finite(point)) {
        g_state = "camera aim: bad target point";
        return false;
    }

    const uintptr_t address = status.camera;
    const uintptr_t cframe = address + RbxOffsets::CameraRotation;

    // A different camera object (respawn into a new place) ends the old session first, before any
    // value saved for it is applied to the new object.
    if (m_cameraSession.open && m_cameraSession.address != address) CameraRelease(game);

    float live[12]{};
    if (!game.ReadBytes(cframe, live, sizeof(live))) {
        g_state = "camera aim: CFrame unreadable";
        return false;
    }

    if (!m_cameraSession.open) {
        // Validate before the first write so a stale table shows up as a rejected value instead of
        // a corrupted camera object.
        unsigned char type = 0;
        if (!game.Read(address + RbxOffsets::CameraType, type) || type > 8) {
            g_state = "camera aim: unexpected CameraType";
            return false;
        }
        uint64_t subject = 0;
        if (!game.Read(address + RbxOffsets::CameraSubject, subject)) {
            g_state = "camera aim: CameraSubject unreadable";
            return false;
        }
        if (subject != 0 && (subject < 0x10000ull || subject > 0x7FFFFFFFFFFFull || (subject & 0xF) != 0)) {
            g_state = "camera aim: CameraSubject implausible";
            return false;
        }

        m_cameraSession = {};
        m_cameraSession.address = address;
        m_cameraSession.typeKnown = true;
        m_cameraSession.type = type;
        m_cameraSession.subjectKnown = true;
        m_cameraSession.subject = subject;
        // The 12 floats at CameraRotation are the whole CFrame: 9 rotation + translation.
        m_cameraSession.frameKnown = true;
        std::memcpy(m_cameraSession.frame, live, sizeof(live));

        Vec3 origin{live[9], live[10], live[11]};
        if (!parts::Finite(origin) || Length(origin - status.cameraPosition) > 20.0f) {
            origin = fallbackOrigin;  // the CFrame copy was not written this frame
        }
        if (!parts::Finite(origin)) {
            g_state = "camera aim: no camera position";
            return false;
        }
        m_cameraSession.origin = origin;

        // Detach the script camera: with CameraType=6 and no subject nothing rewrites the CFrame.
        const unsigned char scriptable = 6;
        if (!game.WriteTagged(Game::WriteTag::Camera, address + RbxOffsets::CameraType, &scriptable,
                              1)) {
            g_state = "camera aim: CameraType write failed";
            m_cameraSession = {};
            return false;
        }
        const uint64_t noSubject = 0;
        if (!game.WriteTagged(Game::WriteTag::Camera, address + RbxOffsets::CameraSubject,
                              &noSubject, sizeof(noSubject))) {
            game.WriteTagged(Game::WriteTag::Camera, address + RbxOffsets::CameraType, &type, 1);  // roll back the one step that took
            m_cameraSession = {};
            g_state = "camera aim: CameraSubject write failed";
            return false;
        }

        // Start the eased view from where the camera looks right now.
        Vec3 back{live[2], live[5], live[8]};
        if (!Normalize(back)) {
            back = Vec3{0.0f, 0.0f, 1.0f};
        }
        m_cameraSession.look = back * -1.0f;
        Normalize(m_cameraSession.look);
        m_cameraSession.lookValid = true;
        m_cameraSession.open = true;

        m_cameraGame = &game;
        m_cameraRun.store(true);
        m_cameraThread = std::thread(&Aimbot::CameraWriterLoop, this);
    }

    // Keep the eye on the player. The session origin was captured once, when the camera was
    // detached; leaving it there freezes the view in place while the character walks away, which
    // is exactly the "camera aim glitches out" symptom. The engine's camera sits at the head, so
    // the local character's head point is the origin to hold for the whole session.
    for (const Entity& entity : game.Entities()) {
        if (!entity.isLocal) continue;
        const Vec3 head = parts::PointFor(entity, 0);
        if (parts::Finite(head)) m_cameraSession.origin = head;
        break;
    }

    Vec3 target = point - m_cameraSession.origin;
    if (!Normalize(target)) {
        // The camera was already detached above; put it back rather than leave it scriptable.
        CameraRelease(game);
        g_state = "camera aim: target at camera origin";
        return false;
    }

    // Smoothing advances the virtual look direction once per tick, exactly like the mouse step, so
    // the same value means "same speed" in both modes. Instant writes the target direction for
    // this tick, and the writer thread puts it in memory immediately.
    const float smooth = std::clamp(config.aimSmooth, 1.0f, 40.0f);
    const float fraction = config.aimInstant
                               ? 1.0f
                               : std::clamp(Ease(std::clamp(config.aimEaseStyle, 0, 10), 1.0f / smooth),
                                            0.0f, 1.0f);
    Vec3 look = m_cameraSession.look;
    if (!m_cameraSession.lookValid) {
        look = target;
    } else {
        look = look * (1.0f - fraction) + target * fraction;
        if (!Normalize(look)) look = target;
    }
    m_cameraSession.look = look;
    m_cameraSession.lookValid = true;

    // CFrame layout, read back from the live client: the nine floats are row-major and their
    // COLUMNS are right/up/back, so look = -(m[2], m[5], m[8]) and right = (m[0], m[3], m[6]).
    const Vec3 back = look * -1.0f;
    Vec3 right = Cross(Vec3{0.0f, 1.0f, 0.0f}, back);
    if (!Normalize(right)) {
        // Straight up or straight down: keep the axis the camera already has.
        right = Vec3{live[0], live[3], live[6]};
        if (!Normalize(right)) {
            CameraRelease(game);
            g_state = "camera aim: degenerate basis";
            return false;
        }
    }
    Vec3 up = Cross(back, right);
    if (!Normalize(up)) {
        CameraRelease(game);
        g_state = "camera aim: degenerate basis";
        return false;
    }

    float frame[12] = {
        right.x, up.x,    back.x,
        right.y, up.y,    back.y,
        right.z, up.z,    back.z,
        m_cameraSession.origin.x, m_cameraSession.origin.y, m_cameraSession.origin.z,
    };

    {
        std::lock_guard<std::mutex> lock(m_cameraWrite.mutex);
        std::memcpy(m_cameraWrite.frame, frame, sizeof(frame));
        m_cameraWrite.address = address;
        m_cameraWrite.active = true;
    }
    // Instant mode is not allowed to wait for the writer thread's next pass, so the same frame is
    // written here as well. Both writes hold the same values, so an interleaving is harmless.
    if (config.aimInstant) {
        game.WriteTagged(Game::WriteTag::Camera, address + RbxOffsets::CameraRotation, frame,
                         sizeof(frame));
    }
    return true;
}

bool Aimbot::RollChancePercent(int chance) {
    chance = std::clamp(chance, 1, 100);
    if (chance >= 100) return true;
    static std::mt19937 rng{0x9e3779b9u ^ static_cast<unsigned>(GetTickCount64() & 0xFFFFFFFFull)};
    std::uniform_int_distribution<int> roll(1, 100);
    return roll(rng) <= chance;
}

// ---- silent aim -----------------------------------------------------------------------------
//
// One rule for both paths: the view the player sees must not change.
//
//   method 0 (default) - MouseService.MousePosition. That is the point the client folds into
//   Mouse.Hit and into the viewport ray a tool fires along, so pointing it at the target redirects
//   the shot while the camera, its CFrame and CameraSubject are never written. The view does not
//   move at all; only other players' shots land where you were not looking.
//
//   method 1 - camera CFrame, kept as a fallback for clients where MouseService does not resolve.
//   The aimed basis is written into the CFrame and the script camera is detached for one hold, so
//   the shot is aimed but the view does visibly turn for those milliseconds.
//
// Both keep the saved bytes and put them back: on release, on focus loss, on a respawn (the
// address is revalidated before the restore) and on shutdown. Nothing stays written between ticks.

bool Aimbot::SilentArm(Game& game, float width, float height, float cursorX, float cursorY,
                       const Vec3& point, int chance, bool allowScan) {
    const uintptr_t service = game.MouseServiceAddress();
    if (service == 0) {
        g_state = "silent: MouseService not resolved";
        m_silentNote = "MouseService not found in the DataModel child list";
        return false;
    }

    float screenX = 0.0f;
    float screenY = 0.0f;
    if (!game.WorldToScreen(point, width, height, screenX, screenY)) {
        g_state = "silent: target off screen";
        m_silentNote = "target behind the camera (use the camera method for these)";
        return false;
    }
    if (!(screenX >= 0.0f && screenY >= 0.0f && screenX <= width && screenY <= height)) {
        g_state = "silent: target outside client";
        m_silentNote = "target projects outside the viewport; MousePosition cannot hold it";
        return false;
    }

    // Resolve which field in the service holds the cursor. The dumped offset is tried first; when
    // it does not hold the cursor the object is scanned for the pair that does. Nothing is written
    // until a field has been shown to hold the cursor, because (0, 0) passes every plausibility
    // check and writing screen points into an unrelated field is the most likely way to corrupt
    // the service.
    // The resolved offset belongs to one service object AND one method: switching between Legacy
    // and Experimental has to resolve again, because the two permit different findings.
    if (m_silentService != service || m_silentScanAllowed != allowScan) {
        m_silentService = service;
        m_silentScanAllowed = allowScan;
        m_silentOffset.store(0, std::memory_order_relaxed);
        m_silentFieldDead.store(false, std::memory_order_relaxed);
        m_silentMismatchAt = -1.0;
    }
    uintptr_t offset = m_silentOffset.load(std::memory_order_relaxed);
    if (offset == 0) {
        const double nowSeconds = static_cast<double>(GetTickCount64()) * 0.001;
        if (m_silentMismatchAt >= 0.0 && nowSeconds - m_silentMismatchAt < 2.0) {
            g_state = "silent: no field holds the cursor";
            return false;
        }
        uintptr_t resolved = RbxOffsets::MouseServiceMousePosition;
        float probe[2]{0.0f, 0.0f};
        const bool dumpedHoldsCursor = game.ReadBytes(service + resolved, probe, sizeof(probe)) &&
                                       TracksCursor(probe, cursorX, cursorY);
        if (!dumpedHoldsCursor && !allowScan) {
            // Legacy: the dumped offset is the only field it may write. If the cursor is not there,
            // the build moved the field and this method cannot aim - say so instead of scanning.
            m_silentMismatchAt = nowSeconds;
            g_state = "silent: legacy field is not the cursor";
            static char legacyNote[256];
            std::snprintf(legacyNote, sizeof(legacyNote),
                          "Legacy writes only MouseService+0x%llX, which holds %.0f, %.0f while the "
                          "cursor is at %.0f, %.0f - nothing was written. Experimental locates the "
                          "field at runtime.",
                          static_cast<unsigned long long>(RbxOffsets::MouseServiceMousePosition),
                          static_cast<double>(probe[0]), static_cast<double>(probe[1]),
                          static_cast<double>(cursorX), static_cast<double>(cursorY));
            m_silentNote = legacyNote;
            return false;
        }
        if (!dumpedHoldsCursor) {
            uintptr_t found = 0;
            if (FindCursorField(game, service, cursorX, cursorY, found)) {
                resolved = found;
                static char foundNote[192];
                std::snprintf(foundNote, sizeof(foundNote),
                              "MousePosition resolved by scan at +0x%llX (dumped +0x%llX holds "
                              "%.0f, %.0f, not the cursor)",
                              static_cast<unsigned long long>(found),
                              static_cast<unsigned long long>(RbxOffsets::MouseServiceMousePosition),
                              static_cast<double>(probe[0]), static_cast<double>(probe[1]));
                m_silentNote = foundNote;
            } else {
                m_silentMismatchAt = nowSeconds;
                g_state = "silent: no field holds the cursor";
                static char mismatchNote[224];
                std::snprintf(mismatchNote, sizeof(mismatchNote),
                              "no Vector2 in MouseService matches the cursor at %.0f, %.0f "
                              "(dumped +0x%llX holds %.0f, %.0f) - nothing was written",
                              static_cast<double>(cursorX), static_cast<double>(cursorY),
                              static_cast<unsigned long long>(RbxOffsets::MouseServiceMousePosition),
                              static_cast<double>(probe[0]), static_cast<double>(probe[1]));
                m_silentNote = mismatchNote;
                return false;
            }
        }
        offset = resolved;
        m_silentOffset.store(offset, std::memory_order_relaxed);
    }
    const uintptr_t address = service + offset;
    // A new MouseService object is a fresh chance for the field to be live: clear the verdict the
    // writer thread reached for the previous one.
    if (m_silentMouseAddress != 0 && m_silentMouseAddress != address)
        m_silentFieldDead.store(false, std::memory_order_relaxed);
    // Once the writer thread has established that the field is not driven by the client, do not
    // re-arm it every tick: report it once and stay off this field until the service object changes.
    if (m_silentFieldDead.load(std::memory_order_relaxed)) {
        if (m_silentMouseActive) SilentDisarm(game, true);
        g_state = "silent: MousePosition not live on this build";
        m_silentNote =
            "the resolved MousePosition field never changes under pinning; the client does not "
            "drive it here";
        return false;
    }
    if (!m_silentMouseActive || m_silentMouseAddress != address) {
        if (m_silentMouseActive) SilentDisarm(game, true);
        float saved[2]{};
        if (!game.ReadBytes(address, saved, sizeof(saved))) {
            g_state = "silent: MousePosition unreadable";
            m_silentNote = "MousePosition unreadable";
            return false;
        }
        // A viewport-sized pair is what this field must hold. Anything else means the offset does
        // not describe MousePosition on this build, and writing there could corrupt the service.
        if (!std::isfinite(saved[0]) || !std::isfinite(saved[1]) || saved[0] < -4096.0f ||
            saved[1] < -4096.0f || saved[0] > 32768.0f || saved[1] > 32768.0f) {
            g_state = "silent: MousePosition implausible";
            m_silentNote = "the resolved field does not hold a Vector2 on this build";
            return false;
        }

        m_silentMouseSaved[0] = saved[0];
        m_silentMouseSaved[1] = saved[1];
        m_silentMouseAddress = address;
        m_silentMouseActive = true;
        static char savedNote[128];
        std::snprintf(savedNote, sizeof(savedNote), "pinning MouseService+0x%llX (was %.0f, %.0f)",
                      static_cast<unsigned long long>(offset),
                      static_cast<double>(saved[0]), static_cast<double>(saved[1]));
        m_silentNote = savedNote;
    }

    const float value[2] = {screenX, screenY};
    if (!game.WriteTagged(Game::WriteTag::Silent, address, value, sizeof(value))) {
        SilentDisarm(game, true);
        g_state = "silent: MousePosition write failed";
        m_silentNote = "write to MouseService failed";
        return false;
    }

    // Publish to the writer thread only after the direct write worked, so a client that rejects
    // the page never gets a loop hammering it. The chance is stored here, next to the value it
    // applies to, so a config change mid-hold cannot desynchronise the two.
    {
        std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
        m_silentWrite.address = address;
        m_silentWrite.value[0] = screenX;
        m_silentWrite.value[1] = screenY;
        m_silentWrite.restore[0] = m_silentReal[0];
        m_silentWrite.restore[1] = m_silentReal[1];
        m_silentWrite.chance = std::clamp(chance, 1, 100);
        m_silentWrite.active = true;
    }
    if (!m_silentRun.load(std::memory_order_relaxed)) {
        m_silentGame = &game;
        m_silentRun.store(true, std::memory_order_relaxed);
        if (!m_silentThread.joinable()) m_silentThread = std::thread(&Aimbot::SilentWriterLoop, this);
    }
    return true;
}

void Aimbot::SilentDisarm(Game& game, bool writeBack) {
    if (!m_silentMouseActive) return;
    m_silentMouseActive = false;
    const uintptr_t address = m_silentMouseAddress;
    m_silentMouseAddress = 0;
    // Stop the writer before the restore write, or it can put the aimed pair back after this one.
    {
        std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
        m_silentWrite.active = false;
        m_silentWrite.address = 0;
    }
    if (!writeBack) {
        m_silentNote = "released (left as written)";
        return;
    }
    // The service is looked up again: after a respawn or a place change the client owns a
    // different object, and the saved pair must not be written into the old one.
    const uintptr_t service = game.MouseServiceAddress();
    if (address == 0 || service == 0 || !game.CanWrite()) {
        m_silentNote = "released, restore skipped (no write access)";
        return;
    }
    // The offset is the one the pin was resolved against, which is not necessarily the dumped one
    // (see SilentArm). Comparing against the dumped offset here skipped the restore on a build
    // where the scan found the field, leaving the cursor pinned after the aim was released.
    const uintptr_t offset = m_silentOffset.load(std::memory_order_relaxed);
    if (offset == 0 || address != service + offset) {
        m_silentNote = "released, restore skipped (service changed)";
        return;
    }
    const float restore[2] = {
        std::isfinite(m_silentReal[0]) ? m_silentReal[0] : m_silentMouseSaved[0],
        std::isfinite(m_silentReal[1]) ? m_silentReal[1] : m_silentMouseSaved[1],
    };
    if (!game.WriteTagged(Game::WriteTag::Silent, address, restore, sizeof(restore))) {
        m_silentNote = "released, restore write failed";
        return;
    }
    m_silentNote = "released, position restored";
}

bool Aimbot::SilentCameraShot(Game& game, const Vec3& point) {
    const GameStatus& status = game.Status();
    if (status.camera == 0 || !game.CanWrite()) {
        g_state = "silent: no write access";
        return false;
    }
    if (!parts::Finite(point)) {
        g_state = "silent: bad target point";
        return false;
    }

    const uintptr_t address = status.camera;
    const uintptr_t cframe = address + RbxOffsets::CameraRotation;

    unsigned char type = 0;
    if (!game.Read(address + RbxOffsets::CameraType, type) || type > 8) {
        g_state = "silent: unexpected CameraType";
        return false;
    }
    uint64_t subject = 0;
    if (!game.Read(address + RbxOffsets::CameraSubject, subject)) {
        g_state = "silent: CameraSubject unreadable";
        return false;
    }
    float saved[12]{};
    if (!game.ReadBytes(cframe, saved, sizeof(saved))) {
        g_state = "silent: CFrame unreadable";
        return false;
    }

    Vec3 origin{saved[9], saved[10], saved[11]};
    if (!parts::Finite(origin) || Length(origin - status.cameraPosition) > 20.0f) {
        origin = status.cameraPosition;
    }
    if (!parts::Finite(origin)) {
        g_state = "silent: no camera position";
        return false;
    }

    Vec3 look = point - origin;
    if (!Normalize(look)) {
        g_state = "silent: target at camera origin";
        return false;
    }
    const Vec3 back = look * -1.0f;
    Vec3 right = Cross(Vec3{0.0f, 1.0f, 0.0f}, back);
    if (!Normalize(right)) right = Vec3{saved[0], saved[3], saved[6]};
    if (!Normalize(right)) {
        g_state = "silent: degenerate basis";
        return false;
    }
    Vec3 up = Cross(back, right);
    if (!Normalize(up)) {
        g_state = "silent: degenerate basis";
        return false;
    }

    const float frame[12] = {
        right.x, up.x, back.x,
        right.y, up.y, back.y,
        right.z, up.z, back.z,
        origin.x, origin.y, origin.z,
    };

    // Detach so the camera script cannot overwrite the aimed block before the shot is taken.
    const uint64_t noSubject = 0;
    const unsigned char scriptable = 6;
    if (!game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraType, &scriptable, 1)) {
        g_state = "silent: CameraType write failed";
        return false;
    }
    if (!game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraSubject, &noSubject,
                          sizeof(noSubject))) {
        game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraType, &type, 1);
        g_state = "silent: CameraSubject write failed";
        return false;
    }
    if (!game.WriteTagged(Game::WriteTag::Silent, cframe, frame, sizeof(frame))) {
        game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraSubject, &subject,
                         sizeof(subject));
        game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraType, &type, 1);
        g_state = "silent: CFrame write failed";
        return false;
    }

    // Long enough for the next rendered frame to sample the aimed rotation, short enough that the
    // player never perceives the turn. Tunable: below one frame at 240 Hz the shot can be lost.
    // One rendered frame is enough for the client to sample the aimed basis; 12 ms covers a
    // 60 Hz frame with margin. Below one frame at 240 Hz the shot can be lost.
    Sleep(12);

    // Restore only into the same camera object: after a respawn the old address may be reused.
    // The status snapshot can be up to one refresh old, so the live Workspace.CurrentCamera is
    // read here instead of trusting it.
    uintptr_t currentCamera = 0;
    const bool sameCamera =
        game.Status().workspace != 0 &&
        game.Read(game.Status().workspace + RbxOffsets::WorkspaceCurrentCamera, currentCamera) &&
        currentCamera == address;
    if (!sameCamera) {
        g_state = "silent: camera changed, restore skipped";
        return false;
    }
    game.WriteTagged(Game::WriteTag::Silent, cframe, saved, sizeof(saved));
    game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraSubject, &subject,
                     sizeof(subject));
    game.WriteTagged(Game::WriteTag::Silent, address + RbxOffsets::CameraType, &type, 1);
    return true;
}

void Aimbot::CameraRelease(Game& game) {
    CameraSession session;
    {
        std::lock_guard<std::mutex> lock(m_cameraWrite.mutex);
        m_cameraWrite.active = false;
        if (!m_cameraSession.open) return;
        session = m_cameraSession;
        m_cameraSession = {};
    }

    m_cameraRun.store(false);
    if (m_cameraThread.joinable()) m_cameraThread.join();
    m_cameraGame = nullptr;

    // Never write into an address that is no longer the live camera: after a place change the old
    // object may be freed or reused.
    if (session.address == 0 || game.Status().camera != session.address || !game.CanWrite()) return;

    if (session.frameKnown) {
        // The saved frame carries the eye position from when the aim started. Restoring it as-is
        // snaps the view back to where the player stood at that moment; the rotation is what the
        // restore is for, so the translation is replaced with the current head position.
        for (const Entity& entity : game.Entities()) {
            if (!entity.isLocal) continue;
            const Vec3 head = parts::PointFor(entity, 0);
            if (parts::Finite(head)) {
                session.frame[9] = head.x;
                session.frame[10] = head.y;
                session.frame[11] = head.z;
            }
            break;
        }
        game.WriteTagged(Game::WriteTag::Camera, session.address + RbxOffsets::CameraRotation,
                         session.frame, sizeof(session.frame));
    }
    if (session.typeKnown)
        game.WriteTagged(Game::WriteTag::Camera, session.address + RbxOffsets::CameraType,
                         &session.type, 1);
    if (session.subjectKnown) {
        game.WriteTagged(Game::WriteTag::Camera, session.address + RbxOffsets::CameraSubject,
                         &session.subject, sizeof(session.subject));
    }
}
