#include "esp.hpp"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace {

const ImU32 kOutline = IM_COL32(0, 0, 0, 190);
const ImU32 kBox = IM_COL32(232, 232, 238, 235);
const ImU32 kText = IM_COL32(240, 240, 246, 255);
const ImU32 kTextShadow = IM_COL32(0, 0, 0, 210);
const ImU32 kHealthHigh = IM_COL32(96, 214, 118, 255);
const ImU32 kHealthMid = IM_COL32(232, 196, 88, 255);
const ImU32 kHealthLow = IM_COL32(226, 96, 88, 255);

// Team palette: a known local team splits the lobby into hostile and friendly; anything the
// engine did not report about teams stays neutral grey.
const ImU32 kHostile = IM_COL32(236, 78, 78, 240);
const ImU32 kFriendly = IM_COL32(96, 214, 118, 240);
const ImU32 kNeutral = IM_COL32(200, 200, 210, 235);

// Pixel geometry only, no game data: outline inset so 2.5 px strokes stay inside the client,
// edge-arrow margin and length, and a cap so a crowded lobby cannot ring the whole screen.
constexpr float kEdgeInset = 2.0f;
constexpr float kArrowMargin = 26.0f;
constexpr float kArrowLength = 11.0f;
constexpr int kMaxOffscreenArrows = 24;
constexpr float kStudsPerMetre = 3.571f;  // same stud-to-metre constant the distance line used

// Standard R15 limb graph, then the R6 one on the same table: whichever part names the
// character assembly exposes get linked, and mixed rigs simply produce fewer lines.
struct SkeletonLink {
    const char* from;
    const char* to;
};

constexpr SkeletonLink kSkeletonLinks[] = {
    {"Head", "UpperTorso"},          {"UpperTorso", "LowerTorso"},
    {"UpperTorso", "LeftUpperArm"},  {"LeftUpperArm", "LeftLowerArm"},
    {"LeftLowerArm", "LeftHand"},    {"UpperTorso", "RightUpperArm"},
    {"RightUpperArm", "RightLowerArm"}, {"RightLowerArm", "RightHand"},
    {"LowerTorso", "LeftUpperLeg"},  {"LeftUpperLeg", "LeftLowerLeg"},
    {"LeftLowerLeg", "LeftFoot"},    {"LowerTorso", "RightUpperLeg"},
    {"RightUpperLeg", "RightLowerLeg"}, {"RightLowerLeg", "RightFoot"},
    // R6
    {"Head", "Torso"},               {"Torso", "Left Arm"},
    {"Torso", "Right Arm"},          {"Torso", "Left Leg"},
    {"Torso", "Right Leg"},
};

enum class TeamRelation { Hostile, Friendly, Neutral };

const Bone* FindBone(const Entity& entity, const char* name) {
    for (const Bone& bone : entity.bones) {
        if (bone.name == name) return &bone;
    }
    return nullptr;
}

float Length(const Vec3& value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

bool FiniteVec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

ImU32 WithAlpha(ImU32 color, int alpha) {
    const ImU32 clamped = static_cast<ImU32>(std::clamp(alpha, 0, 255));
    return (color & ~IM_COL32_A_MASK) | (clamped << IM_COL32_A_SHIFT);
}

// Config colours are stored as 0xRRGGBB with no alpha channel.
ImU32 FromRgb(int rgb, int alpha = 255) {
    const ImU32 value = static_cast<ImU32>(rgb & 0xFFFFFF);
    return IM_COL32((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF,
                    std::clamp(alpha, 0, 255));
}

// Friendly is only claimed when the local team is actually known and assigned; a zero team id
// means "no teams in this game", not "everyone is on my team".
TeamRelation RelationOf(const Entity& entity, const GameStatus& status) {
    if (!status.localTeamKnown || status.localTeam == 0) return TeamRelation::Neutral;
    if (!entity.teamKnown || entity.team == 0) return TeamRelation::Neutral;
    return entity.team == status.localTeam ? TeamRelation::Friendly : TeamRelation::Hostile;
}

ImU32 ColorForRelation(TeamRelation relation) {
    switch (relation) {
        case TeamRelation::Friendly: return kFriendly;
        case TeamRelation::Hostile: return kHostile;
        case TeamRelation::Neutral: break;
    }
    return kNeutral;
}

// A Humanoid that was never read leaves maxHealth at 0, so health then says nothing about the
// character; only a validated Humanoid reporting zero health counts as dead.
bool IsDead(const Entity& entity) {
    return entity.maxHealth > 0.0f && std::isfinite(entity.health) && entity.health <= 0.0f;
}

void ShadowedText(ImDrawList* draw, const ImVec2& position, ImU32 color, const char* text) {
    draw->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f), kTextShadow, text);
    draw->AddText(position, color, text);
}

