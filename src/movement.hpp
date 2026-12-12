#pragma once

#include "config.hpp"
#include "game.hpp"

#include <cstdint>

struct MoveKeys {
    bool forward = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
};

class Movement {
public:
    void Tick(Game& game, const Config& config, const MoveKeys& keys, double now, bool writesAllowed);
    void Shutdown(Game& game);

private:
    bool m_speedActive = false;
    uintptr_t m_speedHumanoid = 0;
    float m_originalSpeed = 0.0f;
    double m_lastSpeedWrite = -1.0;
    // Method last applied to WalkSpeed, so switching Velocity -> Position rolls the write back
    // instead of leaving a modified WalkSpeed behind.
    int m_speedMethodApplied = 0;
    double m_lastTick = -1.0;

    bool m_flyActive = false;
    uintptr_t m_flyHumanoid = 0;
    double m_lastPlatformWrite = -1.0;
    double m_lastFlyTick = -1.0;
    bool m_evaluateStateMachine = true;  // original value, restored on disable
    bool m_flyStateWritten = false;
};
