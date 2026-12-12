#pragma once

#include <cstdint>
#include <random>
#include <vector>

// Curved, human-shaped mouse movement for the aimbot's mouse mode.
//
// Everything here is pure math over screen pixels: no Win32 calls, no game state. That is
// deliberate, because a moved cursor cannot be inspected after the fact; the path this class
// plans is recorded and drawn in the menu so the shape can be checked without a game session.
//
// Styles:
//   0 straight  - a single eased pull, no curve (the pre-humanizer behaviour)
//   1 curved    - cubic Bezier with a per-engagement control offset, minimum-jerk timing
//   2 tracing   - critically damped pursuit for a target that keeps moving (no snap)
//   3 flick     - fast curved flick that lands short, then a short correction
//
// All distances are client pixels, all times are seconds from a caller-supplied monotonic clock.
class Humanizer {
public:
    struct Settings {
        bool enabled = false;
        int style = 1;           // 0..3, see the file comment
        float curve = 0.35f;     // 0..1, perpendicular control offset as a fraction of distance
        float tremor = 1.0f;     // px, low-frequency hand noise added to the planned point
        float overshoot = 0.0f;  // px past the target before the correction (style 3)
        float reactionMs = 0.0f; // delay before the first movement after the target is taken
        float variance = 0.35f;  // 0..1, per-engagement randomness in duration and curve sign
        float maxSpeed = 1400.0f;// px/s cap on a single step's travel
        float durationScale = 1.0f;  // >1 slower, <1 faster (Fitts time multiplier)
    };

    struct PathPoint {
        float x = 0.0f;
        float y = 0.0f;
        float error = 0.0f;  // distance to the target when this point was planned
        float timeMs = 0.0f; // milliseconds since the engagement started
    };

    struct Stats {
        bool available = false;
        float responseMs = 0.0f;   // first point within kHitRadius of the target
        float avgErrorPx = 0.0f;
        float onTargetPct = 0.0f;  // share of points inside kHitRadius
        int samples = 0;
    };

    static constexpr float kHitRadius = 14.0f;

    static const char* StyleName(int style);

    // Fitts' law movement time for a pull of `distance` px, in milliseconds before the duration
    // scale and the per-engagement randomness are applied. Public so the aim test can turn a
    // measured settle time into the durationScale that reproduces it.
    static float FittsDurationMs(float distance);

    // Plans one step towards (targetX, targetY) from the real cursor position. Returns true and
    // fills dx/dy when a movement should be sent this tick. A false return with no error state
    // simply means "nothing to do yet" (reaction delay, already on target).
    bool Step(double now, float targetX, float targetY, float cursorX, float cursorY,
              const Settings& settings, int& dx, int& dy);

    // Ends the current engagement and finalises its stats. Safe to call every tick; it only does
    // work while an engagement is open.
    void Reset();

    bool Active() const { return m_active; }
    const std::vector<PathPoint>& Path() const { return m_path; }
    Stats LastStats() const { return m_stats; }

    // Plans a full path without touching a cursor, for the menu preview. Returns points in
    // relative-to-start coordinates so the caller can fit them into any canvas.
    static std::vector<PathPoint> Preview(const Settings& settings, float distance,
                                          float durationSeconds = 0.0f);

private:
    void Engage(double now, float fromX, float fromY, float toX, float toY,
                const Settings& settings, bool applyReaction);

    bool m_active = false;
    int m_style = 1;

    float m_startX = 0.0f;
    float m_startY = 0.0f;
    float m_control1X = 0.0f;
    float m_control1Y = 0.0f;
    float m_control2X = 0.0f;
    float m_control2Y = 0.0f;
    float m_endX = 0.0f;  // overshoot endpoint of the current phase
    float m_endY = 0.0f;
    float m_goalX = 0.0f;  // the real target for this engagement
    float m_goalY = 0.0f;

    float m_posX = 0.0f;  // planned position, advanced by the steps we hand out
    float m_posY = 0.0f;
    float m_fracX = 0.0f;  // sub-pixel remainder so small steps are not lost to rounding
    float m_fracY = 0.0f;

    float m_startDistance = 1.0f;
    double m_engageTime = 0.0;
    double m_moveStart = 0.0;
    double m_lastStep = 0.0;
    double m_duration = 0.12;  // seconds for the main pull
    bool m_correction = false;
    bool m_overShot = false;

    std::vector<PathPoint> m_path;
    Stats m_stats;

    std::mt19937 m_rng{0x5eed1234u};
    float m_noisePhase = 0.0f;
    float m_noiseRate = 3.0f;
};
