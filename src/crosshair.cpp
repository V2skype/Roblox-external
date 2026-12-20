#include "crosshair.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kPi = 3.14159265358979f;

bool Finite(float value) { return std::isfinite(value); }

ImU32 Rgb(int rgb, int alpha) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, alpha);
}

// Every stroke is drawn twice: the outline is `thickness` px wider, which leaves half of it on
// each side and keeps the shape readable over sky and white surfaces. A thickness of 0 draws the
// plain stroke, which is what the panel's 0 setting asks for.
void OutlinedLine(ImDrawList* draw, const ImVec2& from, const ImVec2& to, ImU32 color,
                  float thickness, ImU32 outline, float outlineExtra) {
    if (outlineExtra > 0.0f) {
        draw->AddLine(from, to, outline, thickness + outlineExtra);
    }
    draw->AddLine(from, to, color, thickness);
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
    // arm length leaves nothing to draw in the styles that use it.
    const float gap = std::max(config.crosshairGap, 0.0f);
    const float size = std::max(config.crosshairSize, 0.0f);

    const ImU32 color = Rgb(std::clamp(config.crosshairColor, 0, 0xFFFFFF), 255);
    const ImU32 outline = Rgb(std::clamp(config.crosshairOutlineColor, 0, 0xFFFFFF), 220);
    const ImU32 dotColor = Rgb(std::clamp(config.crosshairDotColor, 0, 0xFFFFFF), 255);
    const float outlineExtra = std::clamp(config.crosshairOutlineThickness, 0.0f, 8.0f);
    const float dotRadius = std::clamp(config.crosshairDotRadius, 0.5f, 12.0f);

    const ImVec2 center(centerX, centerY);
    const int style = std::clamp(config.crosshairStyle, 0, 3);

    switch (style) {
        case 1:  // dot only
            break;
        case 2: {  // ring: the gap is the inner radius, the arm length the ring thickness
            const float radius = gap + size * 0.5f;
            const float thickness = std::max(size * 0.5f, 1.0f);
            if (outlineExtra > 0.0f) {
                draw->AddCircle(center, radius, outline, 0, thickness + outlineExtra);
            }
            draw->AddCircle(center, radius, color, 0, thickness);
            break;
        }
        case 3: {  // segmented ring, rotating: "segments" dashes with equal gaps
            const int segments = std::clamp(config.crosshairSegments, 3, 24);
            const float radius = std::max(gap + size * 0.5f, 2.0f);
            const float thickness = std::max(size * 0.5f, 1.0f);
            // Rotation is time based so the speed is degrees per second regardless of the frame
            // rate, and it is driven by the overlay's own clock (no game state involved).
            const float speed = std::clamp(config.crosshairRotationSpeed, -720.0f, 720.0f);
            const float base = static_cast<float>(ImGui::GetTime()) * speed * (kPi / 180.0f);
            const float step = 2.0f * kPi / static_cast<float>(segments);
            for (int index = 0; index < segments; ++index) {
                const float start = base + step * static_cast<float>(index);
                const float end = start + step * 0.6f;
                if (outlineExtra > 0.0f) {
                    draw->PathArcTo(center, radius, start, end, 10);
                    draw->PathStroke(outline, 0, thickness + outlineExtra);
                }
                draw->PathArcTo(center, radius, start, end, 10);
                draw->PathStroke(color, 0, thickness);
            }
            break;
        }
        default: {  // four-arm cross, the style this tool always drew
            if (size <= 0.0f) break;
            const float armEnd = gap + size;
            OutlinedLine(draw, ImVec2(center.x, center.y - gap), ImVec2(center.x, center.y - armEnd),
                         color, 2.0f, outline, outlineExtra);
            OutlinedLine(draw, ImVec2(center.x, center.y + gap), ImVec2(center.x, center.y + armEnd),
                         color, 2.0f, outline, outlineExtra);
            OutlinedLine(draw, ImVec2(center.x - gap, center.y), ImVec2(center.x - armEnd, center.y),
                         color, 2.0f, outline, outlineExtra);
            OutlinedLine(draw, ImVec2(center.x + gap, center.y), ImVec2(center.x + armEnd, center.y),
                         color, 2.0f, outline, outlineExtra);
            break;
        }
    }

    if (config.crosshairDot && style != 1) {
        if (outlineExtra > 0.0f) {
            draw->AddCircleFilled(center, dotRadius + outlineExtra * 0.5f, outline);
        }
        draw->AddCircleFilled(center, dotRadius, dotColor);
    } else if (style == 1) {
        // Style 1 is the dot, drawn from the dot settings so it is visually the same element.
        if (outlineExtra > 0.0f) {
            draw->AddCircleFilled(center, dotRadius + outlineExtra * 0.5f, outline);
        }
        draw->AddCircleFilled(center, dotRadius, dotColor);
    }
}
