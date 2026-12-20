#pragma once

#include "config.hpp"
#include "game.hpp"
#include "movement.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

// Free camera. Detaches the Roblox camera (CameraType -> 6 Scriptable, CameraSubject -> 0) and
// writes the whole 12-float Camera CFrame (rotation at Camera+0xC0, translation at Camera+0xE4)
// from WASD / Space / Ctrl and raw mouse movement. On release the saved CFrame, CameraType and
// CameraSubject are written back.
//
// Layout verified live on build version-c1f9d027352b4852, 2026-12-20:
//   _probe/probe_camera_cframe.py   - Camera+0xC0 is row-major 3x3 (col0 right, col1 up,
//                                     col2 = -look), Camera+0xE4 is the translation; both match
//                                     the view-matrix eye/axes.
//   _probe/probe_camera_write.py    - a write to +0xE4 moved the rendered view matrix; restored.
//   _probe/probe_camera_rotation.py - a known yaw matrix at +0xC0 produced the matching view axes.
// The detach is the same one Aimbot's camera-teleport mode (CameraStep) already uses.
//
// Mouse look reads relative mouse movement through a message-only window and RIDEV_INPUTSINK so it
// works while the game holds the cursor. The radians-per-pixel constant is our own tuning, not a
// game value; the client's mouse sensitivity setting is not read.
class Freecam {
public:
    Freecam();
    ~Freecam();
    Freecam(const Freecam&) = delete;
    Freecam& operator=(const Freecam&) = delete;

    // `writesAllowed` = target resolved, build matches, write access, not preview.
    // `lookAllowed` = Roblox is the foreground window, no keybind is capturing and the menu is
    //   closed. Mouse deltas, movement keys and the teleport key are only consumed while it is
    //   true; collected deltas are dropped otherwise.
    // `teleportPressed` is a one-tick edge from the "Teleport on click" key.
    void Tick(Game& game, const Config& config, const MoveKeys& keys, bool writesAllowed,
              bool lookAllowed, bool teleportPressed, double now);
    void Shutdown(Game& game);

    bool Active() const { return m_active; }
    const std::string& Note() const { return m_note; }

private:
    struct Frame {
        float m[12]{};  // row-major 3x3 rotation, then translation
    };
    struct Shared {
        std::mutex mutex;
        bool active = false;
        uintptr_t address = 0;  // Camera + CameraRotation
        float frame[12]{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    void Worker();
    bool Activate(Game& game, double now);
    void Release(Game& game, bool restore);
    void Publish(const Frame& frame);
    void DrainMouse(long& dx, long& dy);

    std::atomic<Game*> m_game{nullptr};
    std::thread m_worker;
    std::atomic<bool> m_stop{false};
    std::atomic<HWND> m_hwnd{nullptr};
    Shared m_shared;
    std::atomic<long> m_mouseDx{0};
    std::atomic<long> m_mouseDy{0};

    bool m_active = false;
    uintptr_t m_camera = 0;
    Frame m_savedFrame;
    unsigned char m_savedType = 0;
    uint64_t m_savedSubject = 0;
    Vec3 m_position{};
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    double m_lastTick = -1.0;
    // Character lock during freecam: the root primitive position held at the value it had when
    // the lock was taken.
    uintptr_t m_lockPrimitive = 0;
    Vec3 m_lockedPosition{};
    std::string m_note = "off";
};
