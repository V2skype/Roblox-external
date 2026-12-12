#include "jump.hpp"

#include "offsets_roblox.hpp"

#include <cmath>

namespace {

// Re-assert interval for JumpPower. The humanoid only re-derives JumpPower at state changes, so a
// per-frame write buys nothing and keeps a long-lived window in which the client value disagrees
// with whatever the server expects.
constexpr double kJumpWriteInterval = 0.25;

// Humanoid.JumpPower is a 0..1000 property. A read outside that span (or a non-finite one) means
// the address no longer describes a humanoid, and such a value must never be stored as the
// original or written back.
constexpr float kMinPlausibleJumpPower = 0.0f;
constexpr float kMaxPlausibleJumpPower = 1000.0f;

bool PlausibleJumpPower(float value) {
    return std::isfinite(value) && value >= kMinPlausibleJumpPower && value <= kMaxPlausibleJumpPower;
}

}  // namespace

void Jump::RestoreHumanoid(Game& game, uintptr_t humanoid, float original) {
    // Called when the cached humanoid is not the one GameStatus reports (respawn, place change).
    // The object may already have been released by the engine, so the write is only attempted while
    // it still answers a plausible JumpPower read; a freed or reused block fails that check far more
    // often than not, which keeps this from being a blind write into recycled memory.
    if (humanoid == 0 || !PlausibleJumpPower(original)) {
        return;
    }

    float current = 0.0f;
    if (!game.Read(humanoid + RbxOffsets::HumanoidJumpPower, current)) {
        return;
    }
    if (!PlausibleJumpPower(current)) {
        return;
    }
    if (std::fabs(current - original) < 0.0001f) {
        return;
    }
    game.WriteTagged(Game::WriteTag::Jump, humanoid + RbxOffsets::HumanoidJumpPower, &original,
                     sizeof(original));
}

void Jump::Tick(Game& game, const Config& config, double now, bool writesAllowed) {
    const GameStatus& status = game.Status();

    if (!writesAllowed) {
        if (m_active && m_humanoid != 0) {
            if (status.humanoidValid && status.humanoid == m_humanoid &&
                game.HumanoidIsLive(status.humanoid)) {
                game.WriteTagged(Game::WriteTag::Jump,
                                 status.humanoid + RbxOffsets::HumanoidJumpPower, &m_originalPower,
                                 sizeof(m_originalPower));
            } else {
                RestoreHumanoid(game, m_humanoid, m_originalPower);
            }
        }
        m_active = false;
        m_humanoid = 0;
        m_lastWrite = -1.0;
        return;
    }

    // An implausible config value is treated exactly like "feature off": nothing is written, and an
    // active write from an earlier valid value is undone rather than left in place.
    if (!config.jumpEnabled || !PlausibleJumpPower(config.jumpPower)) {
        if (m_active) {
            if (m_humanoid != 0) {
                if (status.humanoidValid && status.humanoid == m_humanoid &&
                    game.HumanoidIsLive(status.humanoid)) {
                    game.WriteTagged(Game::WriteTag::Jump,
                                     status.humanoid + RbxOffsets::HumanoidJumpPower, &m_originalPower,
                                     sizeof(m_originalPower));
                } else {
                    RestoreHumanoid(game, m_humanoid, m_originalPower);
                }
            }
            m_active = false;
            m_humanoid = 0;
            m_lastWrite = -1.0;
        }
        return;
    }

    if (!status.humanoidValid || status.humanoid == 0) {
        // No humanoid this tick. The cache is kept so a momentary status gap does not orphan the
        // original value, and nothing is written to a pointer that cannot be confirmed.
        return;
    }

    if (!m_active || m_humanoid != status.humanoid) {
        // Humanoid changed: put the previous object back before taking the new one over.
        if (m_active && m_humanoid != 0) {
            RestoreHumanoid(game, m_humanoid, m_originalPower);
        }

        float engineValue = 0.0f;
        if (!game.Read(status.humanoid + RbxOffsets::HumanoidJumpPower, engineValue) ||
            !PlausibleJumpPower(engineValue)) {
            // Without a trustworthy "before" value there would be nothing to restore later, so the
            // slice stays inactive instead of writing blind.
            m_active = false;
            m_humanoid = 0;
            m_lastWrite = -1.0;
            return;
        }

        m_originalPower = engineValue;
        m_humanoid = status.humanoid;
        m_active = true;
        m_lastWrite = -1.0;
    }

    if (game.HumanoidIsLive(status.humanoid) &&
        (m_lastWrite < 0.0 || now - m_lastWrite >= kJumpWriteInterval)) {
        // WalkSpeed is mirrored into Humanoid.WalkSpeedCheck (+0x39C) in lockstep because writing
        // Walkspeed alone gets the client kicked. There is no JumpPowerCheck field on this build, so
        // this write has no local echo and cannot be kept in sync with any server-side check: it is
        // unverified in game and may be kickable, which is why the feature is off by default.
        game.WriteTagged(Game::WriteTag::Jump, status.humanoid + RbxOffsets::HumanoidJumpPower,
                         &config.jumpPower, sizeof(config.jumpPower));
        m_lastWrite = now;
    }
}

void Jump::Shutdown(Game& game) {
    if (m_active && m_humanoid != 0) {
        const GameStatus& status = game.Status();
        if (status.humanoidValid && status.humanoid == m_humanoid &&
            game.HumanoidIsLive(status.humanoid)) {
            game.WriteTagged(Game::WriteTag::Jump,
                             status.humanoid + RbxOffsets::HumanoidJumpPower, &m_originalPower,
                             sizeof(m_originalPower));
        } else {
            RestoreHumanoid(game, m_humanoid, m_originalPower);
        }
    }
    m_active = false;
    m_humanoid = 0;
    m_lastWrite = -1.0;
}
