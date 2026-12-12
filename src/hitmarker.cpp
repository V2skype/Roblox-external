#include "hitmarker.hpp"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace {

constexpr double kLifetime = 0.45;      // seconds a marker and its damage number stay up
constexpr std::size_t kMaxMarkers = 32;
constexpr float kEdgePadding = 2.0f;    // pixels kept clear of the client rect border

constexpr float kTickGap = 4.0f;        // pixels from the anchor to the inner end of a tick
constexpr float kTickLength = 11.0f;    // pixels per tick at hitmarkerScale 1
constexpr float kTickThickness = 2.0f;
constexpr float kKillLengthScale = 1.5f;
constexpr float kKillExtraThickness = 0.9f;
constexpr float kTextOffset = 6.0f;     // gap between the ticks and the damage number
constexpr float kTextRise = 40.0f;      // pixels the number climbs over the lifetime

const ImU32 kHitColor = IM_COL32(232, 64, 58, 255);
const ImU32 kKillColor = IM_COL32(255, 96, 78, 255);
const ImU32 kKillAccent = IM_COL32(255, 244, 232, 255);
const ImU32 kTextColor = IM_COL32(240, 240, 246, 255);
const ImU32 kOutline = IM_COL32(0, 0, 0, 255);

// Four cardinals and four diagonals at one pixel: enough for a solid dark rim at 16 px text.
const ImVec2 kTextOutlineOffsets[8] = {
    ImVec2(-1.0f, 0.0f), ImVec2(1.0f, 0.0f),  ImVec2(0.0f, -1.0f), ImVec2(0.0f, 1.0f),
    ImVec2(-1.0f, -1.0f), ImVec2(1.0f, -1.0f), ImVec2(-1.0f, 1.0f), ImVec2(1.0f, 1.0f),
};

ImU32 WithAlpha(ImU32 color, float alpha) {
    const float clamped = std::clamp(alpha, 0.0f, 1.0f);
    const ImU32 channel = static_cast<ImU32>(clamped * 255.0f + 0.5f);
    return (color & ~IM_COL32_A_MASK) | (channel << IM_COL32_A_SHIFT);
}

// Damage text: "-12" for a hit, "KILL" for a kill that carried no measurable damage. Anything
// under half a point rounds to zero and would read as noise, so the tick pair alone marks it.
void BuildLabel(float damage, bool killed, char* out, std::size_t size) {
    if (out == nullptr || size == 0) return;
    const float bounded = std::isfinite(damage) ? std::min(damage, 100000.0f) : 0.0f;
    const long rounded = std::lround(bounded);
    if (rounded > 0) {
        std::snprintf(out, size, "-%ld", rounded);
    } else if (killed) {
        std::snprintf(out, size, "KILL");
    } else {
        out[0] = '\0';
    }
}

void DrawTickSet(ImDrawList* draw, const ImVec2& centre, float gap, float length, float thickness,
                 ImU32 color) {
    // Four short strokes on the diagonals, deliberately not touching the crosshair centre.
    constexpr float kDiagonal = 0.70710678f;
    constexpr float kDirections[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f},
                                         {-1.0f, 1.0f}, {1.0f, 1.0f}};
    for (const auto& direction : kDirections) {
        const ImVec2 axis(direction[0] * kDiagonal, direction[1] * kDiagonal);
        const ImVec2 inner(centre.x + axis.x * gap, centre.y + axis.y * gap);
        const ImVec2 outer(inner.x + axis.x * length, inner.y + axis.y * length);
        draw->AddLine(inner, outer, color, thickness);
    }
}

float ClampAxis(float value, float low, float high) {
    // A client area too small for the whole marker cannot fit it; centre instead of letting the
    // clamp bounds cross, and rely on the pushed clip rect for the hard guarantee.
    if (!(low <= high)) return 0.5f * (low + high);
    return std::clamp(value, low, high);
}

}  // namespace

void HitMarker::Push(const HitEvent& event) {
    const float damage = std::isfinite(event.damage) ? std::max(0.0f, event.damage) : 0.0f;
    // A zero-damage event is only worth showing when it was the killing blow.
    if (damage <= 0.0f && !event.killed) return;

    while (m_markers.size() >= kMaxMarkers) m_markers.pop_front();

    Marker marker;
    marker.spawn = -1.0;
    marker.damage = damage;
    marker.killed = event.killed;
    marker.model = event.model;
    m_markers.push_back(marker);
}

