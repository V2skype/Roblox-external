#pragma once

#include "config.hpp"
#include "game.hpp"

#include <cstdint>

// Humanoid.JumpPower writer, shaped after Movement's WalkSpeed slice: cache the humanoid, read the
// engine value once, re-assert the configured value at a slow cadence, restore on disable.
//
// This build exposes no JumpPowerCheck field. WalkSpeed has one (Humanoid+0x39C, written in lockstep
// because Walkspeed alone gets the client kicked); no equivalent offset exists for JumpPower in
// offsets_roblox.hpp. The write below therefore has nothing to mirror and is unverified in game,
// which is why Config::jumpEnabled defaults to false.
class Jump {
public:
    void Tick(Game& game, const Config& config, double now, bool writesAllowed);
    void Shutdown(Game& game);

private:
    // Best-effort restore to a humanoid that GameStatus no longer reports as current.
    static void RestoreHumanoid(Game& game, uintptr_t humanoid, float original);

    bool m_active = false;
    uintptr_t m_humanoid = 0;
    float m_originalPower = 0.0f;
    double m_lastWrite = -1.0;
};
