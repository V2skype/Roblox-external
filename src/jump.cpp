#include "jump.hpp"

#include "offsets_roblox.hpp"

#include <cmath>
#include <cstring>

namespace {

// Re-assert interval for JumpPower. The humanoid only re-derives JumpPower at state changes, so a
// per-frame write buys nothing and keeps a long-lived window in which the client value disagrees
// with whatever the server expects.
constexpr double kJumpWriteInterval = 0.25;
// HipHeight is re-read by the engine on some state changes; 4 Hz is enough to hold a hover.
constexpr double kFloatWriteInterval = 0.25;
// Minimum gap between Humanoid.Jump requests while Space is held. One physics frame is ~16 ms;
// 30 ms avoids writing mid-step every single frame while still catching the landing step.
constexpr double kInfJumpInterval = 0.03;

// Humanoid.JumpPower is a 0..1000 property. A read outside that span (or a non-finite one) means
// the address no longer describes a humanoid, and such a value must never be stored as the
// original or written back.
constexpr float kMinPlausibleJumpPower = 0.0f;
constexpr float kMaxPlausibleJumpPower = 1000.0f;
// Humanoid.HipHeight is clamped by the engine to roughly -3..200; anything outside is not a
// HipHeight that can be restored safely.
constexpr float kMinPlausibleHipHeight = -5.0f;
constexpr float kMaxPlausibleHipHeight = 250.0f;

bool PlausibleJumpPower(float value) {
    return std::isfinite(value) && value >= kMinPlausibleJumpPower && value <= kMaxPlausibleJumpPower;
}

bool PlausibleHipHeight(float value) {
    return std::isfinite(value) && value >= kMinPlausibleHipHeight && value <= kMaxPlausibleHipHeight;
}

}  // namespace

void Jump::RestoreHumanoid(Game& game, uintptr_t humanoid, uintptr_t offset, const void* value,
                           std::size_t size) {
    // Called when the cached humanoid is not the one GameStatus reports (respawn, place change).
    // The object may already have been released by the engine, so the write is only attempted while
    // it still answers a plausible WalkSpeed read; a freed or reused block fails that check far
    // more often than not, which keeps this from being a blind write into recycled memory.
    if (humanoid == 0 || value == nullptr) return;

    float probe = 0.0f;
    if (!game.Read(humanoid + RbxOffsets::HumanoidWalkSpeed, probe) ||
        !std::isfinite(probe) || probe < 0.0f || probe > 1000.0f) {
        return;
    }
    unsigned char current[sizeof(float)]{};
    if (size > sizeof(current)) return;
    if (!game.ReadBytes(humanoid + offset, current, size)) return;
    if (std::memcmp(current, value, size) == 0) return;
    game.WriteTagged(Game::WriteTag::Jump, humanoid + offset, value, size);
}