void HitMarker::Tick(double now) {
    if (!std::isfinite(now)) return;  // keep the last good clock rather than aging against garbage
    m_now = now;

    // Stamp markers pushed since the previous tick; a clock that jumped backwards is treated the
    // same way, which keeps the ages inside [0, kLifetime).
    for (Marker& marker : m_markers) {
        if (marker.spawn < 0.0 || marker.spawn > now) marker.spawn = now;
    }

    // Push order is spawn order, so the expired ones are always at the front.
    while (!m_markers.empty() && now - m_markers.front().spawn >= kLifetime) {
        m_markers.pop_front();
    }
}

void HitMarker::Draw(ImDrawList* draw, const Game& game, const Config& config) {
    if (draw == nullptr || !config.hitmarkerEnabled) return;
    if (!std::isfinite(m_now)) return;

    ImFont* font = ImGui::GetFont();
    if (font == nullptr || font->FontSize <= 0.0f) return;

    // The overlay window is sized to the Roblox client rect, so the display size is the same space
    // the ESP projects into. It also serves as the clip rect below.
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x;
    const float height = io.DisplaySize.y;
    if (!(width > 16.0f) || !(height > 16.0f)) return;

    const float scale = std::isfinite(config.hitmarkerScale)
                            ? std::clamp(config.hitmarkerScale, 0.3f, 5.0f)
                            : 1.0f;
    const float textSize = font->FontSize * (io.FontGlobalScale > 0.0f ? io.FontGlobalScale : 1.0f);

    const float gap = kTickGap * scale;
    const float maxArm = kTickLength * kKillLengthScale * scale;
    const float thickest = (kTickThickness + kKillExtraThickness) * scale;

    draw->PushClipRect(ImVec2(0.0f, 0.0f), ImVec2(width, height), true);

    for (const Marker& marker : m_markers) {
        if (marker.spawn < 0.0) continue;  // waiting for its first Tick
        const double elapsed = m_now - marker.spawn;
        if (elapsed < 0.0 || elapsed >= kLifetime) continue;  // Tick retires these

        // Anchor on the character the damage went to. A marker without a live model is dropped:
        // drawing it at the cursor is what made the old numbers look wrong.
        const Entity* target = nullptr;
        for (const Entity& entity : game.Entities()) {
            if (entity.model != 0 && entity.model == marker.model) {
                target = &entity;
                break;
            }
        }
        if (target == nullptr) continue;

        Vec3 point = target->center;
        for (const Bone& bone : target->bones) {
            if (bone.name == "Head") {
                point = bone.position;
                break;
            }
        }
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) continue;

        float anchorX = 0.0f;
        float anchorY = 0.0f;
        if (!game.WorldToScreen(point, width, height, anchorX, anchorY)) continue;
        if (!std::isfinite(anchorX) || !std::isfinite(anchorY)) continue;

        char label[16] = {};
        BuildLabel(marker.damage, marker.killed, label, sizeof(label));

        const float fade = std::clamp(static_cast<float>(1.0 - elapsed / kLifetime), 0.0f, 1.0f);
        const float arm = marker.killed ? maxArm : kTickLength * scale;
        const float thickness = marker.killed ? thickest : kTickThickness * scale;

        ImVec2 textExtent(0.0f, textSize);
        if (label[0] != '\0') textExtent = font->CalcTextSizeA(textSize, FLT_MAX, 0.0f, label);

        const float maxBelow = gap + maxArm + thickest + 2.0f;
        const float lowY = kEdgePadding + gap + maxArm + kTextOffset + kTextRise + textExtent.y;
        const float highY = height - kEdgePadding - maxBelow;
        const ImVec2 centre(
            ClampAxis(anchorX, textExtent.x * 0.5f + kEdgePadding,
                      width - textExtent.x * 0.5f - kEdgePadding),
            ClampAxis(anchorY, lowY, highY));

        DrawTickSet(draw, centre, gap, arm, thickness + 2.0f, WithAlpha(kOutline, fade * 0.8f));
        DrawTickSet(draw, centre, gap, arm, thickness,
                    WithAlpha(marker.killed ? kKillColor : kHitColor, fade));
        if (marker.killed) {
            DrawTickSet(draw, centre, gap, arm, std::max(1.0f, thickness * 0.40f),
                        WithAlpha(kKillAccent, fade));
        }

        if (label[0] == '\0') continue;

        const float rise = (1.0f - fade) * kTextRise;
        const float x = centre.x - textExtent.x * 0.5f;
        const float y = centre.y - gap - arm - kTextOffset - textExtent.y - rise;
        const ImU32 outline = WithAlpha(kOutline, fade * 0.9f);
        const ImU32 color = WithAlpha(marker.killed ? kKillAccent : kTextColor, fade);

        for (const ImVec2& offset : kTextOutlineOffsets) {
            draw->AddText(font, textSize, ImVec2(x + offset.x, y + offset.y), outline, label);
        }
        draw->AddText(font, textSize, ImVec2(x, y), color, label);
    }

    draw->PopClipRect();
}
