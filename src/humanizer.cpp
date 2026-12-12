#include "humanizer.hpp"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kPi = 3.14159265f;

float Distance(float ax, float ay, float bx, float by) {
    const float dx = bx - ax;
    const float dy = by - ay;
    return std::sqrt(dx * dx + dy * dy);
}

// Minimum-jerk: the velocity profile a human reaching movement follows (bell shaped, zero
// acceleration at both ends). It is what makes the pull start gently, peak, and settle without a
// visible kink at the target.
float MinimumJerk(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t * (10.0f + t * (-15.0f + 6.0f * t));
}

float CubicBezier(float p0, float p1, float p2, float p3, float t) {
    const float u = 1.0f - t;
    return u * u * u * p0 + 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t * p3;
}

bool Finite(float x, float y) {
    return std::isfinite(x) && std::isfinite(y);
}

}  // namespace

float Humanizer::FittsDurationMs(float distance) {
    return 52.0f + 96.0f * std::log2(1.0f + std::max(distance, 0.001f) / 45.0f);
}

const char* Humanizer::StyleName(int style) {
    switch (style) {
        case 0: return "straight";
        case 1: return "curved (bezier)";
        case 2: return "tracing (pursuit)";
        case 3: return "flick + settle";
        default: return "curved (bezier)";
    }
}

void Humanizer::Engage(double now, float fromX, float fromY, float toX, float toY,
                       const Settings& settings, bool applyReaction) {
    m_active = true;
    m_style = std::clamp(settings.style, 0, 3);

    m_startX = fromX;
    m_startY = fromY;
    m_posX = fromX;
    m_posY = fromY;
    m_fracX = 0.0f;
    m_fracY = 0.0f;
    m_goalX = toX;
    m_goalY = toY;

    const float dx = toX - fromX;
    const float dy = toY - fromY;
    const float distance = std::max(Distance(fromX, fromY, toX, toY), 0.001f);
    m_startDistance = distance;
    const float ux = dx / distance;
    const float uy = dy / distance;

    // Per-engagement randomness: the same target taken twice must not produce the same motion.
    const float variance = std::clamp(settings.variance, 0.0f, 1.0f);
    std::uniform_real_distribution<float> timing(1.0f - variance * 0.35f, 1.0f + variance * 0.35f);
    std::uniform_real_distribution<float> signedUnit(-1.0f, 1.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);

    // Fitts' law: movement time grows with the log of distance / target width. Clamped so a
    // 3 px nudge is not instantaneous and a 1500 px flick does not take a second.
    float durationMs = FittsDurationMs(distance) * settings.durationScale;
    if (m_style == 3) durationMs *= 0.62f;  // a flick is faster, the settle phase pays for it
    durationMs *= timing(m_rng);
    durationMs = std::clamp(durationMs, 45.0f, 1600.0f);
    m_duration = static_cast<double>(durationMs) / 1000.0;

    // Curve: offset the two control points off the straight line. The second is pushed harder than
    // the first, which is what a hand does when it arcs into a target.
    const float curve = std::clamp(settings.curve, 0.0f, 1.0f);
    float amplitude = m_style == 0 ? 0.0f : distance * curve * 0.5f;
    if (m_style == 3) amplitude *= 1.25f;
    const float sign = signedUnit(m_rng) >= 0.0f ? 1.0f : -1.0f;
    const float perpX = -uy * amplitude * sign;
    const float perpY = ux * amplitude * sign;

    m_control1X = fromX + dx * 0.33f + perpX * (0.75f + unit(m_rng) * 0.2f);
    m_control1Y = fromY + dy * 0.33f + perpY * (0.75f + unit(m_rng) * 0.2f);
    m_control2X = fromX + dx * 0.66f + perpX * (1.0f + unit(m_rng) * 0.25f);
    m_control2Y = fromY + dy * 0.66f + perpY * (1.0f + unit(m_rng) * 0.25f);

    const float overshoot = m_style == 3 ? std::max(settings.overshoot, 0.0f) : 0.0f;
    m_endX = toX + ux * overshoot;
    m_endY = toY + uy * overshoot;
    m_overShot = overshoot > 0.5f;
    m_correction = false;

    m_engageTime = now;
    m_moveStart = applyReaction ? now + std::max(settings.reactionMs, 0.0f) / 1000.0
                                : now + 0.002;
    m_lastStep = now;
    m_noisePhase = unit(m_rng) * 2.0f * kPi;
    m_noiseRate = 2.2f + unit(m_rng) * 1.6f;

    m_path.clear();
    m_stats = {};
}

