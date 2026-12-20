#include "aim.hpp"

#include "friends.hpp"
#include "offsets_roblox.hpp"
#include "parts.hpp"
#include "target.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

namespace {

const char* g_state = "idle";

constexpr float kMaxPredictedSpeed = 400.0f;  // studs/s, clamped so a teleport cannot throw the aim
// Same idea for the second-order term: a character that snapped through a teleport must not turn
// its own position jump into a huge acceleration lead.
constexpr float kMaxPredictedAccel = 6000.0f;  // studs/s^2
// Matrix caps its own prediction horizon at 2 s; anything past that is extrapolation, not aim.
constexpr float kMaxPredictionHorizon = 2.0f;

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

// ---- aimed-point encodings ---------------------------------------------------------------
//
// The client reads a shot point from one of two layouts, depending on the field:
//   kValueFloats - two 32-bit floats (MouseService / InputObject MousePosition, a viewport pair).
//   kValuePacked - one 32-bit word, 16-bit x in the low half and 16-bit y in the high half. That is
//                  the layout published for the Camera viewport point (UnknownCheats, "spoof the
//                  position of the crosshair"); the halves are also accepted swapped, because a
//                  build can pack them either way and the caller proves which by identity.
constexpr int kValueFloats = 0;
constexpr int kValuePacked = 1;

std::size_t ValueSize(int kind) { return kind == kValuePacked ? sizeof(uint32_t) : 2 * sizeof(float); }

void EncodeValue(int kind, float x, float y, void* out) {
    if (kind == kValuePacked) {
        const uint16_t low = static_cast<uint16_t>(std::clamp(x, 0.0f, 65535.0f));
        const uint16_t high = static_cast<uint16_t>(std::clamp(y, 0.0f, 65535.0f));
        const uint32_t packed = static_cast<uint32_t>(low) | (static_cast<uint32_t>(high) << 16);
        std::memcpy(out, &packed, sizeof(packed));
    } else {
        const float pair[2] = {x, y};
        std::memcpy(out, pair, sizeof(pair));
    }
}

bool ReadValue(const Game& game, uintptr_t address, int kind, float out[2]) {
    unsigned char raw[8]{};
    if (!game.ReadBytes(address, raw, ValueSize(kind))) return false;
    if (kind == kValuePacked) {
        uint32_t packed = 0;
        std::memcpy(&packed, raw, sizeof(packed));
        out[0] = static_cast<float>(packed & 0xFFFFu);
        out[1] = static_cast<float>((packed >> 16) & 0xFFFFu);
    } else {
        std::memcpy(out, raw, sizeof(float) * 2);
    }
    return std::isfinite(out[0]) && std::isfinite(out[1]);
}

bool WriteValue(const Game& game, uintptr_t address, int kind, const float value[2]) {
    unsigned char raw[8]{};
    EncodeValue(kind, value[0], value[1], raw);
    return game.WriteTagged(Game::WriteTag::Silent, address, raw, ValueSize(kind));
}

bool TeamAllows(const Game& game, const Entity& entity) {
    const GameStatus& status = game.Status();
    if (!status.localTeamKnown || status.localTeam == 0) return true;
    if (!entity.teamKnown || entity.team == 0) return true;
    return entity.team != status.localTeam;
}

// True when any point of the character projects inside the FOV circle around the cursor. The
// reference silent loop keeps a target while any of its body parts is inside the circle, so a
// target whose head left the ring but whose legs are still in it is not dropped. Bones cover every
// part of the character assembly (head, torso, arms, legs, feet/hands on R15); when a character
// has no bones the canonical part points are tried instead.
bool AnyPartInFov(const Game& game, const Entity& entity, float width, float height, float cursorX,
                  float cursorY, float fov) {
    auto inside = [&](const Vec3& point) {
        if (!parts::Finite(point)) return false;
        float sx = 0.0f;
        float sy = 0.0f;
        if (!game.WorldToScreen(point, width, height, sx, sy)) return false;
        if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
        return std::hypot(sx - cursorX, sy - cursorY) <= fov;
    };
    if (!entity.bones.empty()) {
        for (const Bone& bone : entity.bones) {
            if (inside(bone.position)) return true;
        }
        return false;
    }
    for (int index : parts::AllPartIndices()) {
        if (inside(parts::PointFor(entity, index))) return true;
    }
    return false;
}

// Matcha's silent-aim prediction, read out of its own tick (0x1401001a4..0x1401001f9 in the
// 2026-12-15 image). Its predictor loads two fields of the aimed part's primitive: position
// (helper 0x140186c30 -> Primitive+0xD4) and AssemblyLinearVelocity (helper 0x1401883c0 ->
// Primitive+0xE0). With Prediction enabled it adds the velocity divided per axis to the point:
//     point.x += velocity.x / X; point.z += velocity.z / X; point.y += velocity.y / Y
// So the slider is a lead-time divisor, not a percentage: 1.00 adds one second of the part's
// own velocity (studs/s). A divisor of zero or less means "no lead on that axis" rather than a
// division by zero. The velocity is clamped to the same sanity ceiling the tracker uses so a
// teleport snap cannot throw the aim point across the map.
Vec3 SilentDividePrediction(const Vec3& point, const Vec3& velocity, float divX, float divY) {
    if (!(divX > 0.001f) && !(divY > 0.001f)) return point;
    Vec3 v = velocity;
    const float speed = Length(v);
    if (speed > kMaxPredictedSpeed) v = v * (kMaxPredictedSpeed / speed);
    Vec3 out = point;
    if (divX > 0.001f) {
        out.x += v.x / divX;
        out.z += v.z / divX;
    }
    if (divY > 0.001f) out.y += v.y / divY;
    return parts::Finite(out) ? out : point;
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

bool Aimbot::PopSilentHit(SilentHit& out) {
    if (m_silentHits.empty()) return false;
    out = m_silentHits.front();
    m_silentHits.pop_front();
    return true;
}

void Aimbot::ObserveSilentHealth(const Game& game, const Entity& target, const Vec3& point,
                                 double now) {
    if (target.model == 0 || target.humanoid == 0) return;
    // Read the live Humanoid.Health rather than the entity snapshot so a drop shows up on the
    // tick it happens, the way the reference loop reads target.humanoid.read_health() every pass.
    float health = target.health;
    float live = 0.0f;
    if (game.Read(target.humanoid + RbxOffsets::HumanoidHealth, live) && std::isfinite(live) &&
        live >= 0.0f && live <= 100000.0f) {
        health = live;
    }
    if (!std::isfinite(health) || health < 0.0f) return;

    // A new target, or a gap long enough that the old sample is not comparable, starts a fresh
    // baseline instead of reporting the difference as damage.
    if (target.model != m_silentHealthModel || m_silentHealthAt < 0.0 ||
        now - m_silentHealthAt > 0.5) {
        m_silentHealthModel = target.model;
        m_silentHealth = health;
        m_silentHealthAt = now;
        return;
    }

    const float previous = m_silentHealth;
    m_silentHealth = health;
    m_silentHealthAt = now;
    if (!(health < previous)) return;  // heal or respawn just moves the baseline up

    HitEvent event;
    event.name = target.name.empty() ? "?" : target.name;
    event.damage = previous - health;
    event.killed = health <= 0.0f;
    event.model = target.model;
    if (m_silentHits.size() >= 32) m_silentHits.pop_front();
    m_silentHits.push_back(SilentHit{event, game.Status().cameraPosition, point});
}

Vec3 Aimbot::ApplySilentSpread(const Vec3& point, const Vec3& origin, const Config& config, double now) {
    if (!config.silentHitChanceOn) return point;

    // Chance and spread are rolled together, at most once every 100 ms - the throttle Matcha
    // applies (tick delta compared against 0x64 before the roll at 0x1401004a8).
    if (m_spreadRoll.at < 0.0 || now - m_spreadRoll.at >= 0.1) {
        m_spreadRoll.at = now;
        static std::mt19937 rng{0x51e1d3u};
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        // Matcha draws 0..99.99 and deviates the shot when the draw reaches the chance, so the
        // chance is the share of shots that stay exactly on the part.
        // Matcha's draw is `rand() % 10000 / 100.0f`, i.e. a 0..99.99 percentage in hundredths,
        // compared with `setae` against the chance slider: at or above the chance means miss.
        const float roll = static_cast<float>(rng() % 10000u) / 100.0f;
        m_spreadRoll.apply = roll >= std::clamp(config.silentHitChance, 0.0f, 100.0f);
        m_spreadRoll.azimuth = unit(rng) * 6.2831853f;
        const float lo = std::clamp(std::min(config.silentSpreadMin, config.silentSpreadMax), 0.0f, 90.0f);
        const float hi = std::clamp(std::max(config.silentSpreadMin, config.silentSpreadMax), lo, 90.0f);
        m_spreadRoll.magnitude = lo + unit(rng) * (hi - lo);
    }
    if (!m_spreadRoll.apply || m_spreadRoll.magnitude <= 0.01f) return point;

    Vec3 direction = point - origin;
    const float distance = Length(direction);
    if (!(distance > 1e-3f) || !Normalize(direction)) return point;

    // Turn the direction by `magnitude` degrees around an axis perpendicular to it, that axis
    // being picked by the rolled azimuth. A zero radius leaves the point untouched.
    Vec3 right = Cross(Vec3{0.0f, 1.0f, 0.0f}, direction);
    if (!Normalize(right)) {
        right = Cross(Vec3{1.0f, 0.0f, 0.0f}, direction);
        if (!Normalize(right)) return point;
    }
    const Vec3 up = Cross(direction, right);
    const float cosAz = std::cos(m_spreadRoll.azimuth);
    const float sinAz = std::sin(m_spreadRoll.azimuth);
    const Vec3 axis = right * cosAz + up * sinAz;

    const float radians = m_spreadRoll.magnitude * 0.0174532925f;
    const float cosA = std::cos(radians);
    const float sinA = std::sin(radians);
    Vec3 deviate = direction * cosA + axis * sinA;
    if (!Normalize(deviate)) return point;
    return origin + deviate * distance;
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

            // Acceleration is the change between two smoothed velocity samples, the same second
            // difference Matrix's motionHistory derives its acceleration from. It is kept separate
            // from the velocity smoothing so one noisy frame cannot feed back into itself.
            if (track.hasVelocity) {
                const Vec3 change{track.velocity.x - track.prevVelocity.x,
                                  track.velocity.y - track.prevVelocity.y,
                                  track.velocity.z - track.prevVelocity.z};
                Vec3 accel{change.x / static_cast<float>(dtWindow),
                           change.y / static_cast<float>(dtWindow),
                           change.z / static_cast<float>(dtWindow)};
                const float magnitude = Length(accel);
                if (magnitude > kMaxPredictedAccel) accel = accel * (kMaxPredictedAccel / magnitude);
                track.accel = track.accel * 0.5f + accel * 0.5f;
            } else {
                track.accel = Vec3{};
            }
            track.prevVelocity = track.velocity;
            track.hasVelocity = true;
        } else {
            track.velocity = Vec3{};
            track.accel = Vec3{};
            track.hasVelocity = false;
        }
        track.lastPosition = entity.rootPosition;
        track.lastTime = now;
    }

