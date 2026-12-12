#pragma once

#include "config.hpp"
#include "game.hpp"

#include <windows.h>

#include <string>

// "Target hovering" from the reference menu's Character tab.
//
// While it is on, the cursor is walked toward the character nearest to the cursor inside
// `hoverRadius` pixels, a few pixels per tick (`hoverSpeed`). It is a soft pull, not an aimbot:
// it never snaps to the point, never writes camera memory, and stops the moment the target dies,
// leaves the radius, the window loses focus, the menu opens or the aim key is held (the aimbot
// owns the cursor then, and two writers would fight each other).
//
// Target selection is "Closest To Mouse", the method the reference menu shows: the aim point of
// each character is projected to the screen and the nearest one inside the radius wins.
class Hover {
public:
    void Tick(Game& game, const Config& config, HWND window, bool running, bool menuOpen);

    const char* StateName() const { return m_state.c_str(); }

    // Screen point of the current hover target, for the display circle. False when there is none.
    bool TargetScreenPoint(float& x, float& y) const {
        if (!m_hasTarget) return false;
        x = m_screenX;
        y = m_screenY;
        return true;
    }

private:
    bool m_hasTarget = false;
    float m_screenX = 0.0f;
    float m_screenY = 0.0f;
    std::string m_state = "off";
};
