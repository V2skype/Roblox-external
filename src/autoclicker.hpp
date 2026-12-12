#pragma once

#include "config.hpp"

#include <windows.h>

// Hold-to-click. External, so the only input it can produce is a real left-button pair injected
// into whichever window is in front: every tick re-checks that the feature is on, the hotkey is
// held and the Roblox window is the foreground window, and both button events travel in one
// SendInput call so the button is never left pressed.
//
// The click schedule is an absolute deadline grid advanced against the caller's `now`, not a
// sleep, and never queues a burst when a frame runs longer than the click interval.
class AutoClicker {
public:
    void Tick(const Config& config, HWND window, double now);
    void Shutdown();
    int ClicksSent() const;

private:
    // Returns true once the module knows no synthetic left button is still down.
    bool ReleaseButton();
    void SendClick();
    void Reset();

    HWND m_window = nullptr;
    bool m_armed = false;
    // True only between a down this module inserted and the matching up. A dropped up leaves it
    // set so Shutdown can retry exactly one release.
    bool m_buttonHeld = false;
    int m_cps = 0;
    double m_nextClick = 0.0;
    double m_lastTick = 0.0;
    int m_clicks = 0;
};