    // Drop tracks for models that are no longer tracked, bounded so the map cannot grow forever.
    if (m_tracks.size() > 512) m_tracks.clear();
}

Vec3 Aimbot::PredictPoint(const Vec3& point, uintptr_t model, float percentXZ, float percentY,
                          float horizon, bool useAccel) const {
    if (percentXZ <= 0.0f && percentY <= 0.0f) return point;
    const auto it = m_tracks.find(model);
    if (it == m_tracks.end()) return point;
    const Track& track = it->second;

    const float seconds = std::clamp(horizon, 0.0f, kMaxPredictionHorizon);
    const Vec3 velocity{track.velocity.x * percentXZ, track.velocity.y * percentY,
                        track.velocity.z * percentXZ};
    Vec3 offset = velocity * (0.01f * seconds);
    if (useAccel) {
        const Vec3 accel{track.accel.x * percentXZ, track.accel.y * percentY,
                         track.accel.z * percentXZ};
        offset = offset + accel * (0.005f * seconds * seconds);  // 0.5 * t^2 * 0.01
    }
    const Vec3 predicted = point + offset;
    return parts::Finite(predicted) ? predicted : point;
}

void Aimbot::Tick(Game& game, const Config& config, HWND window, bool running) {
    const bool silentMode = config.aimMode == 2;
    m_targetScreenValid = false;
    // Nothing stays written between ticks: a silent window left open by a lost focus, a dead
    // target or a missing chain is closed here before anything else runs.
    if (!silentMode) {
        SilentDisarm(game, true);
        ResetSilentHealth();
    }
    // Every method's write is owned by the writer thread, which polls the fire button at ~1 ms:
    // Magic-Bullet's viewport pair is held for as long as a target is kept armed (the client
    // samples it when it builds the shot, not from a cursor event), while the mouse-position
    // methods burst the target's screen point in on the left-button edge and hand the real cursor
    // back when the click window closes, because a value left in that field drags the view.

    // Silent aim is its own feature in the panel: its Enabled toggle sets aimMode 2 and does not
    // touch aimEnabled (the Aimbot card's switch), so either one being armed runs the tick.
    const bool aimArmed = config.aimEnabled || silentMode;
    if (!running || !aimArmed) {
        g_state = aimArmed ? "waiting for chain" : "disabled";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        SilentDisarm(game, true);
        ResetSilentHealth();
        m_humanizer.Reset();
        return;
    }
    if (!game.Status().viewUsable || !game.Status().resolved) {
        g_state = "waiting for view matrix";
        CameraRelease(game);
        SilentDisarm(game, true);
        ResetSilentHealth();
        m_humanizer.Reset();
        return;
    }
    if (!IsGameForeground(window)) {
        g_state = "game not foreground";
        m_stickyModel = 0;
        m_armedModel = 0;
        CameraRelease(game);
        SilentDisarm(game, true);
        ResetSilentHealth();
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
        ResetSilentHealth();
        m_humanizer.Reset();
        return;
    }

    UpdateTracks(game, static_cast<double>(GetTickCount64()) * 0.001);

    const GameStatus& status = game.Status();
    // Silent aim gets its own radius when its ring is on, so the ring that is drawn and the gate
    // that is applied are the same number (Matcha keeps silent FOV separate for the same reason).
    const float fov = silentMode && config.silentFovOn
                          ? std::clamp(config.silentFov, 4.0f, 2000.0f)
                          : std::clamp(config.aimFov, 4.0f, 2000.0f);

    // aimTargetPart 9 draws the part from the four silent-panel weights. The roll is cached per
    // model, so a target keeps the same point for the whole engagement instead of flickering
    // between the head and a knee on every frame.
    auto partFor = [&](const Entity& entity) -> int {
        if (config.aimTargetPart != 9) return config.aimTargetPart;
        const auto cached = m_weightedParts.find(entity.model);
        if (cached != m_weightedParts.end()) return cached->second;
        if (m_weightedParts.size() > 128) m_weightedParts.clear();
        const int picked = parts::PickWeightedPart(config.silentPartChance);
        m_weightedParts.emplace(entity.model, picked);
        return picked;
    };

    // Matcha splits the checks per column: Silent Aim owns its Team/Visible/Health/Sticky toggles
    // and Distance; the Aimbot column keeps aimTeamCheck/aimVisCheck/aimHealthCheck/aimSticky.
    const bool teamCheck = silentMode ? config.silentTeamCheck : config.aimTeamCheck;
    const bool visCheck = silentMode ? config.silentVisCheck : config.aimVisCheck;
    const bool healthCheck = silentMode ? config.silentHealthCheck : config.aimHealthCheck;
    const bool sticky = silentMode ? config.silentSticky : config.aimSticky;
    const float maxDistance = silentMode ? std::max(config.silentDistance, 1.0f)
                                         : std::max(config.aimMaxDistance, 1.0f);

    const double spreadNow = static_cast<double>(GetTickCount64()) * 0.001;
    auto projectOne = [&](const Entity& entity, int partIndex, float& px, float& py,
                          Vec3& worldPoint) -> bool {
        Vec3 point = parts::PointFor(entity, partIndex);
        if (!parts::Finite(point)) return false;
        // Silent aim carries its own prediction pair with Matcha's semantics: the target
        // primitive's AssemblyLinearVelocity divided per axis (see SilentDividePrediction). The
        // aimbot paths keep the Prediction card's percent-of-velocity interpretation.
        if (silentMode) {
            if (config.silentPredictOn) {
                Vec3 velocity{};
                if (entity.rootPrimitive != 0 &&
                    game.Read(entity.rootPrimitive + RbxOffsets::PrimitiveVelocity, velocity) &&
                    parts::Finite(velocity)) {
                    point = SilentDividePrediction(point, velocity, config.silentPredictX,
                                                   config.silentPredictY);
                }
            }
        } else {
            const float predictX = config.aimPredictOn ? config.aimPredictX : 0.0f;
            const float predictY = config.aimPredictOn ? config.aimPredictY : 0.0f;
            point = PredictPoint(point, entity.model, predictX, predictY,
                                 config.aimPredictHorizon, config.aimPredictAccel);
        }
        if (!parts::Finite(point)) return false;
        if (Length(point - status.cameraPosition) > maxDistance) return false;
        float sx = 0.0f;
        float sy = 0.0f;
        if (!game.WorldToScreen(point, width, height, sx, sy)) return false;
        if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
        px = sx;
        py = sy;
        worldPoint = point;
        return true;
    };
    auto project = [&](const Entity& entity, float& px, float& py, Vec3& worldPoint) -> bool {
        const int part = partFor(entity);
        bool ok = false;
        if (part == 7) {
            // "Closest Part" (Matcha's default): among the seven body points, the one nearest
            // to the cursor wins. The same point feeds the hit part for the whole engagement.
            float bestDist = 0.0f;
            for (int index : parts::AllPartIndices()) {
                float sx = 0.0f;
                float sy = 0.0f;
                Vec3 point{};
                if (!projectOne(entity, index, sx, sy, point)) continue;
                const float dist = std::hypot(sx - cursorX, sy - cursorY);
                if (!ok || dist < bestDist) {
                    ok = true;
                    bestDist = dist;
                    px = sx;
                    py = sy;
                    worldPoint = point;
                }
            }
        } else {
            ok = projectOne(entity, part, px, py, worldPoint);
        }
        if (!ok) return false;
        if (silentMode) {
            worldPoint = ApplySilentSpread(worldPoint, status.cameraPosition, config, spreadNow);
            if (!parts::Finite(worldPoint)) return false;
            float sx = 0.0f;
            float sy = 0.0f;
            if (!game.WorldToScreen(worldPoint, width, height, sx, sy)) return false;
            if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
            px = sx;
            py = sy;
        }
        return true;
    };

    // Sticky: keep the previous target while it is still valid, inside the FOV and alive.
    const Entity* best = nullptr;
    Vec3 bestPoint{};
    float bestScreenX = 0.0f;
    float bestScreenY = 0.0f;
    float bestDistance = 0.0f;
    const Entity* nearest = nullptr;
    float nearestDist = 0.0f;

    if (sticky && m_stickyModel != 0) {
        for (const Entity& entity : game.Entities()) {
            if (entity.model != m_stickyModel) continue;
            if (!Usable(game, entity)) break;
            if (teamCheck && !TeamAllows(game, entity)) break;
            // The sticky path has to apply the same per-target filters as the main loop, or a
            // held target that drops below the health threshold or is added to the friend list
            // stays locked until it dies.
            if (healthCheck && entity.health < config.aimMinHealth) break;
            if (m_friends != nullptr && !entity.name.empty() && m_friends->IsFriend(entity.name)) break;
            float px = 0.0f;
            float py = 0.0f;
            Vec3 point{};
            if (!project(entity, px, py, point)) break;
            if (visCheck && !game.LineOfSight(point, entity)) break;
            const float dist = std::hypot(px - cursorX, py - cursorY);
            // Silent aim keeps a target while any body part is inside the ring, like the
            // reference loop's targetInFov check; the other modes gate on the aim part itself.
            if (dist > fov &&
                !(silentMode && AnyPartInFov(game, entity, width, height, cursorX, cursorY, fov))) {
                break;
            }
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
            if (teamCheck && !TeamAllows(game, entity)) continue;
            if (healthCheck && entity.health < config.aimMinHealth) continue;
            if (m_friends != nullptr && !entity.name.empty() && m_friends->IsFriend(entity.name)) continue;
            float px = 0.0f;
            float py = 0.0f;
            Vec3 point{};
            if (!project(entity, px, py, point)) continue;
            if (visCheck && !game.LineOfSight(point, entity)) continue;
            const float dist = std::hypot(px - cursorX, py - cursorY);
            if (nearest == nullptr || dist < nearestDist) {
                nearest = &entity;
                nearestDist = dist;
            }
            if (dist > fov &&
                !(silentMode && AnyPartInFov(game, entity, width, height, cursorX, cursorY, fov))) {
                continue;
            }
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
        char searchBuffer[256];
        if (nearest != nullptr) {
            std::snprintf(searchBuffer, sizeof(searchBuffer),
                          "no target in fov %.0f: nearest %s at %.0f px (teamCheck=%d teamKnown=%d)",
                          fov, nearest->name.c_str(), nearestDist, teamCheck ? 1 : 0,
                          nearest->teamKnown ? 1 : 0);
        } else {
            std::snprintf(searchBuffer, sizeof(searchBuffer),
                          "no target in fov %.0f: no enemy projected (teamCheck=%d)", fov,
                          teamCheck ? 1 : 0);
        }
        m_searchNote = searchBuffer;
        g_state = "no target in fov";
        m_stickyModel = 0;
        m_armedModel = 0;
        m_weightedParts.clear();
        CameraRelease(game);
        SilentDisarm(game, true);
        ResetSilentHealth();
        m_humanizer.Reset();
        return;
    }
    m_stickyModel = sticky ? best->model : 0;
    m_targetScreenX = bestScreenX;
    m_targetScreenY = bestScreenY;
    m_targetScreenValid = true;
    {
        char searchBuffer[160];
        std::snprintf(searchBuffer, sizeof(searchBuffer),
                      "target %s at %.0f px (fov %.0f, part %d)", best->name.c_str(), bestDistance,
                      fov, partFor(*best));
        m_searchNote = searchBuffer;
    }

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
        // Which methods need MouseService at all. Forced Magic-Bullet writes the camera's viewport
        // point instead, so it works on a client that never exposes the service.
        const bool usesMouse = method == kSilentLegacy || method == kSilentExperimental;

        // Camera-aimed click shot: write the aimed camera CFrame for 12 ms around the left-button
        // edge and count the window. Redirection uses it directly; Rotation falls back to it when
        // the camera has no "Part" child carrying the basis primitive.
        auto clickCameraShot = [&](const char* label) {
            SilentDisarm(game, true);
            const bool lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            const bool click = lmb && !m_lmbWasDown;
            m_lmbWasDown = lmb;
            if (!click) {
                static char idleBuffer[128];
                std::snprintf(idleBuffer, sizeof(idleBuffer), "silent: %s %s", label,
                              lmb ? "held" : "ready");
                g_state = idleBuffer;
                return;
            }
            if (!RollChancePercent(config.aimHitChance)) {
                g_state = "silent: chance miss";
                return;
            }
            if (!SilentCameraShot(game, bestPoint)) return;
            m_silentWindows.fetch_add(1, std::memory_order_relaxed);
            static char flashBuffer[160];
            std::snprintf(flashBuffer, sizeof(flashBuffer), "redirected shot [%s] %s (%.0f px)", label,
                          best->name.c_str(), bestDistance);
            g_state = flashBuffer;
        };

        if (method == kSilentRedirection) {
            // Redirection turns the view for the duration of the click instead of moving the point
            // the shot is taken from. Click-triggered and visibly not silent, which is why it is a
            // separate method instead of a fallback.
            ObserveSilentHealth(game, *best, bestPoint,
                                static_cast<double>(GetTickCount64()) * 0.001);
            clickCameraShot("redirection");
            return;
        }

        m_lmbWasDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (usesMouse && mousePathMissing) {
            // The mouse-position methods read and write MouseService (or its InputObject). Without
            // the service there is nothing to pin, and quietly switching to the visible
            // redirection would contradict the method the user picked, so the refusal is reported.
            SilentDisarm(game, true);
            g_state = "silent: MouseService not resolved";
            m_silentNote =
                "MouseService is not in the DataModel child list yet; the mouse-position methods "
                "write nothing until it resolves. Redirection and Forced Magic-Bullet do not need "
                "it.";
            return;
        }
        if (!game.CanWrite()) {
            SilentDisarm(game, true);
            g_state = "silent: no write access";
            return;
        }
        if (!SilentKeyActive(config)) {
            SilentDisarm(game, true);
            g_state = SilentKeyIdleText(config.silentKeyMode);
            return;
        }
        // Matcha's self-projectile exclusion: its silent-aim tick compares the equipped tool's
        // name against `Bow` and `Crossbow` and treats those two differently from hitscan tools.
        // What its branch body does is not readable, so this stands the pin down instead of
        // guessing: a projectile's own flight decides the hit, and writing a shot point for it is
        // at best useless. Switchable in the panel, and the state line says which tool it saw.
        if (config.silentSkipProjectiles) {
            const std::string& tool = game.LocalToolName();
            if (tool == "Bow" || tool == "Crossbow") {
                SilentDisarm(game, true);
                static char projectileBuffer[128];
                std::snprintf(projectileBuffer, sizeof(projectileBuffer),
                              "silent: %s equipped, projectile tool - standing down", tool.c_str());
                g_state = projectileBuffer;
                m_silentNote = "projectile tool filter: silent aim does nothing while a Bow or "
                               "Crossbow is held (Matcha's tick compares these two names)";
                return;
            }
        }
        // Hit confirmation from the pinned target's health, the reference silent loop's
        // health-drop block: a drop on this target while silent aim is active on it is the clip
        // landing. Queued here; the app feeds it into the hit sound, hit marker and tracer.
        ObserveSilentHealth(game, *best, bestPoint, static_cast<double>(GetTickCount64()) * 0.001);
        m_silentReal[0] = cursorX;
        m_silentReal[1] = cursorY;
        if (method == kSilentRotation) {
            // Matcha's own write. No mouse field, no camera, no view movement: the basis goes into
            // the camera "Part" child's primitive rotation block (`part + 0x178`, then `+0xB0`).
            // Held for as long as a target is kept, like its per-frame broadcast, and restored by
            // SilentDisarm when the pin stops. When the camera has no such child the lookup says
            // why and the method falls back to the camera CFrame block on the click edge.
            std::string basisReason;
            const uintptr_t cameraPrimitive = game.CameraBasisPrimitive(&basisReason);
            if (cameraPrimitive == 0) {
                clickCameraShot("rotation -> camera CFrame");
                m_silentNote = "rotation target missing (" + basisReason +
                               "); fallen back to the camera CFrame click write";
                return;
            }
            if (!SilentBasis(game, config, *best, bestPoint, cameraPrimitive)) {
                SilentDisarm(game, true);
                return;
            }
            return;
        }
        if (method == kSilentForcedMagicBullet) {
            // The camera's viewport point: the other place the client turns into a shot ray. It is
            // resolved and written with the same identity rule as MousePosition.
            if (SilentViewportArm(game, width, height, cursorX, cursorY, bestPoint,
                                  config.aimHitChance)) {
                static char viewBuffer[128];
                const int viewResult = m_silentClickResult.load(std::memory_order_relaxed);
                const char* viewVerdict = viewResult < 0 ? ", no click yet"
                                            : viewResult == 0 ? ", last click left alone (chance)"
                                                              : "";
                std::snprintf(viewBuffer, sizeof(viewBuffer),
                              "silent magic-bullet pinning %s (%.0f px)%s", best->name.c_str(),
                              bestDistance, viewVerdict);
                g_state = viewBuffer;
                return;
            }
            // No cursor-tracking viewport point in the camera block on this build (scanned and
            // confirmed absent here: the block holds no copy of the cursor). Falling back to the
            // mouse-position pin, which is the field this client does expose, so the method still
            // aims instead of writing nothing. The panel says which field it used.
            if (!SilentArm(game, width, height, cursorX, cursorY, bestPoint, config.aimHitChance,
                           true)) {
                SilentDisarm(game, true);
                return;
            }
            static char fallbackBuffer[160];
            std::snprintf(fallbackBuffer, sizeof(fallbackBuffer),
                          "silent magic-bullet -> mouse pin %s (%.0f px) [no viewport point here]",
                          best->name.c_str(), bestDistance);
            g_state = fallbackBuffer;
            return;
        }
        // Experimental is the only method allowed to scan for MousePosition. Legacy writes the
        // dumped offset or nothing, which is what "legacy" means when the reference tool's field
        // layout differs from this client's.
        if (!SilentArm(game, width, height, cursorX, cursorY, bestPoint, config.aimHitChance,
                       method == kSilentExperimental)) {
            SilentDisarm(game, true);
            return;
        }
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
    // The Smoothness card splits the divisor per axis: X (aimSmooth) scales the horizontal step
    // and Y (aimSmoothY) the vertical one, so a diagonal pull can be made asymmetric.
    // Smoothness card -> Enabled: off makes both divisors 1 (no smoothing) without losing the
    // saved X/Y values.
    const float smoothX = config.aimSmoothOn ? std::clamp(config.aimSmooth, 1.0f, 40.0f) : 1.0f;
    const float smoothY = config.aimSmoothOn ? std::clamp(config.aimSmoothY, 1.0f, 40.0f) : 1.0f;
    const int ease = std::clamp(config.aimEaseStyle, 0, 10);
    // Aimbot Sensitivity (reference default 0.30): 0.30 is neutral (x1.0); the slider scales the
    // smoothed step, so 0.15 is half speed and 0.60 is double.
    const float sensitivity = config.aimSensitivity > 0.01f ? config.aimSensitivity / 0.30f : 1.0f;
    const float fractionX =
        config.aimInstant ? 1.0f : std::clamp(Ease(ease, 1.0f / smoothX) * sensitivity, 0.0f, 1.0f);
    const float fractionY =
        config.aimInstant ? 1.0f : std::clamp(Ease(ease, 1.0f / smoothY) * sensitivity, 0.0f, 1.0f);
    float stepX = deltaX * fractionX;
    float stepY = deltaY * fractionY;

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
    // The aimed pair is held only around the click edge. Writing it for as long as a target is
    // selected is what dragged the camera around on the live client: this field is read by the
    // same input path the view uses, so a permanently pinned value turns the picture. A window of
    // a few frames around the press is enough for the shot, which reads the field once.
    constexpr ULONGLONG kPinWindowMs = 120;
    ULONGLONG pinUntil = 0;
    bool pinned = false;
    while (m_silentRun.load(std::memory_order_relaxed)) {
        uintptr_t base = 0;
        uintptr_t address = 0;
        bool cameraBase = false;
        int kind = kValueFloats;
        float value[2]{};
        float restore[2]{};
        int chance = 100;
        bool active = false;
        {
            std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
            active = m_silentWrite.active;
            base = m_silentWrite.base;
            address = m_silentWrite.address;
            cameraBase = m_silentWrite.camera;
            kind = m_silentWrite.kind;
            value[0] = m_silentWrite.value[0];
            value[1] = m_silentWrite.value[1];
            restore[0] = m_silentWrite.restore[0];
            restore[1] = m_silentWrite.restore[1];
            chance = m_silentWrite.chance;
        }
        if (!active || address == 0 || base == 0 || m_silentGame == nullptr) {
            suppressed = false;
            wasDown = false;
            Sleep(1);
            continue;
        }
        // The object the field lives in has to still be that object. MouseService and its
        // InputObject are both re-derived from the live DataModel each pass; the camera is the
        // status snapshot's camera. A place change invalidates all three and the loop stops
        // instead of writing into freed memory.
        const uintptr_t service = m_silentGame->MouseServiceAddress();
        const uintptr_t input = m_silentGame->MouseInputObject();
        const uintptr_t camera = m_silentGame->Status().camera;
        const bool baseOk = cameraBase
                                ? (camera != 0 && base == camera)
                                : ((service != 0 && base == service) ||
                                   (input != 0 && base == input));
        if (!baseOk || address < base) {
            std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
            m_silentWrite.active = false;
            Sleep(1);
            continue;
        }

        if (cameraBase) {
            // Magic-Bullet viewport pair: held for as long as the tick keeps this armed. On this
            // build the field is viewport-sized engine state that does not follow the cursor
            // (probe 2026-12-20: constant 1920,1080 while the cursor moved with the window
            // focused), so holding it does not move the view; the client samples it when a
            // weapon builds its shot ray, which is the published Viewport technique (Foulz:
            // hold while active + target, restore to (dims.x, dims.y) when either goes away).
            float back[2]{};
            const bool already = ReadValue(*m_silentGame, address, kind, back) &&
                                 std::fabs(back[0] - value[0]) < 0.01f &&
                                 std::fabs(back[1] - value[1]) < 0.01f;
            if (!already && !WriteValue(*m_silentGame, address, kind, value)) {
                std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
                m_silentWrite.active = false;
            }
            Sleep(1);
            continue;
        }
        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        const ULONGLONG now = GetTickCount64();
        if (down && !wasDown) {
            const bool pass = RollChancePercent(chance);
            m_silentClickResult.store(pass ? 1 : 0, std::memory_order_relaxed);
            if (pass) m_silentWindows.fetch_add(1, std::memory_order_relaxed);
            suppressed = !pass;
            pinUntil = now + kPinWindowMs;
            if (suppressed) {
                // A missed roll has to leave the shot where the player pointed it: the real
                // position goes back before the client reads the field for this click.
                WriteValue(*m_silentGame, address, kind, restore);
            } else {
                // Burst the aimed pair at the button edge. Every published external silent aim
                // writes the field several times at the press, because one 8-byte write can be
                // followed by the client's own input update before the weapon reads it.
                for (int burst = 0; burst < 4; ++burst)
                    WriteValue(*m_silentGame, address, kind, value);
            }
        }
        if (!down && wasDown) suppressed = false;
        wasDown = down;

        const bool pin = !suppressed && (down || now < pinUntil);
        if (pin) {
            // Skip the write when the field still holds our pair: nothing else updates it between
            // two passes except real input.
            float back[2]{};
            const bool already = ReadValue(*m_silentGame, address, kind, back) &&
                                 std::fabs(back[0] - value[0]) < 0.01f &&
                                 std::fabs(back[1] - value[1]) < 0.01f;
            if (!already) WriteValue(*m_silentGame, address, kind, value);
            pinned = true;
        } else if (pinned) {
            // Hand the field back the moment the window closes, so the view keeps following the
            // real mouse instead of staying on the last aim point.
            WriteValue(*m_silentGame, address, kind, restore);
            pinned = false;
        }
        // Pacer: 1 ms while the fire button is down so the burst cannot be undone between writes,
        // 8 ms otherwise (the field survives untouched, so this is only about reacting to a moved
        // target quickly).
        Sleep(down ? 1 : 8);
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
    const float smooth = config.aimSmoothOn ? std::clamp(config.aimSmooth, 1.0f, 40.0f) : 1.0f;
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

bool Aimbot::SilentKeyActive(const Config& config) {
    const int mode = std::clamp(config.silentKeyMode, 0, 3);
    const double now = static_cast<double>(GetTickCount64()) * 0.001;
    const bool down = config.aimKey > 0 && config.aimKey < 256 &&
                      (GetAsyncKeyState(config.aimKey) & 0x8000) != 0;
    const bool pressed = down && !m_silentKeyDown;
    m_silentKeyDown = down;
    switch (mode) {
        case 1:  // hold
            return down;
        case 2:  // always - Matcha drives the aim on its own schedule in this mode
            return true;
        case 3:  // click - one 150 ms window per press
            if (pressed) m_silentClickUntil = now + 0.15;
            return m_silentClickUntil >= 0.0 && now < m_silentClickUntil;
        default:  // toggle
            if (pressed) m_silentToggleOn = !m_silentToggleOn;
            return m_silentToggleOn;
    }
}

const char* Aimbot::SilentKeyIdleText(int mode) {
    switch (std::clamp(mode, 0, 3)) {
        case 1: return "silent: hold the aim key";
        case 2: return "silent: idle";
        case 3: return "silent: press the key for one shot";
        default: return "silent: toggled off (press the key)";
    }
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

    // Which object and offset holds the cursor. Two layouts are published for this feature and this
    // client only proves one of them at runtime:
    //   * MouseService.InputObject + MousePosition - what published external implementations write
    //     (two independent sources: the InputObject pointer at service +0xE8/+0xF8 with the cursor
    //     written at InputObject + MousePosition), and
    //   * MouseService + MousePosition - the field the dump labels MouseService.MousePosition.
    // Both dumped offsets are tried first; only Experimental may scan, and it scans the input
    // object and then the service. Nothing is written until a field has been shown to hold the
    // cursor, because (0, 0) passes every plausibility check and a screen point written into an
    // unrelated field is the documented way to corrupt the service.
    const uintptr_t liveInput = game.MouseInputObject();
    // The object the offset was resolved against has to still be one of the two live candidates:
    // a respawn or a place change replaces MouseService and its InputObject, and the old address
    // must not be written even before the writer thread notices.
    const bool baseGone = m_silentBase != 0 && m_silentBase != service && m_silentBase != liveInput;
    if (m_silentService != service || m_silentScanAllowed != allowScan || baseGone) {
        m_silentService = service;
        m_silentScanAllowed = allowScan;
        m_silentOffset.store(0, std::memory_order_relaxed);
        m_silentBase = 0;
        m_silentMismatchAt = -1.0;
        if (baseGone && m_silentMouseActive) SilentDisarm(game, false);
    }
    uintptr_t offset = m_silentOffset.load(std::memory_order_relaxed);
    if (offset == 0 || m_silentBase == 0) {
        const double nowSeconds = static_cast<double>(GetTickCount64()) * 0.001;
        if (m_silentMismatchAt >= 0.0 && nowSeconds - m_silentMismatchAt < 2.0) {
            g_state = "silent: no field holds the cursor";
            return false;
        }
        const uintptr_t input = game.MouseInputObject();
        const uintptr_t bases[2] = {input, service};
        const char* const names[2] = {"InputObject", "MouseService"};
        uintptr_t resolvedBase = 0;
        uintptr_t resolved = 0;
        bool found = false;
        // Pass 1: the dumped offset on each object.
        for (int index = 0; index < 2 && !found; ++index) {
            if (bases[index] == 0) continue;
            float probe[2]{0.0f, 0.0f};
            if (!game.ReadBytes(bases[index] + RbxOffsets::MouseServiceMousePosition, probe,
                                sizeof(probe)))
                continue;
            if (!TracksCursor(probe, cursorX, cursorY)) continue;
            resolvedBase = bases[index];
            resolved = RbxOffsets::MouseServiceMousePosition;
            found = true;
            static char dumpedNote[192];
            std::snprintf(dumpedNote, sizeof(dumpedNote),
                          "cursor found at %s+0x%llX (dumped offset, %.0f, %.0f)", names[index],
                          static_cast<unsigned long long>(resolved),
                          static_cast<double>(probe[0]), static_cast<double>(probe[1]));
            m_silentNote = dumpedNote;
        }
        if (!found && !allowScan) {
            // Legacy: the dumped offsets are the only fields it may write. If the cursor is not in
            // either, the build moved the field and this method cannot aim - say so, do not scan.
            m_silentMismatchAt = nowSeconds;
            g_state = "silent: legacy field is not the cursor";
            float serviceProbe[2]{0.0f, 0.0f};
            float inputProbe[2]{0.0f, 0.0f};
            game.ReadBytes(service + RbxOffsets::MouseServiceMousePosition, serviceProbe,
                           sizeof(serviceProbe));
            if (input != 0)
                game.ReadBytes(input + RbxOffsets::MouseServiceMousePosition, inputProbe,
                               sizeof(inputProbe));
            static char legacyNote[320];
            std::snprintf(legacyNote, sizeof(legacyNote),
                          "Legacy writes only the dumped +0x%llX: MouseService holds %.0f, %.0f and "
                          "InputObject holds %.0f, %.0f while the cursor is at %.0f, %.0f - nothing "
                          "was written. Experimental locates the field at runtime.",
                          static_cast<unsigned long long>(RbxOffsets::MouseServiceMousePosition),
                          static_cast<double>(serviceProbe[0]), static_cast<double>(serviceProbe[1]),
                          static_cast<double>(inputProbe[0]), static_cast<double>(inputProbe[1]),
                          static_cast<double>(cursorX), static_cast<double>(cursorY));
            m_silentNote = legacyNote;
            return false;
        }
        // Pass 2 (Experimental only): scan each object for the one pair that holds the cursor.
        for (int index = 0; index < 2 && !found; ++index) {
            if (bases[index] == 0) continue;
            uintptr_t at = 0;
            if (!FindCursorField(game, bases[index], cursorX, cursorY, at)) continue;
            resolvedBase = bases[index];
            resolved = at;
            found = true;
            static char scannedNote[224];
            std::snprintf(scannedNote, sizeof(scannedNote),
                          "cursor located by scan at %s+0x%llX (the dumped +0x%llX did not hold it)",
                          names[index], static_cast<unsigned long long>(resolved),
                          static_cast<unsigned long long>(RbxOffsets::MouseServiceMousePosition));
            m_silentNote = scannedNote;
        }
        if (!found) {
            m_silentMismatchAt = nowSeconds;
            g_state = "silent: no field holds the cursor";
            static char mismatchNote[256];
            std::snprintf(mismatchNote, sizeof(mismatchNote),
                          "no Vector2 in MouseService (or its InputObject) matches the cursor at "
                          "%.0f, %.0f - nothing was written",
                          static_cast<double>(cursorX), static_cast<double>(cursorY));
            m_silentNote = mismatchNote;
            return false;
        }
        m_silentBase = resolvedBase;
        offset = resolved;
        m_silentKind = kValueFloats;
        m_silentOffset.store(offset, std::memory_order_relaxed);
    }
    const uintptr_t base = m_silentBase;
    const uintptr_t address = base + offset;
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
        m_silentCamera = false;
        m_silentMouseActive = true;
        static char savedNote[160];
        std::snprintf(savedNote, sizeof(savedNote), "pinning +0x%llX (was %.0f, %.0f)",
                      static_cast<unsigned long long>(offset),
                      static_cast<double>(saved[0]), static_cast<double>(saved[1]));
        m_silentNote = savedNote;
    }

    // Publish the aimed pair to the writer thread, which is the only thing that writes it: the
    // value is burst in on the left-button edge and held for the click window, because this
    // field is read by the input path the view uses and a value left in it between clicks
    // drags the camera. The field was just read and range-checked above, and the writer's
    // WriteTag::Silent gate re-proves the owning object on every write, so arming does not
    // need a test write. The chance is stored next to the value it applies to, so a config
    // change mid-hold cannot desynchronise the two.
    {
        std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
        m_silentWrite.base = base;
        m_silentWrite.address = address;
        m_silentWrite.camera = false;
        m_silentWrite.kind = m_silentKind;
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

// Matcha's silent aim does not write a mouse field or the camera at all. Its consumer at
// 0x14209ee8a reads the published aim point, builds a nine-float basis and writes it with
// NtWriteVirtualMemory into `ReadPtr(instance + 0x178) + 0xB0` - BasePart.Primitive, then the
// primitive's rotation block. The first part is exactly our RbxOffsets::BasePartPrimitive (0x178)
// and the second exactly RbxOffsets::PrimitiveRotation (0xB0), both already measured on this
// build. The instance is the Camera's child named "Part" (Game::CameraBasisPrimitive); the
// caller passes its primitive here and uses the camera CFrame block instead when it is 0.
//
// What is derived and what is measured is spelled out in the header next to the declaration.
bool Aimbot::SilentBasis(Game& game, const Config& config, const Entity& target,
                         const Vec3& point, uintptr_t primitive) {
    if (!game.CanWrite()) {
        g_state = "silent rotation: no write access";
        return false;
    }
    if (primitive == 0 || !game.PrimitiveIsLive(primitive)) {
        g_state = "silent rotation: no live part to write";
        return false;
    }

    // The point Matcha subtracts from is the part's own position, read out of the primitive so the
    // two numbers come from the same object that is about to be written.
    Vec3 partPosition{};
    if (!game.ReadVec3(primitive + RbxOffsets::PrimitivePosition, partPosition) ||
        !parts::Finite(partPosition)) {
        g_state = "silent rotation: part position unreadable";
        return false;
    }

    // A Roblox primitive's rotation slot holds a CFrame rotation as three *columns*: right, up,
    // back. Back has to point from the aim point to the part, so the part's LookVector (-Z) ends up
    // on the target.
    Vec3 back = partPosition - point;
    if (!Normalize(back)) {
        g_state = "silent rotation: zero-length aim direction";
        return false;
    }

    // Matcha's consumer writes the direction into the third column and derives the first from
    // xmm14 (zeroed in the image) and the constant 0x3c23d70a (0.01f) in the middle column. Those
    // nine floats are not a rotation matrix: the columns are neither unit nor orthogonal, and
    // writing them into a CFrame slot is exactly what rolled and flipped the rendered view. This
    // builds the frame the slot expects instead, with the same direction in the same column.
    Vec3 right = Cross(Vec3{0.0f, 1.0f, 0.0f}, back);
    if (!Normalize(right)) {
        // Looking straight up or down: any perpendicular works, the back column is what matters.
        right = Cross(Vec3{1.0f, 0.0f, 0.0f}, back);
        if (!Normalize(right)) {
            g_state = "silent rotation: degenerate basis";
            return false;
        }
    }
    Vec3 up = Cross(back, right);
    if (!Normalize(up)) {
        g_state = "silent rotation: degenerate basis";
        return false;
    }

    m_basisRestoreEnabled = config.silentBasisRestore;
    const float record[9] = {
        right.x, right.y, right.z,
        up.x,    up.y,    up.z,
        back.x,  back.y,  back.z,
    };

    // Save the untouched block once per primitive, so the undo is the real value and never the
    // matrix this feature itself wrote one tick earlier. If the target primitive changed while a
    // pin was live, the previous one is restored first instead of being left rotated.
    if (m_basisPrimitive != primitive) {
        if (m_basisPrimitive != 0 && m_basisSaved && m_basisRestoreEnabled &&
            game.PrimitiveIsLive(m_basisPrimitive)) {
            game.WritePrimitiveField(Game::WriteTag::SilentRotation, m_basisPrimitive,
                                     RbxOffsets::PrimitiveRotation, m_basisOriginal,
                                     sizeof(m_basisOriginal));
        }
        m_basisPrimitive = primitive;
        m_basisSaved = game.ReadBytes(primitive + RbxOffsets::PrimitiveRotation, m_basisOriginal,
                                     sizeof(m_basisOriginal));
    }

    if (!game.WritePrimitiveField(Game::WriteTag::SilentRotation, primitive,
                                  RbxOffsets::PrimitiveRotation, record, sizeof(record))) {
        g_state = "silent rotation: write refused (object changed)";
        return false;
    }

    static char basisBuffer[160];
    std::snprintf(basisBuffer, sizeof(basisBuffer),
                  "silent rotation pinning %s (%.0f px) -> primitive %p+0x%X",
                  target.name.c_str(), Length(target.center - point),
                  reinterpret_cast<void*>(primitive),
                  static_cast<unsigned>(RbxOffsets::PrimitiveRotation));
    g_state = basisBuffer;
        m_silentNote =
        "rotation: camera \"Part\" child -> BasePart.Primitive (0x178) -> 36-byte basis at "
        "Primitive.Rotation (0xB0), Matcha's write destination";
    m_silentWindows.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void Aimbot::SilentDisarm(Game& game, bool writeBack) {
    // The rotation write has its own undo and its own early-out: it is a different destination and
    // must be restored even when no mouse field is armed.
    if (m_basisPrimitive != 0) {
        if (writeBack && m_basisRestoreEnabled && m_basisSaved && game.CanWrite() &&
            game.PrimitiveIsLive(m_basisPrimitive)) {
            game.WritePrimitiveField(Game::WriteTag::SilentRotation, m_basisPrimitive,
                                     RbxOffsets::PrimitiveRotation, m_basisOriginal,
                                     sizeof(m_basisOriginal));
        }
        m_basisPrimitive = 0;
        m_basisSaved = false;
    }
    if (!m_silentMouseActive) return;
    m_silentMouseActive = false;
    const uintptr_t address = m_silentMouseAddress;
    const uintptr_t base = m_silentBase;
    const bool cameraBase = m_silentCamera;
    const int kind = m_silentKind;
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
    // The owning object is looked up again: after a respawn or a place change the client owns a
    // different one, and the saved pair must not be written into the old object.
    if (address == 0 || base == 0 || !game.CanWrite()) {
        m_silentNote = "released, restore skipped (no write access)";
        return;
    }
    const uintptr_t service = game.MouseServiceAddress();
    const uintptr_t input = game.MouseInputObject();
    const uintptr_t camera = game.Status().camera;
    const bool baseStillCurrent =
        cameraBase ? (camera != 0 && base == camera)
                   : ((service != 0 && base == service) || (input != 0 && base == input));
    if (!baseStillCurrent) {
        m_silentNote = "released, restore skipped (object changed)";
        return;
    }
    // The MouseService field holds the cursor itself, so the live cursor is its correct undo value.
    // The camera viewport pair holds 2*(viewport - cursor), which the live cursor cannot reproduce;
    // its undo value is the pair that was there before the spoof.
    const float restore[2] = {
        (!cameraBase && std::isfinite(m_silentReal[0])) ? m_silentReal[0] : m_silentMouseSaved[0],
        (!cameraBase && std::isfinite(m_silentReal[1])) ? m_silentReal[1] : m_silentMouseSaved[1],
    };
    if (!WriteValue(game, address, kind, restore)) {
        m_silentNote = "released, restore write failed";
        return;
    }
    m_silentNote = "released, position restored";
}

// Forced Magic-Bullet. Camera+0x284 holds a packed int16 pair {x, y} that the client derives from
// the cursor, and it is the point a shot ray is built from. The encoding is not the cursor itself:
// with the cursor at (cx, cy) in a (W, H) viewport the client stores (2W - 2cx, 2H - 2cy), which is
// exactly (W, H) with the cursor centred. That identity is what makes the field identifiable on a
// build without moving the mouse, and it is what the externals that make this work write:
//     x = (short)((W - targetScreenX) * 2), y = (short)((H - targetScreenY) * 2)
// while restoring (W, H) when nothing is spoofed. Measured on this build (2026-12-13): 1920, 1080 on
// a 1920x1080 client. The field's coordinate space is read from the camera itself (+0x2C4, float
// Vector2), so no window rect or inset guess enters the encoding.
bool Aimbot::SilentViewportArm(Game& game, float width, float height, float cursorX, float cursorY,
                               const Vec3& point, int chance) {
    const GameStatus& status = game.Status();
    if (status.camera == 0) {
        g_state = "silent: no camera";
        m_silentNote = "the viewport point lives in the camera object and it is not resolved yet";
        return false;
    }

    float screenX = 0.0f;
    float screenY = 0.0f;
    if (!game.WorldToScreen(point, width, height, screenX, screenY) || !std::isfinite(screenX) ||
        !std::isfinite(screenY)) {
        g_state = "silent: target off screen";
        m_silentNote = "target behind the camera (use the camera method for these)";
        return false;
    }
    screenX = std::clamp(screenX, 0.0f, std::max(width - 1.0f, 0.0f));
    screenY = std::clamp(screenY, 0.0f, std::max(height - 1.0f, 0.0f));

    const uintptr_t camera = status.camera;
    if (m_viewFieldCamera != camera) {
        m_viewFieldCamera = camera;
        m_viewFieldOffset = 0;
        m_viewMismatchAt = -1.0;
    }

    if (m_viewFieldOffset == 0) {
        const double nowSeconds = static_cast<double>(GetTickCount64()) * 0.001;
        if (m_viewMismatchAt >= 0.0 && nowSeconds - m_viewMismatchAt < 2.0) {
            g_state = "silent: viewport field unreadable";
            return false;
        }
        // The pair's coordinate space is the render viewport size: the reference silent loop reads
        // it from the visual engine (`visualengine.get_dimensions()`), which Game::ViewportSize
        // reads at VisualEngine+0xB10 with the camera's own clone at Camera+0x2C4 as the fallback.
        // The window rect is only the last resort, so neither the window placement nor a top-bar
        // inset can change the encoding.
        float dims[2]{};
        if (!game.ViewportSize(dims[0], dims[1])) {
            dims[0] = width;
            dims[1] = height;
        }

        unsigned char raw[4]{};
        if (!game.ReadBytes(camera + RbxOffsets::CameraViewport, raw, sizeof(raw))) {
            m_viewMismatchAt = nowSeconds;
            g_state = "silent: viewport field unreadable";
            m_silentNote = "Camera+0x284 is unreadable; nothing was written";
            return false;
        }
        uint32_t word = 0;
        std::memcpy(&word, raw, sizeof(word));
        const int low = static_cast<int>(word & 0xFFFFu);
        const int high = static_cast<int>((word >> 16) & 0xFFFFu);
        const int fieldX = low >= 0x8000 ? low - 0x10000 : low;
        const int fieldY = high >= 0x8000 ? high - 0x10000 : high;

        // Identity, measured on this build: while nothing is spoofed the pair equals the viewport
        // size itself (1920, 1080 on a 1920x1080 client), which is exactly the value the published
        // externals restore to. It is engine state, not a cursor copy - it did not follow the cursor
        // across two probes where the mouse field did - so a pair equal to the viewport size is the
        // check, and a pair that is neither that nor anything an in-flight spoof of ours produced is
        // refused instead of written into.
        const bool atRest = std::fabs(static_cast<float>(fieldX) - dims[0]) <= 8.0f &&
                            std::fabs(static_cast<float>(fieldY) - dims[1]) <= 8.0f;
        // The cursor-shaped state some builds keep here: 2*(dims - cursor), the inverse of the
        // encoding this function writes. With the cursor centred that degenerates to (dims.x,
        // dims.y), the state measured on this build. Accepting it keeps the identity check from
        // refusing a field the engine is actively driving from the cursor.
        const float cursorViewX = cursorX * (dims[0] / std::max(width, 1.0f));
        const float cursorViewY = cursorY * (dims[1] / std::max(height, 1.0f));
        const bool cursorShaped =
            std::fabs(static_cast<float>(fieldX) - 2.0f * (dims[0] - cursorViewX)) <= 2.0f &&
            std::fabs(static_cast<float>(fieldY) - 2.0f * (dims[1] - cursorViewY)) <= 2.0f;
        bool ours = false;
        {
            std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
            ours = m_silentWrite.active && m_silentWrite.camera &&
                   std::fabs(static_cast<float>(fieldX) - m_silentWrite.value[0]) <= 1.0f &&
                   std::fabs(static_cast<float>(fieldY) - m_silentWrite.value[1]) <= 1.0f;
        }
        if (!atRest && !cursorShaped && !ours) {
            m_viewMismatchAt = nowSeconds;
            g_state = "silent: viewport field is not at rest";
            static char viewBad[352];
            std::snprintf(viewBad, sizeof(viewBad),
                          "Camera+0x%llX holds %d, %d, not the viewport size %.0f x %.0f and not a "
                          "pair this tool wrote - nothing was written",
                          static_cast<unsigned long long>(RbxOffsets::CameraViewport), fieldX,
                          fieldY, static_cast<double>(dims[0]), static_cast<double>(dims[1]));
            m_silentNote = viewBad;
            return false;
        }
        m_viewDims[0] = dims[0];
        m_viewDims[1] = dims[1];
        m_viewFieldOffset = RbxOffsets::CameraViewport;
        m_silentKind = kValuePacked;
        static char viewFound[288];
        std::snprintf(viewFound, sizeof(viewFound),
                      "shot point Camera+0x%llX at rest %.0f x %.0f (cursor %.0f, %.0f unused by "
                      "this encoding)",
                      static_cast<unsigned long long>(RbxOffsets::CameraViewport),
                      static_cast<double>(dims[0]), static_cast<double>(dims[1]),
                      static_cast<double>(cursorX), static_cast<double>(cursorY));
        m_silentNote = viewFound;
    }

    const int kind = m_silentKind;
    const uintptr_t address = camera + m_viewFieldOffset;
    if (!m_silentMouseActive || m_silentMouseAddress != address || m_silentBase != camera) {
        if (m_silentMouseActive) SilentDisarm(game, true);
        float saved[2]{};
        if (!ReadValue(game, address, kind, saved)) {
            g_state = "silent: viewport point unreadable";
            m_silentNote = "the resolved viewport point is unreadable";
            return false;
        }
        m_silentMouseSaved[0] = saved[0];
        m_silentMouseSaved[1] = saved[1];
        m_silentBase = camera;
        m_silentCamera = true;
        m_silentKind = kind;
        m_silentMouseAddress = address;
        m_silentMouseActive = true;
        static char savedNote[128];
        std::snprintf(savedNote, sizeof(savedNote), "pinning camera viewport point (was %.0f, %.0f)",
                      static_cast<double>(saved[0]), static_cast<double>(saved[1]));
        m_silentNote = savedNote;
    }

    // The target arrives in client pixels; the field is in the camera's viewport space. In
    // fullscreen the two are the same size and this is the identity.
    const float dimsX = m_viewDims[0] > 0.0f ? m_viewDims[0] : width;
    const float dimsY = m_viewDims[1] > 0.0f ? m_viewDims[1] : height;
    const float viewX = screenX * (dimsX / std::max(width, 1.0f));
    const float viewY = screenY * (dimsY / std::max(height, 1.0f));
    // The published encoding, and the exact inverse of what the client stores: 2 * (viewport - point).
    const float value[2] = {std::clamp(2.0f * (dimsX - viewX), 0.0f, 65535.0f),
                            std::clamp(2.0f * (dimsY - viewY), 0.0f, 65535.0f)};
    if (!WriteValue(game, address, kind, value)) {
        SilentDisarm(game, true);
        g_state = "silent: viewport write failed";
        m_silentNote = "the viewport field refused the write (camera changed or write gate)";
        return false;
    }

    // Read back once: this pair is engine state that the client only recomputes on a resize, so a
    // surviving write is expected here and is not evidence either way. It is read only to report
    // whether the page actually took the bytes (a refused/kernel-rejected write shows up here).
    unsigned char checkRaw[4]{};
    bool held = false;
    if (game.ReadBytes(address, checkRaw, sizeof(checkRaw))) {
        uint32_t seen = 0;
        std::memcpy(&seen, checkRaw, sizeof(seen));
        const float seenX = static_cast<float>(seen & 0xFFFFu);
        const float seenY = static_cast<float>((seen >> 16) & 0xFFFFu);
        held = std::fabs(seenX - value[0]) <= 1.0f && std::fabs(seenY - value[1]) <= 1.0f;
    }

    {
        std::lock_guard<std::mutex> lock(m_silentWrite.mutex);
        m_silentWrite.base = camera;
        m_silentWrite.address = address;
        m_silentWrite.camera = true;
        m_silentWrite.kind = kind;
        m_silentWrite.value[0] = value[0];
        m_silentWrite.value[1] = value[1];
        // The undo value is the pair the field held before the spoof, not the live cursor: this
        // field's encoding is not the cursor position.
        m_silentWrite.restore[0] = m_silentMouseSaved[0];
        m_silentWrite.restore[1] = m_silentMouseSaved[1];
        m_silentWrite.chance = std::clamp(chance, 1, 100);
        m_silentWrite.active = true;
    }
    {
        static char liveNote[352];
        std::snprintf(liveNote, sizeof(liveNote),
                      "shot point pinned %.0f, %.0f %s, restore %.0f, %.0f",
                      static_cast<double>(value[0]), static_cast<double>(value[1]),
                      held ? "(in place)" : "(read back different)",
                      static_cast<double>(m_silentMouseSaved[0]),
                      static_cast<double>(m_silentMouseSaved[1]));
        m_silentNote = liveNote;
    }
    if (!m_silentRun.load(std::memory_order_relaxed)) {
        m_silentGame = &game;
        m_silentRun.store(true, std::memory_order_relaxed);
        if (!m_silentThread.joinable()) m_silentThread = std::thread(&Aimbot::SilentWriterLoop, this);
    }
    return true;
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
