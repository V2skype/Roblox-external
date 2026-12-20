#include "hitsound.hpp"

#include <mmsystem.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <utility>

namespace {

constexpr double kFreshSampleSeconds = 1.0;   // older baseline: treat as a fresh start
constexpr double kForgetSeconds = 2.0;        // drop unobserved characters
constexpr double kFireWindowSeconds = 0.15;   // damage this soon after a click counts as ours
constexpr float kMinDamage = 0.5f;
constexpr float kMaxAttributionStuds = 1000.0f;  // beyond this a body cannot be in front of the shot

// The shot direction in Roblox is the camera, not the OS cursor: the client locks the pointer to
// the middle of the viewport, so the camera axis is the only direction that matches where the
// bullet goes. Attribution ray-casts along that axis in world space and reports only the nearest
// character whose measured AABB the ray actually enters, so a health drop on a body that merely
// happened to sit near the crosshair in screen space (or behind a wall the box projected through)
// is no longer reported as our hit.
float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

bool FiniteVec(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// The engine's own view rows: row 3 is (forward, -forward.eye), which is the layout
// Game::WorldToScreen validates on this build. Normalised because the shipped matrix scales it.
bool CameraRay(const GameStatus& status, Vec3& origin, Vec3& forward) {
    if (!status.viewUsable) return false;
    const float* m = status.viewMatrix;
    Vec3 direction{m[12], m[13], m[14]};
    const float length = std::sqrt(Dot(direction, direction));
    if (!std::isfinite(length) || length < 0.5f) return false;
    direction = direction * (1.0f / length);

    const Vec3 eye = status.cameraPosition;
    if (!FiniteVec(eye) || (eye.x == 0.0f && eye.y == 0.0f && eye.z == 0.0f)) return false;

    origin = eye;
    forward = direction;
    return true;
}

// Slab test against the character's measured AABB. Returns true when the ray enters the box in
// front of the camera within `maxDistance`; `entry` is the distance to the entry point, which is
// what the nearest-hit rule compares.
bool RayHitsBox(const Vec3& origin, const Vec3& direction, const Vec3& centre, const Vec3& half,
                float maxDistance, float& entry) {
    if (!FiniteVec(centre) || !FiniteVec(half)) return false;
    if (!(half.x > 0.0f) || !(half.y > 0.0f) || !(half.z > 0.0f)) return false;

    const float o[3] = {origin.x, origin.y, origin.z};
    const float d[3] = {direction.x, direction.y, direction.z};
    const float c[3] = {centre.x, centre.y, centre.z};
    const float h[3] = {half.x, half.y, half.z};

    float tMin = 0.0f;
    float tMax = maxDistance;
    for (int axis = 0; axis < 3; ++axis) {
        const float low = c[axis] - h[axis];
        const float high = c[axis] + h[axis];
        if (std::fabs(d[axis]) < 1.0e-6f) {
            if (o[axis] < low || o[axis] > high) return false;
            continue;
        }
        float t1 = (low - o[axis]) / d[axis];
        float t2 = (high - o[axis]) / d[axis];
        if (t1 > t2) std::swap(t1, t2);
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax) return false;
    }
    entry = tMin;
    return tMax >= 0.0f;
}

constexpr int kSampleRate = 44100;

void AppendLE16(std::vector<unsigned char>& out, unsigned value) {
    out.push_back(static_cast<unsigned char>(value & 0xFF));
    out.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
}

void AppendLE32(std::vector<unsigned char>& out, unsigned value) {
    AppendLE16(out, value & 0xFFFF);
    AppendLE16(out, (value >> 16) & 0xFFFF);
}

// Builds an in-memory mono 16-bit PCM WAV. `toneAt` are seconds offsets; a 6 ms attack and a
// linear decay keep it click-free without an envelope table.
void BuildWave(std::vector<unsigned char>& out, float volume,
               std::initializer_list<std::pair<float, float>> tones, float duration) {
    const int frames = static_cast<int>(duration * kSampleRate);
    const int dataBytes = frames * 2;

    out.clear();
    out.reserve(44 + static_cast<std::size_t>(dataBytes));
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    AppendLE32(out, 36u + static_cast<unsigned>(dataBytes));
    out.insert(out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    AppendLE32(out, 16);
    AppendLE16(out, 1);  // PCM
    AppendLE16(out, 1);  // mono
    AppendLE32(out, kSampleRate);
    AppendLE32(out, kSampleRate * 2);
    AppendLE16(out, 2);
    AppendLE16(out, 16);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    AppendLE32(out, static_cast<unsigned>(dataBytes));

    for (int i = 0; i < frames; ++i) {
        const float t = static_cast<float>(i) / kSampleRate;
        float sample = 0.0f;
        for (const auto& tone : tones) {
            if (t < tone.first) continue;
            const float local = t - tone.first;
            const float remaining = duration - tone.first;
            if (remaining <= 0.0f) continue;
            const float envelope = std::min(1.0f, local / 0.006f) * std::max(0.0f, 1.0f - local / remaining);
            sample += std::sin(2.0f * 3.14159265f * tone.second * local) * envelope;
        }
        sample = std::clamp(sample * volume, -1.0f, 1.0f);
        AppendLE16(out, static_cast<unsigned>(static_cast<short>(sample * 32000.0f)));
    }
}

}  // namespace

HitSound::HitSound() { m_shutdown = false; }

HitSound::~HitSound() { Shutdown(); }

uintptr_t HitSound::KeyOf(const Entity& entity) {
    if (entity.model != 0) return entity.model;
    if (entity.humanoid != 0) return entity.humanoid;
    return entity.rootPart;
}

bool HitSound::HealthPlausible(const Entity& entity) {
    return std::isfinite(entity.health) && entity.health >= 0.0f && entity.health <= 100000.0f;
}

uintptr_t HitSound::AimedModel(const Game& game, float cursorX, float cursorY, float width,
                               float height) const {
    // The cursor is only used as a liveness gate by the caller; the shot itself leaves along the
    // camera axis, so attribution is a world-space ray cast and never a screen-space test.
    (void)cursorX;
    (void)cursorY;
    (void)width;
    (void)height;

    Vec3 origin;
    Vec3 forward;
    if (!CameraRay(game.Status(), origin, forward)) return 0;

    uintptr_t best = 0;
    float bestEntry = FLT_MAX;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid || entity.isLocal) continue;