// Text is centred on the box but clamped into the client rect, so a character at the edge gets
// its label slid inward instead of drawn onto the desktop. When `plate` is set a filled rounded
// rectangle is drawn behind the glyphs, the way the reference menu's text background reads.
void CenteredText(ImDrawList* draw, const char* text, float centerX, float y, ImU32 color,
                  float width, float height, bool plate = false, ImU32 plateColor = 0) {
    if (text == nullptr || text[0] == '\0') return;
    const ImVec2 size = ImGui::CalcTextSize(text);
    if (size.x <= 0.0f || size.x > width || size.y <= 0.0f) return;
    const float x = std::clamp(centerX - size.x * 0.5f, 0.0f, width - size.x);
    const float top = std::clamp(y, 0.0f, height - size.y);
    if (plate) {
        draw->AddRectFilled(ImVec2(x - 3.0f, top - 1.0f),
                            ImVec2(x + size.x + 3.0f, top + size.y + 1.0f), plateColor, 3.0f);
    }
    ShadowedText(draw, ImVec2(x, top), color, text);
}

// Mixes two packed colours, t = 0 gives `from`, t = 1 gives `to`.
ImU32 MixColor(ImU32 from, ImU32 to, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const auto channel = [&](int shift) {
        const float a = static_cast<float>((from >> shift) & 0xFF);
        const float b = static_cast<float>((to >> shift) & 0xFF);
        return static_cast<ImU32>(std::lround(a + (b - a) * t));
    };
    return IM_COL32(channel(IM_COL32_R_SHIFT), channel(IM_COL32_G_SHIFT),
                    channel(IM_COL32_B_SHIFT), channel(IM_COL32_A_SHIFT));
}

// Gradient text, one glyph at a time. Character lengths are read from the UTF-8 lead byte so a
// multi-byte name is not split in the middle of a code point.
void CenteredGradientText(ImDrawList* draw, const char* text, float centerX, float y,
                          ImU32 from, ImU32 to, float width, float height, bool plate = false,
                          ImU32 plateColor = 0) {
    if (text == nullptr || text[0] == '\0') return;
    const ImVec2 size = ImGui::CalcTextSize(text);
    if (size.x <= 0.0f || size.x > width || size.y <= 0.0f) return;
    const float startX = std::clamp(centerX - size.x * 0.5f, 0.0f, width - size.x);
    const float top = std::clamp(y, 0.0f, height - size.y);
    if (plate) {
        draw->AddRectFilled(ImVec2(startX - 3.0f, top - 1.0f),
                            ImVec2(startX + size.x + 3.0f, top + size.y + 1.0f), plateColor, 3.0f);
    }

    float x = startX;
    for (const char* cursor = text; *cursor != '\0';) {
        int length = 1;
        const unsigned char lead = static_cast<unsigned char>(*cursor);
        if (lead >= 0xF0) length = 4;
        else if (lead >= 0xE0) length = 3;
        else if (lead >= 0xC0) length = 2;
        char glyph[8] = {};
        for (int index = 0; index < length && cursor[index] != '\0'; ++index) glyph[index] = cursor[index];
        const float advance = ImGui::CalcTextSize(glyph).x;
        const float t = size.x > 0.0f ? (x - startX) / size.x : 0.0f;
        draw->AddText(ImVec2(x + 1.0f, top + 1.0f), kTextShadow, glyph);
        draw->AddText(ImVec2(x, top), MixColor(from, to, t), glyph);
        x += advance;
        cursor += length;
    }
}

// Liang-Barsky clip against the client rect. Returns false when the segment lies fully outside,
// in which case there is nothing legal to draw.
bool ClipSegment(float& x0, float& y0, float& x1, float& y1, float width, float height) {
    const float right = width - 1.0f;
    const float bottom = height - 1.0f;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    float enter = 0.0f;
    float leave = 1.0f;

    const auto clipEdge = [&](float p, float q) {
        if (p == 0.0f) return q >= 0.0f;
        const float r = q / p;
        if (p < 0.0f) {
            if (r > leave) return false;
            if (r > enter) enter = r;
        } else {
            if (r < enter) return false;
            if (r < leave) leave = r;
        }
        return true;
    };

    if (!clipEdge(-dx, x0 - 0.0f)) return false;
    if (!clipEdge(dx, right - x0)) return false;
    if (!clipEdge(-dy, y0 - 0.0f)) return false;
    if (!clipEdge(dy, bottom - y0)) return false;

    const float newX0 = x0 + enter * dx;
    const float newY0 = y0 + enter * dy;
    const float newX1 = x0 + leave * dx;
    const float newY1 = y0 + leave * dy;
    x0 = newX0;
    y0 = newY0;
    x1 = newX1;
    y1 = newY1;
    return true;
}

void DrawOutlinedLine(ImDrawList* draw, float ax, float ay, float bx, float by, ImU32 color,
                      float width, float height) {
    if (!ClipSegment(ax, ay, bx, by, width, height)) return;
    const ImVec2 from(ax, ay);
    const ImVec2 to(bx, by);
    draw->AddLine(from, to, kOutline, 3.0f);
    draw->AddLine(from, to, color, 1.4f);
}

