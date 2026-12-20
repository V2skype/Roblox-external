#pragma once

#include "config.hpp"
#include "events.hpp"
#include "game.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

// Damage detection and hit/kill audio.
//
// An external cannot see the server's hit result, so a health drop is attributed to us only when
// the shot could physically have reached that character: on a click the module ray-casts along the
// camera axis (the direction the client actually fires) and remembers the nearest character whose
// measured AABB the ray enters. A drop is reported only for that model, and only inside a short
// window around the shot. Damage another player deals to somebody the ray does not cross is
// therefore ignored, which removes the old screen-space over-report.
//
// State is a per-model map holding the last health sample and the time it was taken. A sample older
// than one second is treated as a fresh baseline (the entity list churned, so the two values are not
// comparable), and entries not observed for two seconds are dropped. An entry is also dropped when
// the character reaches zero health, so a respawned model never inherits the body's old health.
//
// Events are pushed to a 64-entry queue the app drains every frame; past 64 the oldest is dropped.
// Events are produced even when both sounds are off, because the hit marker, the toast feed and the
// kill counter consume the same queue and gate themselves. Only playback is gated on config.
//
// Volume: PlaySound has no per-sound volume. A configured file is played with
// PlaySoundA(SND_FILENAME) and the configured volume is applied with waveOutSetVolume, which is
// device-wide; the previous device volume is saved before the first such call and restored on
// Shutdown and before any synthesised sound plays. The built-in click and double click are generated
// as 16-bit PCM mono 44.1 kHz WAV data with the volume already baked into the samples, so they never
// touch the device volume. If a configured file cannot be started, the built-in sound plays instead.
class HitSound {
public:
    HitSound();
    ~HitSound();

    HitSound(const HitSound&) = delete;
    HitSound& operator=(const HitSound&) = delete;

    // Samples every tracked character once per frame. `now` is the app's seconds clock and must be
    // monotonic; the same value is used for the staleness windows. The cursor is in the same
    // client-space pixels the overlay draws in; pass cursorValid = false when it is not in the
    // client area, in which case no shot is attributed.
    void Tick(Game& game, const Config& config, double now, float cursorX, float cursorY,
              float width, float height, bool cursorValid);

    // Records a hit that the silent aim path observed on its pinned target. Silent aim fires off
    // the camera axis, so the camera-ray attribution in Tick cannot see these shots; the silent
    // path reports the health drop here instead, and the event flows into the same queue for the
    // hit marker while the sounds honour hitsoundEnabled / killsoundEnabled with the 50 ms
    // debounce the reference silent loop uses.
    void NoteSilentHit(const Config& config, const HitEvent& event);

    // Removes the oldest queued event. Returns false when the queue is empty.
    bool PopEvent(HitEvent& out);

    // Stops playback, restores the device volume, frees the generated WAV buffers and clears all
    // state. Safe to call more than once; the module starts working again on the next Tick.
    void Shutdown();

private:
    struct Sample {
        float health = 0.0f;
        double at = 0.0;
    };

    // Identity of a character for the health map. The Model address is stable for the life of the
    // character; Humanoid and root part are only ever used to fill a gap if Model is unreadable.
    static uintptr_t KeyOf(const Entity& entity);
    static bool HealthPlausible(const Entity& entity);

    void Observe(const Config& config, const Entity& entity, double now, bool firingWindow);

    // Model under the cursor right now, proven against that character's projected box. Returns 0
    // when nothing is aimed at.
    uintptr_t AimedModel(const Game& game, float cursorX, float cursorY, float width,
                         float height) const;

    void PlayHitSound(const Config& config);
    void PlayKillSound(const Config& config);
    bool PlayCustomFile(const std::wstring& path, float volume);
    void PlayBuiltIn(bool kill, float volume);
    void ApplyDeviceVolume(float volume);
    void RestoreDeviceVolume();
    static void StopPlayback();

    std::unordered_map<uintptr_t, Sample> m_samples;
    std::deque<HitEvent> m_events;

    // Generated WAV images. Kept alive for as long as playback may still reference them: they are
    // only rebuilt after PlaySound has been stopped, and only freed in Shutdown after the same stop.
    std::vector<unsigned char> m_hitWave;
    std::vector<unsigned char> m_killWave;
    float m_hitWaveVolume = -1.0f;
    float m_killWaveVolume = -1.0f;

    double m_lastFireTime = -1.0e9;
    DWORD m_lastSilentSound = 0;  // GetTickCount of the last silent-aim hit sound, 50 ms debounce
    bool m_wasHeld = false;
    uintptr_t m_fireModel = 0;  // model the crosshair was on when the current burst started
    DWORD m_savedDeviceVolume = 0;
    bool m_deviceVolumeSaved = false;
    bool m_shutdown = false;
};