        float entry = 0.0f;
        if (!RayHitsBox(origin, forward, entity.center, entity.halfExtent, kMaxAttributionStuds,
                        entry)) {
            continue;
        }
        // Nearest body along the ray: a character standing in front of another owns the shot.
        if (best == 0 || entry < bestEntry) {
            best = KeyOf(entity);
            bestEntry = entry;
        }
    }
    return best;
}

void HitSound::Tick(Game& game, const Config& config, double now, float cursorX, float cursorY,
                    float width, float height, bool cursorValid) {
    if (m_shutdown) return;
    if (!std::isfinite(now)) return;

    const bool held = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool pressed = held && !m_wasHeld;
    if (pressed || (held && m_fireModel == 0)) {
        // Attribution is re-armed on the press, not on every sampled frame: a click is the only
        // moment a shot leaves, so a health drop minutes into a held-in trigger is not ours.
        m_lastFireTime = now;
        if (cursorValid) {
            const uintptr_t aimed = AimedModel(game, cursorX, cursorY, width, height);
            m_fireModel = aimed;  // a miss clears it instead of keeping the last target alive
        }
    } else if (!held && m_wasHeld) {
        // Burst ended: the model stays valid for the short attribution window and is dropped after.
    }
    m_wasHeld = held;

    const bool firingWindow =
        m_fireModel != 0 && (held || (now - m_lastFireTime) <= kFireWindowSeconds);
    if (!firingWindow) m_fireModel = 0;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid || entity.isLocal) continue;
        Observe(config, entity, now, firingWindow);
    }

    for (auto it = m_samples.begin(); it != m_samples.end();) {
        if (now - it->second.at > kForgetSeconds) {
            it = m_samples.erase(it);
        } else {
            ++it;
        }
    }
    if (m_samples.size() > 512) m_samples.clear();
}

void HitSound::Observe(const Config& config, const Entity& entity, double now, bool firingWindow) {
    const uintptr_t key = KeyOf(entity);
    if (key == 0 || !HealthPlausible(entity)) return;

    const auto it = m_samples.find(key);
    if (it == m_samples.end()) {
        m_samples.emplace(key, Sample{entity.health, now});
        return;
    }

    Sample& sample = it->second;
    const bool comparable = (now - sample.at) <= kFreshSampleSeconds;
    const float previous = sample.health;
    sample.health = entity.health;
    sample.at = now;

    if (!comparable) return;

    const float lost = previous - entity.health;
    if (lost <= kMinDamage) return;
    if (!firingWindow) return;
    // Only the character the crosshair was on can be ours. Without this the feed reported every
    // drop in the lobby that happened while the mouse was held.
    if (key != m_fireModel) return;

    const bool killed = entity.health <= 0.0f;
    if (m_events.size() >= 64) m_events.pop_front();
    m_events.push_back(HitEvent{entity.name.empty() ? "?" : entity.name, lost, killed, entity.model});

    if (killed) {
        if (config.killsoundEnabled) PlayKillSound(config);
    } else if (config.hitsoundEnabled) {
        PlayHitSound(config);
    }
}