void DrawFullBox(ImDrawList* draw, const ImVec2& min, const ImVec2& max, ImU32 color,
                 bool outline = true, bool glow = false) {
    if (glow) {
        draw->AddRect(ImVec2(min.x - 3.0f, min.y - 3.0f), ImVec2(max.x + 3.0f, max.y + 3.0f),
                      WithAlpha(color, 46), 4.0f, 0, 7.0f);
        draw->AddRect(ImVec2(min.x - 1.5f, min.y - 1.5f), ImVec2(max.x + 1.5f, max.y + 1.5f),
                      WithAlpha(color, 90), 2.0f, 0, 4.0f);
    }
    if (outline) {
        draw->AddRect(ImVec2(min.x - 1.0f, min.y - 1.0f), ImVec2(max.x + 1.0f, max.y + 1.0f),
                      kOutline, 0.0f, 0, 2.5f);
    }
    draw->AddRect(min, max, color, 0.0f, 0, 1.2f);
}

// Corner brackets. Arm length is a heuristic: a quarter of the shorter side, clamped so a
// distance-thin box still shows a corner instead of four full edges.
void DrawCornerBox(ImDrawList* draw, ImVec2 min, ImVec2 max, ImU32 color, bool outline = true,
                   bool glow = false) {
    const float boxWidth = max.x - min.x;
    const float boxHeight = max.y - min.y;
    if (boxWidth <= 1.0f || boxHeight <= 1.0f) return;

    const float shorter = std::min(boxWidth, boxHeight);
    const float length = std::clamp(shorter * 0.25f, 5.0f, shorter * 0.5f);

    struct Arm {
        ImVec2 from;
        ImVec2 to;
    };
    const Arm arms[8] = {
        {min, ImVec2(min.x + length, min.y)},
        {min, ImVec2(min.x, min.y + length)},
        {ImVec2(max.x, min.y), ImVec2(max.x - length, min.y)},
        {ImVec2(max.x, min.y), ImVec2(max.x, min.y + length)},
        {max, ImVec2(max.x - length, max.y)},
        {max, ImVec2(max.x, max.y - length)},
        {ImVec2(min.x, max.y), ImVec2(min.x + length, max.y)},
        {ImVec2(min.x, max.y), ImVec2(min.x, max.y - length)},
    };

    if (glow) {
        for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, WithAlpha(color, 46), 7.0f);
        for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, WithAlpha(color, 90), 4.0f);
    }
    if (outline) {
        for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, kOutline, 3.0f);
    }
    for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, color, 1.2f);
}

// 3D box: the twelve edges of the measured world AABB, projected corner by corner. Only the
// edges whose two endpoints are both in front of the camera are drawn, so a box straddling the
// near plane loses the offending edges instead of drawing a line to a mirrored point.
void Draw3DBox(ImDrawList* draw, const Game& game, const Entity& entity, float width,
               float height, ImU32 color, bool outline, bool glow) {
    ImVec2 screen[8];
    bool valid[8] = {};
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 point{
            entity.center.x + ((corner & 1) ? entity.halfExtent.x : -entity.halfExtent.x),
            entity.center.y + ((corner & 2) ? entity.halfExtent.y : -entity.halfExtent.y),
            entity.center.z + ((corner & 4) ? entity.halfExtent.z : -entity.halfExtent.z),
        };
        float screenX = 0.0f;
        float screenY = 0.0f;
        if (!game.WorldToScreen(point, width, height, screenX, screenY)) continue;
        if (!std::isfinite(screenX) || !std::isfinite(screenY)) continue;
        screen[corner] = ImVec2(screenX, screenY);
        valid[corner] = true;
    }

    // Each edge joins two corners that differ in exactly one bit.
    const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                              {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& edge : edges) {
        if (!valid[edge[0]] || !valid[edge[1]]) continue;
        const ImVec2& from = screen[edge[0]];
        const ImVec2& to = screen[edge[1]];
        if (from.x < -width || from.x > width * 2.0f || to.x < -width || to.x > width * 2.0f) continue;
        if (from.y < -height || from.y > height * 2.0f || to.y < -height || to.y > height * 2.0f) continue;
        if (glow) {
            draw->AddLine(from, to, WithAlpha(color, 46), 7.0f);
            draw->AddLine(from, to, WithAlpha(color, 90), 4.0f);
        }
        if (outline) draw->AddLine(from, to, kOutline, 3.0f);
        draw->AddLine(from, to, color, 1.2f);
    }
}

