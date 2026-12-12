#pragma once

#include "config.hpp"
#include "game.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

// Silent aim, external.
//
// Roblox builds the shot direction from the Camera CFrame, so this writes the rotation block at
// Camera+CameraRotation to face the target, holds it just long enough for the client to sample it,
// then writes the exact saved bytes back. The camera script cannot win the race because
// CameraType is pinned to 6 (Scriptable) with CameraSubject cleared for the same window.
//
// The write/hold/restore runs on its own thread that polls the fire button at ~1 ms. The overlay
// tick only chooses the target and publishes it; it never blocks. Doing this from the tick would
// be too late: the client processes the click on its own schedule, so the aimed rotation has to
// already be in memory when it does. Each press opens one window; holding the button re-opens one
// window per `silentIntervalMs` so automatic weapons stay covered.
//
// This is a client-side aim. A game whose server raycasts from the character will still reject a
// shot that passed through geometry; nothing in an external tool can change that.
class SilentAim {
public:
    SilentAim() = default;
    ~SilentAim();

    // Chooses the target and publishes it. `allowed` is false while the menu is open or write
    // access is missing.
    void Tick(Game& game, const Config& config, HWND window, bool allowed);

    // Stops the worker and drops the published target. Must run while the Game (and its process
    // handle) is still alive.
    void Shutdown();

    // Short human-readable state for the panel ("armed on x (42 px)", "no target in fov", ...).
    std::string State() const;

    // Number of aimed shot windows applied since start-up.
    unsigned long Windows() const { return m_windows.load(std::memory_order_relaxed); }

private:
    struct Shot {
        bool active = false;
        uintptr_t workspace = 0;  // re-read CurrentCamera from here before every write
        uintptr_t camera = 0;
        Vec3 origin;  // camera world position from the published frame
        Vec3 point;   // world-space aim point, already predicted
        int chance = 100;
        int holdMs = 20;
        int intervalMs = 60;
    };

    void EnsureWorker(HANDLE process);
    void WorkerLoop();
    void ApplyWindow(const Shot& shot);
    void Publish(bool active, uintptr_t workspace, uintptr_t camera, const Vec3& origin,
                 const Vec3& point, const Config& config);
    void PublishIdle();
    void SetState(const std::string& text);

    void UpdateTracks(const Game& game, double now);
    Vec3 PredictPoint(const Vec3& point, uintptr_t model, float percent) const;

    HANDLE m_process = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_run{false};
    std::atomic<unsigned long> m_windows{0};

    mutable std::mutex m_mutex;
    Shot m_shot;
    std::string m_state = "idle";

    // Prediction tracks. Main thread only; the worker gets the already-predicted point.
    struct Track {
        Vec3 lastPosition;
        double lastTime = -1.0;
        Vec3 velocity;
    };
    std::unordered_map<uintptr_t, Track> m_tracks;
    double m_lastTrackUpdate = -1.0;
};