void Jump::Tick(Game& game, const Config& config, double now, bool writesAllowed, bool spaceDown) {
    const GameStatus& status = game.Status();

    auto restorePower = [&](uintptr_t humanoid, float original) {
        if (humanoid == 0 || !PlausibleJumpPower(original)) return;
        if (status.humanoidValid && status.humanoid == humanoid &&
            game.HumanoidIsLive(status.humanoid)) {
            game.WriteTagged(Game::WriteTag::Jump, humanoid + RbxOffsets::HumanoidJumpPower,
                             &original, sizeof(original));
        } else {
            RestoreHumanoid(game, humanoid, RbxOffsets::HumanoidJumpPower, &original,
                            sizeof(original));
        }
    };
    auto restoreHip = [&](uintptr_t humanoid, float original) {
        if (humanoid == 0 || !PlausibleHipHeight(original)) return;
        if (status.humanoidValid && status.humanoid == humanoid &&
            game.HumanoidIsLive(status.humanoid)) {
            game.WriteTagged(Game::WriteTag::Jump, humanoid + RbxOffsets::HumanoidHipHeight,
                             &original, sizeof(original));
        } else {
            RestoreHumanoid(game, humanoid, RbxOffsets::HumanoidHipHeight, &original,
                            sizeof(original));
        }
    };

    if (!writesAllowed) {
        if (m_active) restorePower(m_humanoid, m_originalPower);
        if (m_floatActive) restoreHip(m_floatHumanoid, m_originalHipHeight);
        m_active = false;
        m_floatActive = false;
        m_humanoid = 0;
        m_floatHumanoid = 0;
        m_infJumpHumanoid = 0;
        m_lastWrite = -1.0;
        m_lastFloatWrite = -1.0;
        m_lastInfJump = -1.0;
        return;
    }

    const bool humanoidOk =
        status.humanoidValid && status.humanoid != 0 && game.HumanoidIsLive(status.humanoid);

    // ---- Jump Power -------------------------------------------------------------------------
    // An implausible config value is treated exactly like "feature off": nothing is written, and an
    // active write from an earlier valid value is undone rather than left in place.
    if (!config.jumpEnabled || !PlausibleJumpPower(config.jumpPower)) {
        if (m_active) {
            restorePower(m_humanoid, m_originalPower);
            m_active = false;
            m_humanoid = 0;
            m_lastWrite = -1.0;
        }
    } else if (!status.humanoidValid || status.humanoid == 0) {
        // No humanoid this tick. The cache is kept so a momentary status gap does not orphan the
        // original value, and nothing is written to a pointer that cannot be confirmed.
    } else {
        if (!m_active || m_humanoid != status.humanoid) {
            // Humanoid changed: put the previous object back before taking the new one over.
            if (m_active && m_humanoid != 0) restorePower(m_humanoid, m_originalPower);

            float engineValue = 0.0f;
            if (!game.Read(status.humanoid + RbxOffsets::HumanoidJumpPower, engineValue) ||
                !PlausibleJumpPower(engineValue)) {
                // Without a trustworthy "before" value there would be nothing to restore later,
                // so the slice stays inactive instead of writing blind.
                m_active = false;
                m_humanoid = 0;
                m_lastWrite = -1.0;
            } else {
                unsigned char useJumpPower = 1;
                if (!game.Read(status.humanoid + RbxOffsets::HumanoidUseJumpPower, useJumpPower)) {
                    useJumpPower = 1;
                }
                if (useJumpPower != 0) {
                    m_originalPower = engineValue;
                } else {
                    // UseJumpPower is off, so the client derives jump height from JumpHeight
                    // (studs) and ignores JumpPower. The slider is a power value, so the engine's
                    // own default pair (50 power <-> 7.2 studs on this build, live probe
                    // 2026-12-19) is used as the linear scale: JumpHeight = power * 7.2 / 50.
                    float engineHeight = 7.2f;
                    if (!game.Read(status.humanoid + RbxOffsets::HumanoidJumpHeight,
                                   engineHeight) ||
                        !PlausibleHipHeight(engineHeight)) {
                        engineHeight = 7.2f;
                    }
                    m_originalPower = engineHeight;
                }
                m_humanoid = status.humanoid;
                m_active = true;
                m_lastWrite = -1.0;
            }
        }

        if (m_active && humanoidOk &&
            (m_lastWrite < 0.0 || now - m_lastWrite >= kJumpWriteInterval)) {
            unsigned char useJumpPower = 1;
            if (!game.Read(status.humanoid + RbxOffsets::HumanoidUseJumpPower, useJumpPower)) {
                useJumpPower = 1;
            }
            if (useJumpPower != 0) {
                // There is no JumpPowerCheck field on this build, so this write has no local echo
                // and cannot be kept in sync with any server-side check.
                game.WriteTagged(Game::WriteTag::Jump, status.humanoid + RbxOffsets::HumanoidJumpPower,
                                 &config.jumpPower, sizeof(config.jumpPower));
            } else {
                const float height = config.jumpPower * (7.2f / 50.0f);
                if (PlausibleHipHeight(height)) {
                    game.WriteTagged(Game::WriteTag::Jump,
                                     status.humanoid + RbxOffsets::HumanoidJumpHeight, &height,
                                     sizeof(height));
                }
            }
            m_lastWrite = now;
        }
    }

    // ---- Float (HipHeight) ------------------------------------------------------------------
    if (!config.jumpFloat) {
        if (m_floatActive) {
            restoreHip(m_floatHumanoid, m_originalHipHeight);
            m_floatActive = false;
            m_floatHumanoid = 0;
            m_lastFloatWrite = -1.0;
        }
    } else if (status.humanoidValid && status.humanoid != 0) {
        if (!m_floatActive || m_floatHumanoid != status.humanoid) {
            if (m_floatActive && m_floatHumanoid != 0) {
                restoreHip(m_floatHumanoid, m_originalHipHeight);
            }
            float engineValue = 0.0f;
            if (game.Read(status.humanoid + RbxOffsets::HumanoidHipHeight, engineValue) &&
                PlausibleHipHeight(engineValue)) {
                m_originalHipHeight = engineValue;
                m_floatHumanoid = status.humanoid;
                m_floatActive = true;
                m_lastFloatWrite = -1.0;
            } else {
                m_floatActive = false;
                m_floatHumanoid = 0;
                m_lastFloatWrite = -1.0;
            }
        }
        if (m_floatActive && humanoidOk &&
            (m_lastFloatWrite < 0.0 || now - m_lastFloatWrite >= kFloatWriteInterval)) {
            const float height = std::clamp(config.jumpHeight, -3.0f, 200.0f);
            if (PlausibleHipHeight(height)) {
                game.WriteTagged(Game::WriteTag::Jump,
                                 status.humanoid + RbxOffsets::HumanoidHipHeight, &height,
                                 sizeof(height));
            }
            m_lastFloatWrite = now;
        }
    }

    // ---- Inf Jump (Humanoid.Jump while Space is held) ---------------------------------------
    // The client sets Jump on its own key press and clears it after the jump starts; writing 1
    // again while Space is held makes it request the next jump on the landing step. There is no
    // value to restore: when the write stops, the client clears Jump itself.
    if (!config.infJump || !spaceDown || !humanoidOk) {
        m_infJumpHumanoid = 0;
        m_lastInfJump = -1.0;
    } else if (m_infJumpHumanoid != status.humanoid || m_lastInfJump < 0.0 ||
               now - m_lastInfJump >= kInfJumpInterval) {
        const unsigned char on = 1;
        game.WriteTagged(Game::WriteTag::Jump, status.humanoid + RbxOffsets::HumanoidJump, &on, 1);
        m_infJumpHumanoid = status.humanoid;
        m_lastInfJump = now;
    }
}

