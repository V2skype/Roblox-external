#pragma once

#include "config.hpp"
#include "game.hpp"

#include <deque>

struct ImDrawList;

// Bullet tracers for silent-aim hits. The reference silent loop draws one line from the camera to
// the target whenever the pinned target's health drops, so the player can see the redirected shot
// land where the silent aim sent it rather than where the crosshair pointed. Each line is a
// world-space segment: it is projected every frame, so it stays attached to the spot it was fired
// at while the camera moves, and fades out over kLifetimeSeconds.
//
// The queue is bounded (kMaxTracers) and entries expire on Tick, so a long session cannot grow it.
class BulletTracers {
public:
    // `origin` is the camera world position at the hit, `target` the world-space aim point.
    void Add(const Vec3& origin, const Vec3& target, double now);
    // Ages out expired tracers and records the clock Draw() formats its fade against.
    void Tick(double now);
    void Draw(ImDrawList* draw, const Game& game, const Config& config, float width,
              float height) const;
    void Clear() { m_tracers.clear(); }

private:
    static constexpr double kLifetimeSeconds = 0.45;
    static constexpr std::size_t kMaxTracers = 64;

    struct Tracer {
        Vec3 start;  // two studs in front of the camera, like a muzzle offset
        Vec3 end;    // the target's aim point
        double at = 0.0;
    };

    std::deque<Tracer> m_tracers;
    double m_now = 0.0;
};
