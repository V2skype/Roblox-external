#pragma once

#include "config.hpp"
#include "friends.hpp"
#include "game.hpp"

#include <windows.h>

#include <cstdint>
#include <string>

// Screen-space triggerbot, ported from the maple base's non-ray path.
//
// Each tick it projects one body part of every eligible entity through the engine view matrix and
// asks whether that point lands inside `triggerFovPx` of the cursor. A target that stays there for
// `triggerDelayMs` gets one left-click pair; `triggerCooldownMs` spaces clicks apart. With a
// `triggerReleaseMs` the pair becomes a down, a hold and an up, and the button is released on
// stand-down as well as on the timer.
//
// Only the view matrix is used for aiming, because this build cannot read the camera CFrame
// (Camera.Position/Rotation are 0x0 in the dump), so a camera-relative ray test is not
// reproducible here. Everything is revalidated on every tick — resolved game, held key, focus,
// alive and non-local target — and both mouse events are always sent as one SendInput array, so no
// button can be left down.
//
// StateName() returns the last decision of the state machine for the panel; it is a plain
// const char* owned by the instance, never null.
class Trigger {
public:
    void Tick(Game& game, const Config& config, HWND window, bool running, double now,
              const Friends& friends);

    const char* StateName() const { return m_state.c_str(); }

private:
    // Loses the current target and restarts the pre-click delay on the next one. Always releases a
    // held button, so no path can leave the left mouse down.
    void StandDown(const char* reason);
    // Sends the left-up for a press that is still held. Safe to call when nothing is held.
    void Release();

    std::string m_state = "disabled";

    // Identity of the entity the delay is being counted for. Addresses survive within a scan and
    // change when the same player is rebuilt, which is exactly the "target changed" signal we want;
    // none of these pointers is dereferenced here.
    uintptr_t m_targetKey = 0;
    double m_targetSince = 0.0;

    double m_lastClick = -1.0e9;
    bool m_hasClicked = false;

    // Press held for trigger_release_ms: down at m_pressedAt, up once that window has passed.
    bool m_held = false;
    double m_pressedAt = 0.0;
};
