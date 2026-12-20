#pragma once

#include "config.hpp"
#include "game.hpp"

#include <cstddef>
#include <cstdint>

// Humanoid writers for the Movement card's jump controls:
//   Jump Enabled + Jump Power  -> Humanoid.JumpPower (0x19C, live 50 on c1f9d027352b4852)
//   Float + Height             -> Humanoid.HipHeight (0x188, live 2.0; Skid-Hub dump 0.751.0.7511594):
//                                 raises the height the root part floats above the floor
//   Inf Jump                   -> Humanoid.Jump (0x1D4, live 0; bool request flag): re-asserted while
//                                 Space is held so the client keeps requesting jumps on landing
//
// JumpPower is re-asserted at a slow cadence (the humanoid only re-derives it at state changes) and
// restored on disable/respawn/shutdown. HipHeight is saved once and restored the same way.
//
// Neither write has a Check field to mirror (WalkSpeed has Humanoid.WalkSpeedCheck at 0x39C; no
// umbrella equivalent is in the dump for JumpPower/HipHeight), so nothing here has been confirmed
// against a server in game. Config::jumpEnabled defaults to false.
class Jump {
public:
    // spaceDown must already be gated on the game window being foreground by the caller.
    void Tick(Game& game, const Config& config, double now, bool writesAllowed, bool spaceDown);
    void Shutdown(Game& game);

private:
    // Best-effort restore to a humanoid that GameStatus no longer reports as current.
    static void RestoreHumanoid(Game& game, uintptr_t humanoid, uintptr_t offset, const void* value,
                                std::size_t size);

    // JumpPower slice.
    bool m_active = false;
    uintptr_t m_humanoid = 0;
    float m_originalPower = 0.0f;
    double m_lastWrite = -1.0;

    // Float (HipHeight) slice.
    bool m_floatActive = false;
    uintptr_t m_floatHumanoid = 0;
    float m_originalHipHeight = 0.0f;
    double m_lastFloatWrite = -1.0;

    // Inf Jump state: the humanoid last written and whether the flag was raised.
    uintptr_t m_infJumpHumanoid = 0;
    double m_lastInfJump = -1.0;
};