// Screen-space direction from the client centre toward a world point. Derived from the same
// measured matrix layout Game::WorldToScreen uses: row 3 is (forward, -forward.eye), so its dot
// with a world point is the positive depth in front of the camera.
bool EdgeDirection(const float* matrix, const Vec3& world, float& dirX, float& dirY) {
    float depth = matrix[12] * world.x + matrix[13] * world.y + matrix[14] * world.z + matrix[15];
    const float camX = matrix[0] * world.x + matrix[1] * world.y + matrix[2] * world.z + matrix[3];
    const float camY = matrix[4] * world.x + matrix[5] * world.y + matrix[6] * world.z + matrix[7];
    if (!std::isfinite(depth) || !std::isfinite(camX) || !std::isfinite(camY)) return false;

    // A negative depth means "behind"; dividing by it already mirrors the lateral direction,
    // which is exactly the side the player has to turn to, so no extra flip is applied.
    const bool behind = depth < 0.0f;
    if (std::fabs(depth) < 0.05f) depth = behind ? -0.05f : 0.05f;

    dirX = camX / depth;
    dirY = -(camY / depth);

    const float length = std::sqrt(dirX * dirX + dirY * dirY);
    if (!std::isfinite(length)) return false;
    if (length < 1.0e-4f) {
        // Exactly behind the camera gives no lateral cue; point at the bottom of the screen
        // rather than at an arbitrary corner.
        dirX = 0.0f;
        dirY = 1.0f;
        return true;
    }
    dirX /= length;
    dirY /= length;
    return std::isfinite(dirX) && std::isfinite(dirY);
}

void DrawEdgeArrow(ImDrawList* draw, float width, float height, float dirX, float dirY,
                   ImU32 color) {
    const float centerX = width * 0.5f;
    const float centerY = height * 0.5f;
    const float halfWidth = std::max(width * 0.5f - kArrowMargin, 1.0f);
    const float halfHeight = std::max(height * 0.5f - kArrowMargin, 1.0f);

    float reach = FLT_MAX;
    if (std::fabs(dirX) > 1.0e-5f) reach = std::min(reach, halfWidth / std::fabs(dirX));
    if (std::fabs(dirY) > 1.0e-5f) reach = std::min(reach, halfHeight / std::fabs(dirY));
    if (!std::isfinite(reach) || reach <= 0.0f) return;

    const ImVec2 tip(centerX + dirX * reach, centerY + dirY * reach);
    const float back = reach - kArrowLength * 1.7f;
    const ImVec2 base(centerX + dirX * back, centerY + dirY * back);
    const float perpX = -dirY * kArrowLength * 0.7f;
    const float perpY = dirX * kArrowLength * 0.7f;
    const ImVec2 left(base.x + perpX, base.y + perpY);
    const ImVec2 right(base.x - perpX, base.y - perpY);

    draw->AddTriangleFilled(tip, left, right, color);
    draw->AddTriangle(tip, left, right, kOutline, 1.2f);
}

}  // namespace

