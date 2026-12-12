#include "radar.hpp"

#include "friends.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr float kMargin = 12.0f;
constexpr float kDotRadius = 3.0f;

bool Finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// Camera yaw derived from the view matrix, in radians. Row 3 of the measured matrix is
// (forward, -forward.eye), so the camera looks along +(m12, m13, m14).
float CameraYaw(const float* viewMatrix) {
    const float forwardX = viewMatrix[12];
    const float forwardZ = viewMatrix[14];
    if (!std::isfinite(forwardX) || !std::isfinite(forwardZ)) return 0.0f;
    if (std::fabs(forwardX) < 1e-5f && std::fabs(forwardZ) < 1e-5f) return 0.0f;
    return std::atan2(forwardX, forwardZ);
}

}  // namespace

void DrawRadar(ImDrawList* draw, const Game& game, const Config& config, const Friends* friends,
               float width, float height) {
    if (draw == nullptr || !config.radarEnabled) return;

    const GameStatus& status = game.Status();
    if (!status.resolved) return;

    const float size = std::clamp(config.radarSize, 80.0f, 600.0f);
    const float range = std::max(config.radarRange, 20.0f);
    if (width < size + kMargin * 2.0f || height < size + kMargin * 2.0f) return;

    const ImVec2 topLeft(width - size - kMargin, height - size - kMargin);
    const ImVec2 bottomRight(topLeft.x + size, topLeft.y + size);
    const ImVec2 centre(topLeft.x + size * 0.5f, topLeft.y + size * 0.5f);

    draw->AddRectFilled(topLeft, bottomRight, IM_COL32(0x0B, 0x0B, 0x0E, 205), 6.0f);
    draw->AddRect(topLeft, bottomRight, IM_COL32(0x2F, 0x2F, 0x33, 235), 6.0f, 0, 1.0f);

    // Range rings + cardinals.
    const ImU32 ringColor = IM_COL32(0x2A, 0x2A, 0x2E, 200);
    for (int ring = 1; ring <= 3; ++ring) {
        const float radius = size * 0.5f * (static_cast<float>(ring) / 3.0f);
        draw->AddCircle(centre, radius, ringColor, 48, 1.0f);
    }
    draw->AddLine(ImVec2(centre.x, topLeft.y + 4.0f), ImVec2(centre.x, bottomRight.y - 4.0f), ringColor, 1.0f);
    draw->AddLine(ImVec2(topLeft.x + 4.0f, centre.y), ImVec2(bottomRight.x - 4.0f, centre.y), ringColor, 1.0f);

    const float yaw = config.radarRotate && status.viewUsable ? CameraYaw(status.viewMatrix) : 0.0f;
    const float cosYaw = std::cos(-yaw);
    const float sinYaw = std::sin(-yaw);
    const float scale = (size * 0.5f) / range;

    Vec3 originPoint{};
    bool haveOrigin = false;
    for (const Entity& entity : game.Entities()) {
        if (entity.isLocal && Finite(entity.center)) {
            originPoint = entity.center;
            haveOrigin = true;
            break;
        }
    }
    if (!haveOrigin) originPoint = status.cameraPosition;

    // Local player marker first so it sits under the dots.
    draw->AddCircleFilled(centre, 3.5f, IM_COL32(0xF0, 0xF0, 0xF0, 255));

    for (const Entity& entity : game.Entities()) {
        if (entity.isLocal || entity.model == 0 || !entity.valid) continue;
        if (!Finite(entity.center)) continue;

        const float dx = entity.center.x - originPoint.x;
        const float dz = entity.center.z - originPoint.z;
        const float rangeSq = dx * dx + dz * dz;
        if (!std::isfinite(rangeSq)) continue;

        // Screen space: x right, y down. With radarRotate the world delta is rotated so the
        // camera forward points up the panel.
        const float rx = dx * cosYaw - dz * sinYaw;
        const float rz = dx * sinYaw + dz * cosYaw;
        const float px = centre.x + rx * scale;
        const float py = centre.y - rz * scale;

        const bool outside = rangeSq > range * range;
        const ImVec2 position(std::clamp(px, topLeft.x + 6.0f, bottomRight.x - 6.0f),
                              std::clamp(py, topLeft.y + 6.0f, bottomRight.y - 6.0f));

        const bool dead = !(entity.health > 0.0f);
        ImU32 color = IM_COL32(0xE8, 0x5C, 0x5C, 255);
        if (friends != nullptr && !entity.name.empty() && friends->IsFriend(entity.name)) {
            color = IM_COL32(0x5C, 0xD3, 0x9B, 255);
        } else if (status.localTeamKnown && status.localTeam != 0 && entity.teamKnown && entity.team != 0 &&
                   entity.team == status.localTeam) {
            color = IM_COL32(0xE8, 0xB4, 0x5C, 255);
        }

        if (dead) {
            draw->AddCircle(position, kDotRadius, color, 12, 1.2f);
        } else if (outside) {
            // Clamped targets become a triangle pointing outward, so a full radar still reads.
            const ImVec2 dir(px - centre.x, py - centre.y);
            const float length = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            if (length > 1.0f) {
                const ImVec2 unit(dir.x / length, dir.y / length);
                const ImVec2 tip(position);
                const ImVec2 a(tip.x - unit.x * 5.0f - unit.y * 3.0f, tip.y - unit.y * 5.0f + unit.x * 3.0f);
                const ImVec2 b(tip.x - unit.x * 5.0f + unit.y * 3.0f, tip.y - unit.y * 5.0f - unit.x * 3.0f);
                draw->AddTriangleFilled(tip, a, b, color);
            }
        } else {
            draw->AddCircleFilled(position, kDotRadius, color);
        }
    }

    // Range label.
    char label[32];
    std::snprintf(label, sizeof(label), "%.0f studs", range);
    draw->AddText(ImVec2(topLeft.x + 8.0f, topLeft.y + 6.0f), IM_COL32(0x9A, 0x9A, 0xA2, 255), label);
}