void Jump::Shutdown(Game& game) {
    const GameStatus& status = game.Status();
    if (m_active && m_humanoid != 0) {
        if (status.humanoidValid && status.humanoid == m_humanoid &&
            game.HumanoidIsLive(status.humanoid)) {
            game.WriteTagged(Game::WriteTag::Jump,
                             status.humanoid + RbxOffsets::HumanoidJumpPower, &m_originalPower,
                             sizeof(m_originalPower));
        } else {
            RestoreHumanoid(game, m_humanoid, RbxOffsets::HumanoidJumpPower, &m_originalPower,
                            sizeof(m_originalPower));
        }
    }
    if (m_floatActive && m_floatHumanoid != 0) {
        if (status.humanoidValid && status.humanoid == m_floatHumanoid &&
            game.HumanoidIsLive(status.humanoid)) {
            game.WriteTagged(Game::WriteTag::Jump,
                             status.humanoid + RbxOffsets::HumanoidHipHeight, &m_originalHipHeight,
                             sizeof(m_originalHipHeight));
        } else {
            RestoreHumanoid(game, m_floatHumanoid, RbxOffsets::HumanoidHipHeight,
                            &m_originalHipHeight, sizeof(m_originalHipHeight));
        }
    }
    m_active = false;
    m_floatActive = false;
    m_humanoid = 0;
    m_floatHumanoid = 0;
    m_lastWrite = -1.0;
    m_lastFloatWrite = -1.0;
    m_infJumpHumanoid = 0;
    m_lastInfJump = -1.0;
}