bool Humanizer::Step(double now, float targetX, float targetY, float cursorX, float cursorY,
                     const Settings& settings, int& dx, int& dy) {
    dx = 0;
    dy = 0;
    if (!settings.enabled) {
        Reset();
        return false;
    }
    if (!std::isfinite(targetX) || !std::isfinite(targetY) || !std::isfinite(cursorX) ||
        !std::isfinite(cursorY)) {
        Reset();
        return false;
    }

    if (!m_active) Engage(now, cursorX, cursorY, targetX, targetY, settings, true);

    if (m_style == 2) {
        // Pursuit: the goal follows the target every tick, so a moving player is tracked
        // continuously instead of being re-acquired as a new snap.
        m_goalX = targetX;
        m_goalY = targetY;
    } else {
        const float drift = Distance(m_goalX, m_goalY, targetX, targetY);
        const float retarget = std::max(16.0f, m_startDistance * 0.3f);
        if (drift > retarget) {
            Engage(now, m_posX, m_posY, targetX, targetY, settings, false);
        }
    }

    // The cursor ends up somewhere other than planned when the user moves it or Windows clips the
    // motion at the client edge. Continue from reality instead of fighting that.
    if (Distance(m_posX, m_posY, cursorX, cursorY) > 48.0f) {
        Engage(now, cursorX, cursorY, targetX, targetY, settings, false);
    }

    if (now < m_moveStart) return false;  // reaction delay

    const float dt = static_cast<float>(std::clamp(now - m_lastStep, 0.001, 0.05));
    m_lastStep = now;

    float nextX = m_posX;
    float nextY = m_posY;

    if (m_style == 2) {
        const float tau = std::max(0.02f, 0.055f * std::clamp(settings.durationScale, 0.25f, 3.0f));
        const float alpha = 1.0f - std::exp(-dt / tau);
        nextX = m_posX + (m_goalX - m_posX) * alpha;
        nextY = m_posY + (m_goalY - m_posY) * alpha;
    } else {
        float t = m_duration > 0.0 ? static_cast<float>((now - m_moveStart) / m_duration) : 1.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        const float eased = MinimumJerk(t);
        nextX = CubicBezier(m_startX, m_control1X, m_control2X, m_endX, eased);
        nextY = CubicBezier(m_startY, m_control1Y, m_control2Y, m_endY, eased);

        // Style 3: once the flick has landed on the overshoot point, run a short, tight correction
        // back onto the real target.
        if (t >= 1.0f && !m_correction && m_overShot) {
            const float remain = Distance(nextX, nextY, targetX, targetY);
            if (remain > 1.5f) {
                Engage(now, nextX, nextY, targetX, targetY, settings, false);
                m_overShot = false;
                m_correction = true;
                m_duration = std::max(m_duration * 0.55, 0.045);
            }
        }
    }

    if (settings.tremor > 0.0f) {
        const float phase = static_cast<float>(now) * (2.0f * kPi * m_noiseRate) + m_noisePhase;
        std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
        const float amplitude = std::clamp(settings.tremor, 0.0f, 20.0f);
        nextX += std::sin(phase) * amplitude * 0.6f + noise(m_rng) * amplitude * 0.35f;
        nextY += std::cos(phase * 0.83f) * amplitude * 0.6f + noise(m_rng) * amplitude * 0.35f;
    }

    if (!Finite(nextX, nextY)) {
        Reset();
        return false;
    }

    float stepX = nextX - m_posX;
    float stepY = nextY - m_posY;
    const float length = std::sqrt(stepX * stepX + stepY * stepY);
    const float maxStep = std::max(settings.maxSpeed, 50.0f) * dt;
    if (length > maxStep && length > 0.0f) {
        stepX *= maxStep / length;
        stepY *= maxStep / length;
    }

    m_fracX += stepX;
    m_fracY += stepY;
    int outX = static_cast<int>(std::lround(m_fracX));
    int outY = static_cast<int>(std::lround(m_fracY));
    m_fracX -= static_cast<float>(outX);
    m_fracY -= static_cast<float>(outY);
    m_posX += static_cast<float>(outX);
    m_posY += static_cast<float>(outY);

    if (m_path.size() < 900) {
        PathPoint point;
        point.x = m_posX;
        point.y = m_posY;
        point.error = Distance(m_posX, m_posY, targetX, targetY);
        point.timeMs = static_cast<float>((now - m_engageTime) * 1000.0);
        m_path.push_back(point);
    }

    dx = outX;
    dy = outY;
    return outX != 0 || outY != 0;
}

void Humanizer::Reset() {
    if (!m_active) return;
    m_active = false;

    Stats stats;
    if (!m_path.empty()) {
        stats.available = true;
        stats.samples = static_cast<int>(m_path.size());
        float sum = 0.0f;
        int inside = 0;
        bool responseSet = false;
        for (const PathPoint& point : m_path) {
            sum += point.error;
            if (point.error <= kHitRadius) {
                ++inside;
                if (!responseSet) {
                    stats.responseMs = point.timeMs;
                    responseSet = true;
                }
            }
        }
        stats.avgErrorPx = sum / static_cast<float>(m_path.size());
        stats.onTargetPct = 100.0f * static_cast<float>(inside) / static_cast<float>(m_path.size());
        if (!responseSet) stats.responseMs = -1.0f;
    }
    m_stats = stats;
}

std::vector<Humanizer::PathPoint> Humanizer::Preview(const Settings& settings, float distance,
                                                    float durationSeconds) {
    Humanizer preview;
    preview.m_rng.seed(0x5eed1234u);

    Settings copy = settings;
    copy.enabled = true;
    if (durationSeconds > 0.0f) copy.durationScale = 1.0f;

    float target = std::max(distance, 1.0f);
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    double now = 0.0;
    constexpr double dt = 1.0 / 240.0;

    for (int i = 0; i < 720; ++i) {  // 3 s at 240 Hz is longer than any planned pull
        int dx = 0;
        int dy = 0;
        preview.Step(now, target, 0.0f, cursorX, cursorY, copy, dx, dy);
        cursorX += static_cast<float>(dx);
        cursorY += static_cast<float>(dy);
        now += dt;

        if (!preview.m_path.empty() &&
            Distance(cursorX, cursorY, target, 0.0f) <= 1.0f && now > preview.m_moveStart) {
            break;
        }
    }
    return preview.m_path;
}
