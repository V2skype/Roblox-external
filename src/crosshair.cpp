#include "crosshair.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace {

// 2 px arms with a dark outline drawn under them: the outline is 2 px wider, which leaves 1 px
// of black on each side. That is what keeps the cross readable over sky and white surfaces.
constexpr float kArmThickness = 2.0f;
constexpr float kOutlineExtra = 2.0f;
constexpr float kDotRadius = 1.5f;
constexpr float kDotOutline = 1.0f;
constexpr ImU32 kOutlineColor = IM_COL32(0, 0, 0, 200);

bool Finite(float value) { return std::isfinite(value); }

void OutlinedLine(ImDrawList* draw, const ImVec2& from, const ImVec2& to, ImU32 color) {
    draw->AddLine(from, to, kOutlineColor, kArmThickness + kOutlineExtra);
    draw->AddLine(from, to, color, kArmThickness);
}

}  // namespace

void DrawCrosshair(ImDrawList* draw, const Config& config, float centerX, float centerY,
                   float width, float height) {
    if (draw == nullptr || !config.crosshairEnabled) return;
    if (!Finite(centerX) || !Finite(centerY) || !Finite(width) || !Finite(height)) return;
    if (!Finite(config.crosshairGap) || !Finite(config.crosshairSize)) return;
    if (width <= 0.0f || height <= 0.0f) return;
    if (centerX < 0.0f || centerY < 0.0f || centerX > width || centerY > height) return;

    // Negative gap would fold the arms over the centre, so it reads as no gap; a non-positive
    // arm length leaves nothing to draw.
    const float gap = std::max(config.crosshairGap, 0.0f);
    const float size = config.crosshairSize;
    if (size <= 0.0f) return;

    const int rgb = std::clamp(config.crosshairColor, 0, 0xFFFFFF);
    const ImU32 color = IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);

    const ImVec2 center(centerX, centerY);
    const float armEnd = gap + size;

    OutlinedLine(draw, ImVec2(center.x, center.y - gap), ImVec2(center.x, center.y - armEnd), color);
    OutlinedLine(draw, ImVec2(center.x, center.y + gap), ImVec2(center.x, center.y + armEnd), color);
    OutlinedLine(draw, ImVec2(center.x - gap, center.y), ImVec2(center.x - armEnd, center.y), color);
    OutlinedLine(draw, ImVec2(center.x + gap, center.y), ImVec2(center.x + armEnd, center.y), color);

    draw->AddCircleFilled(center, kDotRadius + kDotOutline, kOutlineColor);
    draw->AddCircleFilled(center, kDotRadius, color);
}
