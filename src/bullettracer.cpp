#include "bullettracer.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace {

bool Finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

}  // namespace

void BulletTracers::Add(const Vec3& origin, const Vec3& target, double now) {
    if (!Finite(origin) || !Finite(target) || !std::isfinite(now)) return;
    Vec3 direction{target.x - origin.x, target.y - origin.y, target.z - origin.z};
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y +
                                   direction.z * direction.z);
    if (!(length > 0.05f) || !std::isfinite(length)) return;

    // The reference loop starts its tracer two studs in front of the camera, so the line reads as
    // leaving a muzzle instead of converging on the eye.
    const float scale = 2.0f / length;
    Tracer tracer;
    tracer.start = Vec3{origin.x + direction.x * scale, origin.y + direction.y * scale,
                        origin.z + direction.z * scale};
    tracer.end = target;
    tracer.at = now;
    if (m_tracers.size() >= kMaxTracers) m_tracers.pop_front();
    m_tracers.push_back(tracer);
}

void BulletTracers::Tick(double now) {
    if (!std::isfinite(now)) return;
    m_now = now;
    while (!m_tracers.empty() && now - m_tracers.front().at > kLifetimeSeconds) {
        m_tracers.pop_front();
    }
}

void BulletTracers::Draw(ImDrawList* draw, const Game& game, const Config& config, float width,
                         float height) const {
    if (draw == nullptr || m_tracers.empty()) return;
    if (!std::isfinite(width) || !std::isfinite(height) || width < 32.0f || height < 32.0f) return;
    if (!game.Status().viewUsable) return;

    const int rgb = std::clamp(config.silentTracerColor, 0, 0xFFFFFF);
    const int red = (rgb >> 16) & 0xFF;
    const int green = (rgb >> 8) & 0xFF;
    const int blue = rgb & 0xFF;
    const float thickness = std::clamp(config.silentTracerThickness, 1.0f, 6.0f);

    for (const Tracer& tracer : m_tracers) {
        const double age = m_now - tracer.at;
        if (age < 0.0 || age > kLifetimeSeconds) continue;
        const float fade = 1.0f - static_cast<float>(age / kLifetimeSeconds);
        const int alpha = std::clamp(static_cast<int>(std::lround(fade * 235.0f)), 0, 255);
        if (alpha <= 3) continue;

        float sx = 0.0f;
        float sy = 0.0f;
        float ex = 0.0f;
        float ey = 0.0f;
        if (!game.WorldToScreen(tracer.start, width, height, sx, sy)) continue;
        if (!game.WorldToScreen(tracer.end, width, height, ex, ey)) continue;
        if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(ex) || !std::isfinite(ey)) {
            continue;
        }

        draw->AddLine(ImVec2(sx, sy), ImVec2(ex, ey), IM_COL32(0, 0, 0, alpha / 2),
                      thickness + 2.0f);
        draw->AddLine(ImVec2(sx, sy), ImVec2(ex, ey), IM_COL32(red, green, blue, alpha),
                      thickness);
    }
}
