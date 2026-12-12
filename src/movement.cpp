#include "movement.hpp"

#include "offsets_roblox.hpp"

#include <algorithm>
#include <cmath>

namespace {

float HorizontalLength(float x, float z) {
    return std::sqrt(x * x + z * z);
}

}  // namespace

void Movement::Tick(Game& game, const Config& config, const MoveKeys& keys, double now, bool writesAllowed) {
    const GameStatus& status = game.Status();

    // Every write below goes to an address resolved on an earlier tick. Both the Humanoid and the
    // root primitive can be freed under us by a respawn, and a velocity Vector3 written into the
    // page that replaced them corrupts an unrelated object: the client then hard-asserts with
    // "Reference count corrupt" (its own log line) and closes. Validated once per tick, before any
    // of those addresses is used.
    const bool humanoidLive = status.humanoidValid && game.HumanoidIsLive(status.humanoid);
    const bool primitiveLive = status.flyReady && game.PrimitiveIsLive(status.primitive);

    if (!writesAllowed) {
        if (m_speedActive && status.humanoidValid && status.humanoid == m_speedHumanoid &&
            humanoidLive) {
            game.WriteTagged(Game::WriteTag::Speed, status.humanoid + RbxOffsets::HumanoidWalkSpeed,
                             &m_originalSpeed, sizeof(m_originalSpeed));
        }
        m_speedActive = false;

        if (m_flyActive && status.humanoidValid && status.humanoid == m_flyHumanoid && humanoidLive) {
            const unsigned char evaluate = m_evaluateStateMachine ? 1 : 0;
            const unsigned char platformStand = 0;
            game.WriteTagged(Game::WriteTag::Fly,
                             status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, &evaluate, 1);
            game.WriteTagged(Game::WriteTag::Fly,
                             status.humanoid + RbxOffsets::HumanoidPlatformStand, &platformStand, 1);
            if (primitiveLive) {
                const Vec3 zero{};
                game.WriteTagged(Game::WriteTag::Fly, status.primitive + RbxOffsets::PrimitiveVelocity,
                                 &zero, sizeof(zero));
            }
        }
        m_flyActive = false;
        m_flyStateWritten = false;
        return;
    }

    // Time step for the Position method, and the horizontal heading shared by Slippery and
    // Position. The heading is the engine's own MoveDirection when live, otherwise the character
    // basis from WASD, which is exactly how fly steers.
    const float dt = m_lastTick < 0.0
                         ? 0.0f
                         : static_cast<float>(std::clamp(now - m_lastTick, 0.0, 0.1));
    m_lastTick = now;

    Vec3 heading{};
    if (status.moveDirectionLive) {
        heading.x = status.moveDirection.x;
        heading.z = status.moveDirection.z;
    } else {
        const float moveForward = (keys.forward ? 1.0f : 0.0f) - (keys.back ? 1.0f : 0.0f);
        const float moveRight = (keys.right ? 1.0f : 0.0f) - (keys.left ? 1.0f : 0.0f);
        heading.x = status.forward.x * moveForward + status.right.x * moveRight;
        heading.z = status.forward.z * moveForward + status.right.z * moveRight;
    }
    const float headingLength = HorizontalLength(heading.x, heading.z);
    if (headingLength > 1.0f) {
        heading.x /= headingLength;
        heading.z /= headingLength;
    }

    // ---- Speed, method from the reference tool (Velocity / Position / Slippery) ----------
    const int speedMethod = std::clamp(config.speedMethod, 0, 2);
    if (config.speedEnabled) {
        if (speedMethod == 0) {
            if (humanoidLive) {
                if (!m_speedActive || m_speedHumanoid != status.humanoid) {
                    m_originalSpeed = status.walkSpeed;
                    m_speedHumanoid = status.humanoid;
                    m_speedActive = true;
                    m_lastSpeedWrite = -1.0;
                }
                if (m_lastSpeedWrite < 0.0 || now - m_lastSpeedWrite > 0.1 ||
                    std::fabs(status.walkSpeed - config.speedValue) > 0.01f) {
                    game.WriteTagged(Game::WriteTag::Speed,
                                     status.humanoid + RbxOffsets::HumanoidWalkSpeed,
                                     &config.speedValue, sizeof(config.speedValue));
                    if (config.syncWalkSpeedCheck) {
                        game.WriteTagged(Game::WriteTag::Speed,
                                         status.humanoid + RbxOffsets::HumanoidWalkSpeedCheck,
                                         &config.speedValue, sizeof(config.speedValue));
                    }
                    m_lastSpeedWrite = now;
                }
            }
            m_speedMethodApplied = 0;
        } else {
            // Leaving the WalkSpeed method: put the original value back once, so switching to
            // Position or Slippery does not keep a modified WalkSpeed on the character.
            if (m_speedMethodApplied == 0 && m_speedActive && humanoidLive &&
                status.humanoid == m_speedHumanoid) {
                game.WriteTagged(Game::WriteTag::Speed,
                                 status.humanoid + RbxOffsets::HumanoidWalkSpeed, &m_originalSpeed,
                                 sizeof(m_originalSpeed));
                if (config.syncWalkSpeedCheck) {
                    game.WriteTagged(Game::WriteTag::Speed,
                                     status.humanoid + RbxOffsets::HumanoidWalkSpeedCheck,
                                     &m_originalSpeed, sizeof(m_originalSpeed));
                }
            }
            m_speedActive = false;
            m_speedMethodApplied = speedMethod;

            if (speedMethod == 2) {
                // Slippery: drive the assembly along the move direction and leave WalkSpeed
                // untouched, so the character keeps the engine's own momentum.
                if (primitiveLive) {
                    Vec3 velocity{};
                    if (game.Read(status.primitive + RbxOffsets::PrimitiveVelocity, velocity)) {
                        velocity.x = heading.x * config.speedValue;
                        velocity.z = heading.z * config.speedValue;
                        game.WriteTagged(Game::WriteTag::Speed,
                                         status.primitive + RbxOffsets::PrimitiveVelocity, &velocity,
                                         sizeof(velocity));
                    }
                }
            } else if (headingLength > 0.01f && dt > 0.0f) {
                // Position: translate the root primitive each tick instead of changing Walkspeed.
                if (primitiveLive) {
                    Vec3 position{};
                    if (game.Read(status.primitive + RbxOffsets::PrimitivePosition, position) &&
                        std::isfinite(position.x) && std::isfinite(position.y) &&
                        std::isfinite(position.z)) {
                        position.x += heading.x * config.speedValue * dt;
                        position.z += heading.z * config.speedValue * dt;
                        game.WriteTagged(Game::WriteTag::Speed,
                                         status.primitive + RbxOffsets::PrimitivePosition, &position,
                                         sizeof(position));
                    }
                }
            }
        }
    } else if (m_speedActive) {
        if (humanoidLive && status.humanoid == m_speedHumanoid) {
            game.WriteTagged(Game::WriteTag::Speed, status.humanoid + RbxOffsets::HumanoidWalkSpeed,
                             &m_originalSpeed, sizeof(m_originalSpeed));
            if (config.syncWalkSpeedCheck) {
                game.WriteTagged(Game::WriteTag::Speed,
                                 status.humanoid + RbxOffsets::HumanoidWalkSpeedCheck,
                                 &m_originalSpeed, sizeof(m_originalSpeed));
            }
        }
        m_speedActive = false;
        m_speedMethodApplied = 0;
    }

    // ---- Fly -------------------------------------------------------------
    if (config.flyEnabled) {
        if (humanoidLive && primitiveLive) {
            if (!m_flyActive || m_flyHumanoid != status.humanoid) {
                m_flyHumanoid = status.humanoid;
                m_flyActive = true;
                m_lastPlatformWrite = -1.0;
                m_lastFlyTick = -1.0;
                m_flyStateWritten = false;
                unsigned char evaluate = 1;
                if (game.Read(status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, evaluate)) {
                    m_evaluateStateMachine = evaluate != 0;
                }
            }
            // Re-writing these flags every frame resets the assembly velocity before the
            // solver consumes it (measured live). Set them once, then only re-assert if the
            // engine put them back, checked at a slow interval.
            if (!m_flyStateWritten || now - m_lastPlatformWrite > 0.5) {
                unsigned char evaluate = 1;
                unsigned char platform = 0;
                const bool stale =
                    !game.Read(status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, evaluate) ||
                    evaluate != 0 ||
                    !game.Read(status.humanoid + RbxOffsets::HumanoidPlatformStand, platform) ||
                    platform != 1;
                if (!m_flyStateWritten || stale) {
                    const unsigned char off = 0;
                    const unsigned char on = 1;
                    game.WriteTagged(Game::WriteTag::Fly,
                                     status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, &off, 1);
                    game.WriteTagged(Game::WriteTag::Fly,
                                     status.humanoid + RbxOffsets::HumanoidPlatformStand, &on, 1);
                }
                m_flyStateWritten = true;
                m_lastPlatformWrite = now;
            }

            Vec3 heading;
            if (status.moveDirectionLive) {
                // Humanoid.MoveDirection is the engine's world-space answer to "where is the
                // player pushing", already rotated by the camera. Using it avoids having to
                // reconstruct a camera basis, which this build does not expose (Camera.Position
                // and Camera.Rotation are unresolved) and which the character's own facing is
                // not a substitute for: the body keeps its last heading under PlatformStand.
                heading.x = status.moveDirection.x;
                heading.z = status.moveDirection.z;
            } else {
                const float moveForward = (keys.forward ? 1.0f : 0.0f) - (keys.back ? 1.0f : 0.0f);
                const float moveRight = (keys.right ? 1.0f : 0.0f) - (keys.left ? 1.0f : 0.0f);
                heading.x = status.forward.x * moveForward + status.right.x * moveRight;
                heading.z = status.forward.z * moveForward + status.right.z * moveRight;
            }

            const float length = HorizontalLength(heading.x, heading.z);
            if (length > 1.0f) {
                heading.x /= length;
                heading.z /= length;
            }

            const float vertical = (keys.up ? 1.0f : 0.0f) - (keys.down ? 1.0f : 0.0f);

            // Velocity: the solver consumes AssemblyLinearVelocity each step and then zeroes it,
            // so it must be re-applied every frame (which this tick already does).
            const Vec3 velocity{
                heading.x * config.flySpeed,
                vertical * config.flySpeed,
                heading.z * config.flySpeed,
            };
            const Vec3 zero{};
            if (std::clamp(config.flyMethod, 0, 1) == 1) {
                // Position: move the root translation directly. PlatformStand is already set, so
                // the assembly solver is not steering; the velocity is still zeroed so the two
                // methods cannot add up into double speed when you switch between them.
                game.WriteTagged(Game::WriteTag::Fly,
                                 status.primitive + RbxOffsets::PrimitiveVelocity, &zero, sizeof(zero));
                if (dt > 0.0f) {
                    Vec3 position{};
                    if (game.Read(status.primitive + RbxOffsets::PrimitivePosition, position) &&
                        std::isfinite(position.x) && std::isfinite(position.y) &&
                        std::isfinite(position.z)) {
                        position.x += velocity.x * dt;
                        position.y += velocity.y * dt;
                        position.z += velocity.z * dt;
                        game.WriteTagged(Game::WriteTag::Fly,
                                         status.primitive + RbxOffsets::PrimitivePosition, &position,
                                         sizeof(position));
                    }
                }
            } else {
                game.WriteTagged(Game::WriteTag::Fly,
                                 status.primitive + RbxOffsets::PrimitiveVelocity, &velocity,
                                 sizeof(velocity));
                game.WriteTagged(Game::WriteTag::Fly,
                                 status.primitive + RbxOffsets::PrimitiveAngularVelocity, &zero,
                                 sizeof(zero));
            }
        }
    } else if (m_flyActive) {
        if (humanoidLive && status.humanoid == m_flyHumanoid) {
            const unsigned char evaluate = m_evaluateStateMachine ? 1 : 0;
            const unsigned char platformStand = 0;
            game.WriteTagged(Game::WriteTag::Fly,
                             status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, &evaluate, 1);
            game.WriteTagged(Game::WriteTag::Fly,
                             status.humanoid + RbxOffsets::HumanoidPlatformStand, &platformStand, 1);
            if (primitiveLive) {
                const Vec3 zero{};
                game.WriteTagged(Game::WriteTag::Fly, status.primitive + RbxOffsets::PrimitiveVelocity,
                                 &zero, sizeof(zero));
            }
        }
        m_flyActive = false;
        m_flyStateWritten = false;
    }
}