void DrawEsp(ImDrawList* draw, const Game& game, const Config& config, float width, float height) {
    if (draw == nullptr || !config.espEnabled) return;
    if (!std::isfinite(width) || !std::isfinite(height)) return;
    if (width < 32.0f || height < 32.0f) return;
    const GameStatus& status = game.Status();
    if (!status.viewUsable) return;

    // Distance is measured from the render camera, which is where the player is looking from.
    Vec3 origin = status.cameraPosition;
    if (origin.x == 0.0f && origin.y == 0.0f && origin.z == 0.0f) {
        origin = status.position;  // fall back to the local root part
    }

    // externalskid's rule: only filter when the game actually uses teams. If every tracked
    // player shares the local team, the filter would hide the whole lobby, so it stays off.
    bool multipleTeams = false;
    if (config.espTeamCheck && status.localTeamKnown && status.localTeam != 0) {
        for (const Entity& entity : game.Entities()) {
            if (entity.valid && !entity.isLocal && entity.teamKnown &&
                entity.team != status.localTeam) {
                multipleTeams = true;
                break;
            }
        }
    }

    const bool teamColors = config.espTeamColors;
    const bool cornerStyle = config.espBoxStyle == 1;
    const bool worldBox = config.espBoxStyle == 2;
    const bool outlineStrokes = config.espOutline;
    const bool boxGlow = config.espGlow;
    const ImU32 plateColor = IM_COL32(0x10, 0x0F, 0x14, 190);
    const int fillAlpha =
        static_cast<int>(std::lround(std::clamp(config.espFillOpacity, 0.0f, 1.0f) * 255.0f));
    const int chamsAlpha =
        static_cast<int>(std::lround(std::clamp(config.espChamsOpacity, 0.0f, 1.0f) * 255.0f));
    const float maxWidth = width - kEdgeInset;
    const float maxHeight = height - kEdgeInset;
    const float tracerStartY = height - 1.0f;
    int arrowsDrawn = 0;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid) continue;
        if (!config.espSelf && game.IsSelf(entity)) continue;
        if (multipleTeams && entity.teamKnown && entity.team == status.localTeam) continue;
        if (!FiniteVec3(entity.center) || !FiniteVec3(entity.halfExtent)) continue;

        const float distance = Length(entity.center - origin);
        if (!std::isfinite(distance) || distance > config.espMaxDistance) continue;

        const TeamRelation relation = teamColors ? RelationOf(entity, status) : TeamRelation::Neutral;
        // Visibility colouring wins over every per-element colour when it is on: an occluded
        // target is drawn in the hidden colour, so "can I shoot him right now" reads at a glance.
        // It only applies once a ray test has run for this entity, so a missing occluder cache
        // shows the normal colour instead of claiming everyone is behind a wall.
        const bool visKnown = config.espVisCheck && entity.visibilityKnown;
        // Team colours, when enabled, override every element so hostile/friendly reads at a glance.
        ImU32 entityColor = teamColors ? ColorForRelation(relation) : FromRgb(config.espColorBox, 235);
        if (visKnown) {
            entityColor = FromRgb(entity.visible ? config.espColorVisible : config.espColorHidden, 235);
        }
        const bool forceColor = teamColors || visKnown;
        const ImU32 boxColor = entityColor;
        const ImU32 skeletonColor = forceColor ? entityColor : FromRgb(config.espColorSkeleton, 235);
        const ImU32 tracerColor = forceColor ? entityColor : FromRgb(config.espColorTracer, 235);
        const ImU32 nameColor = forceColor ? entityColor : FromRgb(config.espColorName, 255);
        const ImU32 healthColor = FromRgb(config.espColorHealth, 255);
        const ImU32 fillColor = forceColor ? entityColor : FromRgb(config.espColorFill);
        const ImU32 chamsColor = forceColor ? entityColor : FromRgb(config.espColorChams);
        const ImU32 textColor = forceColor ? entityColor : nameColor;

        float minX = FLT_MAX;
        float minY = FLT_MAX;
        float maxX = -FLT_MAX;
        float maxY = -FLT_MAX;
        int projected = 0;
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 point{
                entity.center.x + ((corner & 1) ? entity.halfExtent.x : -entity.halfExtent.x),
                entity.center.y + ((corner & 2) ? entity.halfExtent.y : -entity.halfExtent.y),
                entity.center.z + ((corner & 4) ? entity.halfExtent.z : -entity.halfExtent.z),
            };
            float screenX = 0.0f;
            float screenY = 0.0f;
            if (!game.WorldToScreen(point, width, height, screenX, screenY)) continue;
            if (!std::isfinite(screenX) || !std::isfinite(screenY)) continue;
            minX = std::min(minX, screenX);
            minY = std::min(minY, screenY);
            maxX = std::max(maxX, screenX);
            maxY = std::max(maxY, screenY);
            ++projected;
        }

        // Fewer than half the corners in front means the character straddles the camera plane;
        // the remaining corners do not describe a box, so it is treated as off view instead of
        // drawn as garbage.
        const bool boxPlausible =
            projected >= 6 && std::isfinite(minX) && std::isfinite(minY) && std::isfinite(maxX) &&
            std::isfinite(maxY) && (maxX - minX) >= 1.0f && (maxY - minY) >= 1.0f &&
            (maxX - minX) <= width * 2.0f && (maxY - minY) <= height * 2.0f;
        const bool boxVisible =
            boxPlausible && maxX >= 0.0f && minX <= width && maxY >= 0.0f && minY <= height;

        if (!boxVisible) {
            if (config.espOffscreenArrows && arrowsDrawn < kMaxOffscreenArrows && !IsDead(entity)) {
                float dirX = 0.0f;
                float dirY = 0.0f;
                if (EdgeDirection(status.viewMatrix, entity.center, dirX, dirY)) {
                    DrawEdgeArrow(draw, width, height, dirX, dirY, entityColor);
                    ++arrowsDrawn;
                }
            }
            continue;
        }

        // Keep the box inside the client rect; a character half out of view gets a cropped box
        // rather than strokes bleeding onto the desktop.
        minX = std::clamp(minX, kEdgeInset, maxWidth);
        minY = std::clamp(minY, kEdgeInset, maxHeight);
        maxX = std::clamp(maxX, kEdgeInset, maxWidth);
        maxY = std::clamp(maxY, kEdgeInset, maxHeight);
        if (maxX - minX < 2.0f || maxY - minY < 2.0f) continue;

        const float midX = (minX + maxX) * 0.5f;

        // Projected once so the tracer and head dot share a single bone lookup and projection.
        const Bone* headBone = FindBone(entity, "Head");
        ImVec2 headPoint(midX, minY);
        bool headProjected = false;
        if (headBone != nullptr) {
            float headX = 0.0f;
            float headY = 0.0f;
            if (game.WorldToScreen(headBone->position, width, height, headX, headY) &&
                std::isfinite(headX) && std::isfinite(headY)) {
                headPoint = ImVec2(headX, headY);
                headProjected = true;
            }
        }

        const ImVec2 boxMin(minX, minY);
        const ImVec2 boxMax(maxX, maxY);

        // Chams: a translucent body silhouette drawn under every other element. External, so it is
        // a box-shaped fill rather than a depth-tested surface; the box is the character's measured
        // AABB, so it reads as a solid body through walls.
        if (config.espChams && chamsAlpha > 0) {
            draw->AddRectFilled(boxMin, boxMax, WithAlpha(chamsColor, chamsAlpha));
            if (config.espChamsStyle == 1) {
                draw->AddRect(boxMin, boxMax, WithAlpha(chamsColor, 255), 0.0f, 0, 1.5f);
            }
        }

        if (config.espBoxFill && fillAlpha > 0) {
            draw->AddRectFilled(boxMin, boxMax, WithAlpha(fillColor, fillAlpha));
        }

        if (config.espBoxes) {
            if (worldBox) {
                Draw3DBox(draw, game, entity, width, height, boxColor, outlineStrokes, boxGlow);
            } else if (cornerStyle) {
                DrawCornerBox(draw, boxMin, boxMax, boxColor, outlineStrokes, boxGlow);
            } else {
                DrawFullBox(draw, boxMin, boxMax, boxColor, outlineStrokes, boxGlow);
            }
        }

        if (config.espTracers) {
            // The head point is used raw; the segment is clipped, so a target in a corner still
            // produces a line that stops at the client edge.
            DrawOutlinedLine(draw, width * 0.5f, tracerStartY, headPoint.x, headPoint.y, tracerColor,
                             width, height);
        }

        if (config.espSkeleton) {
            // Bones only exist on the Players-service path. Without them the loop simply draws
            // nothing; no bones are invented from the box.
            for (const SkeletonLink& link : kSkeletonLinks) {
                const Bone* from = FindBone(entity, link.from);
                const Bone* to = FindBone(entity, link.to);
                if (from == nullptr || to == nullptr) continue;
                if (!FiniteVec3(from->position) || !FiniteVec3(to->position)) continue;
                float ax = 0.0f;
                float ay = 0.0f;
                float bx = 0.0f;
                float by = 0.0f;
                if (!game.WorldToScreen(from->position, width, height, ax, ay)) continue;
                if (!game.WorldToScreen(to->position, width, height, bx, by)) continue;
                if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(bx) ||
                    !std::isfinite(by)) {
                    continue;
                }
                DrawOutlinedLine(draw, ax, ay, bx, by, skeletonColor, width, height);
            }
        }

        if (config.espHeadDot) {
            ImVec2 center = headProjected ? headPoint : ImVec2(midX, minY + 6.0f);
            center.x = std::clamp(center.x, 4.0f, width - 4.0f);
            center.y = std::clamp(center.y, 4.0f, height - 4.0f);
            if (config.espHeadDotGlow) {
                draw->AddCircleFilled(center, 10.0f, WithAlpha(boxColor, 26));
                draw->AddCircleFilled(center, 7.0f, WithAlpha(boxColor, 60));
            }
            draw->AddCircleFilled(center, 4.0f, kOutline);
            draw->AddCircleFilled(center, 3.0f, boxColor);
        }

        if (config.espHealth) {
            const float ratio = entity.maxHealth > 0.0f
                                    ? std::clamp(entity.health / entity.maxHealth, 0.0f, 1.0f)
                                    : 0.0f;
            // Configured health colour by default; with "health based" on it walks red -> green
            // with the ratio, and a critical bar always stays red.
            ImU32 color = healthColor;
            if (config.espHealthBased) {
                color = ratio > 0.25f ? MixColor(kHealthLow, kHealthHigh, (ratio - 0.25f) / 0.75f)
                                      : kHealthLow;
            } else if (ratio <= 0.25f) {
                color = kHealthLow;
            }

            float barLeft = minX - 6.0f;
            float barRight = minX - 3.0f;
            if (barLeft < 1.0f) {
                // No room on the left: mirror the bar to the right of the box.
                barLeft = maxX + 3.0f;
                barRight = maxX + 6.0f;
            }
            if (barRight > width - 1.0f) {
                barRight = width - 1.0f;
                if (barRight - barLeft < 2.0f) barRight = barLeft + 2.0f;
            }
            if (barLeft >= 0.0f && barRight <= width - 1.0f && barRight - barLeft >= 1.0f) {
                draw->AddRectFilled(ImVec2(barLeft - 1.0f, minY - 1.0f),
                                    ImVec2(barRight + 1.0f, maxY + 1.0f), kOutline);
                draw->AddRectFilled(ImVec2(barLeft, minY), ImVec2(barRight, maxY),
                                    IM_COL32(40, 40, 44, 220));
                draw->AddRectFilled(ImVec2(barLeft, maxY - (maxY - minY) * ratio),
                                    ImVec2(barRight, maxY), color);
            }
        }

        // Text stack: name and numeric health above the box by default; the health line can also
        // sit under the box or to its right, and the name can be drawn as a gradient.
        const bool plate = config.espTextBackground;
        const char* healthLabel = nullptr;
        char healthBuffer[48];
        if (config.espHealthText && entity.maxHealth > 0.0f && std::isfinite(entity.health) &&
            std::isfinite(entity.maxHealth)) {
            std::snprintf(healthBuffer, sizeof(healthBuffer), "%d / %d",
                          static_cast<int>(std::lround(entity.health)),
                          static_cast<int>(std::lround(entity.maxHealth)));
            healthLabel = healthBuffer;
        }

        float topY = minY - 4.0f;
        if (config.espNames) {
            const ImVec2 size = ImGui::CalcTextSize(entity.name.c_str());
            topY -= size.y;
            const float textY = topY;
            if (config.espTextGradient) {
                CenteredGradientText(draw, entity.name.c_str(), midX, textY, nameColor,
                                     FromRgb(config.espColorName2, 255), width, height, plate,
                                     plateColor);
            } else {
                CenteredText(draw, entity.name.c_str(), midX, textY, textColor, width, height, plate,
                             plateColor);
            }
        }

        if (healthLabel != nullptr && config.espHealthTextPos == 0) {
            const ImVec2 size = ImGui::CalcTextSize(healthLabel);
            topY -= 2.0f + size.y;
            CenteredText(draw, healthLabel, midX, topY, textColor, width, height, plate, plateColor);
        }

        float belowY = maxY + 4.0f;
        if (healthLabel != nullptr && config.espHealthTextPos == 1) {
            CenteredText(draw, healthLabel, midX, belowY, textColor, width, height, plate, plateColor);
            belowY += ImGui::GetTextLineHeight() + 2.0f;
        } else if (healthLabel != nullptr && config.espHealthTextPos == 2) {
            const ImVec2 size = ImGui::CalcTextSize(healthLabel);
            const float labelX = std::clamp(maxX + 6.0f, 0.0f, width - size.x);
            const float labelY = std::clamp((minY + maxY) * 0.5f - size.y * 0.5f, 0.0f,
                                            height - size.y);
            if (plate) {
                draw->AddRectFilled(ImVec2(labelX - 3.0f, labelY - 1.0f),
                                    ImVec2(labelX + size.x + 3.0f, labelY + size.y + 1.0f),
                                    plateColor, 3.0f);
            }
            ShadowedText(draw, ImVec2(labelX, labelY), textColor, healthLabel);
        }

        if (config.espDistance) {
            char buffer[48];
            std::snprintf(buffer, sizeof(buffer), "%d m",
                          static_cast<int>(distance / kStudsPerMetre));
            CenteredText(draw, buffer, midX, belowY, textColor, width, height, plate, plateColor);
        }
    }
}