void HitSound::NoteSilentHit(const Config& config, const HitEvent& event) {
    if (m_shutdown) return;
    // The hit marker and kill counter consume the queue whether or not sound is enabled, so the
    // event is always queued; only playback is gated on the config.
    if (m_events.size() >= 64) m_events.pop_front();
    m_events.push_back(event);

    // 50 ms between silent-aim hit sounds, the same debounce the reference loop keeps before it
    // plays PlaySound on a health drop.
    const DWORD now = GetTickCount();
    if (m_lastSilentSound != 0 && now - m_lastSilentSound < 50) return;
    if (event.killed) {
        if (!config.killsoundEnabled) return;
        PlayKillSound(config);
        m_lastSilentSound = now;
    } else {
        if (!config.hitsoundEnabled) return;
        PlayHitSound(config);
        m_lastSilentSound = now;
    }
}

bool HitSound::PopEvent(HitEvent& out) {
    if (m_events.empty()) return false;
    out = m_events.front();
    m_events.pop_front();
    return true;
}

void HitSound::PlayHitSound(const Config& config) {
    if (!config.hitsoundPath.empty() && PlayCustomFile(config.hitsoundPath, config.hitsoundVolume)) return;
    PlayBuiltIn(false, config.hitsoundVolume);
}

void HitSound::PlayKillSound(const Config& config) {
    if (!config.killsoundPath.empty() && PlayCustomFile(config.killsoundPath, config.killsoundVolume)) return;
    PlayBuiltIn(true, config.killsoundVolume);
}

bool HitSound::PlayCustomFile(const std::wstring& path, float volume) {
    ApplyDeviceVolume(volume);
    if (PlaySoundW(path.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT)) return true;
    RestoreDeviceVolume();
    return false;
}

void HitSound::PlayBuiltIn(bool kill, float volume) {
    volume = std::clamp(volume, 0.0f, 1.0f);
    std::vector<unsigned char>& wave = kill ? m_killWave : m_hitWave;
    float& built = kill ? m_killWaveVolume : m_hitWaveVolume;

    // The device volume is only ever raised for custom files, so restore it before a built-in.
    RestoreDeviceVolume();

    if (wave.empty() || std::fabs(built - volume) > 0.01f) {
        StopPlayback();  // never rebuild a buffer the mixer may still be reading
        if (kill) {
            BuildWave(wave, volume, {{0.0f, 880.0f}, {0.07f, 1320.0f}}, 0.16f);
        } else {
            BuildWave(wave, volume, {{0.0f, 1500.0f}}, 0.05f);
        }
        built = volume;
    }

    PlaySoundA(reinterpret_cast<const char*>(wave.data()), nullptr,
               SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void HitSound::ApplyDeviceVolume(float volume) {
    if (!m_deviceVolumeSaved) {
        m_deviceVolumeSaved = waveOutGetVolume(nullptr, &m_savedDeviceVolume) == MMSYSERR_NOERROR;
    }
    const float clamped = std::clamp(volume, 0.0f, 1.0f);
    const DWORD level = static_cast<DWORD>(clamped * 0xFFFF);
    waveOutSetVolume(nullptr, (level << 16) | level);
}

void HitSound::RestoreDeviceVolume() {
    if (!m_deviceVolumeSaved) return;
    waveOutSetVolume(nullptr, m_savedDeviceVolume);
    m_deviceVolumeSaved = false;
}

void HitSound::StopPlayback() { PlaySoundW(nullptr, nullptr, SND_PURGE); }

void HitSound::Shutdown() {
    if (m_shutdown) return;
    m_shutdown = true;
    StopPlayback();
    RestoreDeviceVolume();
    m_hitWave.clear();
    m_hitWave.shrink_to_fit();
    m_killWave.clear();
    m_killWave.shrink_to_fit();
    m_hitWaveVolume = -1.0f;
    m_killWaveVolume = -1.0f;
    m_samples.clear();
    m_events.clear();
}