void Movement::Shutdown(Game& game) {
    const GameStatus& status = game.Status();
    if (m_speedActive && status.humanoidValid && status.humanoid == m_speedHumanoid &&
        game.HumanoidIsLive(status.humanoid)) {
        game.WriteTagged(Game::WriteTag::Speed, status.humanoid + RbxOffsets::HumanoidWalkSpeed,
                         &m_originalSpeed, sizeof(m_originalSpeed));
    }
    if (m_flyActive && status.humanoidValid && status.humanoid == m_flyHumanoid &&
        game.HumanoidIsLive(status.humanoid)) {
        const unsigned char evaluate = m_evaluateStateMachine ? 1 : 0;
        const unsigned char platformStand = 0;
        game.WriteTagged(Game::WriteTag::Fly,
                         status.humanoid + RbxOffsets::HumanoidEvaluateStateMachine, &evaluate, 1);
        game.WriteTagged(Game::WriteTag::Fly, status.humanoid + RbxOffsets::HumanoidPlatformStand,
                         &platformStand, 1);
        if (status.flyReady && game.PrimitiveIsLive(status.primitive)) {
            const Vec3 zero{};
            game.WriteTagged(Game::WriteTag::Fly, status.primitive + RbxOffsets::PrimitiveVelocity,
                             &zero, sizeof(zero));
        }
    }
    m_speedActive = false;
    m_flyActive = false;
    m_flyStateWritten = false;
}