void DrawEspPreview(ImDrawList* draw, float x, float y, float width, float height,
                    const Config& config) {
    if (draw == nullptr) return;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height)) {
        return;
    }
    if (width < 60.0f || height < 90.0f) return;

    // A fixed half-body-to-full-body aspect (0.42) so the sample reads as a character rather than
    // a square. The figure is anchored to the bottom of the available area, leaving room for the
    // distance label and the name above it.
    constexpr float kFigureAspect = 0.42f;
    const float pad = 12.0f;
    const float reservedText = 40.0f;
    float figureHeight = std::min(height - 2.0f * pad - reservedText, width * 2.4f);
    if (figureHeight < 50.0f) return;
    float figureWidth = figureHeight * kFigureAspect;
    if (figureWidth > width - 2.0f * pad) {
        figureWidth = width - 2.0f * pad;
        figureHeight = figureWidth / kFigureAspect;
    }

    const float centreX = x + width * 0.5f;
    const float bottom = y + height - pad - 16.0f;
    const float top = bottom - figureHeight;
    const float minX = centreX - figureWidth * 0.5f;
    const float maxX = centreX + figureWidth * 0.5f;

    // Same precedence rule as the live overlay: team colours, when enabled, take over every
    // element. A preview is always shown as a hostile body, which is the case the palette is for.
    const ImU32 entityColor = config.espTeamColors ? kHostile : FromRgb(config.espColorBox, 235);
    const ImU32 skeletonColor =
        config.espTeamColors ? kHostile : FromRgb(config.espColorSkeleton, 235);
    const ImU32 tracerColor = config.espTeamColors ? kHostile : FromRgb(config.espColorTracer, 235);
    const ImU32 nameColor = config.espTeamColors ? kHostile : FromRgb(config.espColorName, 255);
    const ImU32 healthColor = FromRgb(config.espColorHealth, 255);
    const ImU32 fillColor = config.espTeamColors ? kHostile : FromRgb(config.espColorFill);
    const ImU32 chamsColor = config.espTeamColors ? kHostile : FromRgb(config.espColorChams);

    const ImVec2 boxMin(minX, top);
    const ImVec2 boxMax(maxX, bottom);
    const int fillAlpha =
        static_cast<int>(std::lround(std::clamp(config.espFillOpacity, 0.0f, 1.0f) * 255.0f));
    const int chamsAlpha =
        static_cast<int>(std::lround(std::clamp(config.espChamsOpacity, 0.0f, 1.0f) * 255.0f));

    if (config.espChams && chamsAlpha > 0) {
        draw->AddRectFilled(boxMin, boxMax, WithAlpha(chamsColor, chamsAlpha));
        if (config.espChamsStyle == 1) {
            draw->AddRect(boxMin, boxMax, WithAlpha(chamsColor, 255), 0.0f, 0, 1.5f);
        }
    }
    if (config.espBoxFill && fillAlpha > 0) {
        draw->AddRectFilled(boxMin, boxMax, WithAlpha(fillColor, fillAlpha));
    }

    // R6 proportions inside the measured box: head, spine, shoulder line, arms, legs.
    const float headRadius = std::max(figureWidth * 0.17f, 2.0f);
    const ImVec2 headCentre(centreX, top + headRadius + figureHeight * 0.03f);
    const float neckY = headCentre.y + headRadius + figureHeight * 0.03f;
    const float shoulderY = top + figureHeight * 0.28f;
    const float waistY = top + figureHeight * 0.50f;
    const float hipY = top + figureHeight * 0.54f;
    const float armX = figureWidth * 0.36f;
    const float legX = figureWidth * 0.20f;

    if (config.espSkeleton) {
        const auto line = [&](float ax, float ay, float bx, float by) {
            draw->AddLine(ImVec2(ax, ay), ImVec2(bx, by), kOutline, 3.0f);
            draw->AddLine(ImVec2(ax, ay), ImVec2(bx, by), skeletonColor, 1.4f);
        };
        line(centreX, neckY, centreX, waistY);                        // spine
        line(minX, shoulderY, maxX, shoulderY);                       // shoulders
        line(minX, shoulderY, minX + armX * 0.25f, waistY);           // left arm
        line(maxX, shoulderY, maxX - armX * 0.25f, waistY);           // right arm
        line(centreX, hipY, centreX - legX, bottom);                  // left leg
        line(centreX, hipY, centreX + legX, bottom);                  // right leg
    }

    if (config.espBoxes) {
        if (config.espBoxStyle == 1) {
            DrawCornerBox(draw, boxMin, boxMax, entityColor, config.espOutline, config.espGlow);
        } else {
            DrawFullBox(draw, boxMin, boxMax, entityColor, config.espOutline, config.espGlow);
        }
    }

    if (config.espHeadDot) {
        draw->AddCircleFilled(headCentre, 4.0f, kOutline);
        draw->AddCircleFilled(headCentre, 3.0f, entityColor);
    }

    if (config.espHealth) {
        const float barLeft = std::max(minX - 6.0f, x + 1.0f);
        const float barRight = barLeft + 3.0f;
        if (barRight < maxX) {
            draw->AddRectFilled(ImVec2(barLeft - 1.0f, top - 1.0f),
                                ImVec2(barRight + 1.0f, bottom + 1.0f), kOutline);
            draw->AddRectFilled(ImVec2(barLeft, top), ImVec2(barRight, bottom),
                                IM_COL32(40, 40, 44, 220));
            draw->AddRectFilled(ImVec2(barLeft, top + figureHeight * 0.25f),
                                ImVec2(barRight, bottom), healthColor);
        }
    }

    // Text stack, same content the overlay prints for a live character.
    const bool plate = config.espTextBackground;
    const ImU32 plateColor = IM_COL32(0x10, 0x0F, 0x14, 190);
    float textY = top - 4.0f;
    if (config.espNames) {
        const char* nameText = "player";
        const ImVec2 size = ImGui::CalcTextSize(nameText);
        textY -= size.y;
        if (config.espTextGradient) {
            CenteredGradientText(draw, nameText, centreX, textY, nameColor,
                                 FromRgb(config.espColorName2, 255), x + width, y + height, plate,
                                 plateColor);
        } else {
            CenteredText(draw, nameText, centreX, textY, nameColor, x + width, y + height, plate,
                         plateColor);
        }
    }
    if (config.espHealthText && config.espHealthTextPos == 0) {
        const char* healthText = "100 / 100";
        const ImVec2 size = ImGui::CalcTextSize(healthText);
        textY -= size.y + 2.0f;
        CenteredText(draw, healthText, centreX, textY, nameColor, x + width, y + height, plate,
                     plateColor);
    }
    float belowY = bottom + 4.0f;
    if (config.espHealthText && config.espHealthTextPos == 1) {
        CenteredText(draw, "100 / 100", centreX, belowY, nameColor, x + width, y + height, plate,
                     plateColor);
        belowY += ImGui::GetTextLineHeight() + 2.0f;
    }
    if (config.espDistance) {
        CenteredText(draw, "12 m", centreX, belowY, nameColor, x + width, y + height, plate,
                     plateColor);
    }

    // Tracer target suggestion: only meaningful in the live overlay, which the preview is not, so
    // it is not drawn here. The colour is still shown in the panel swatch.
    (void)tracerColor;
}
