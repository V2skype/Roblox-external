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
                      float width, float height, float thickness = 1.4f) {
    if (!ClipSegment(ax, ay, bx, by, width, height)) return;
    const ImVec2 from(ax, ay);
    const ImVec2 to(bx, by);
    const float t = std::clamp(thickness, 0.5f, 6.0f);
    draw->AddLine(from, to, kOutline, t + 1.6f);
    draw->AddLine(from, to, color, t);
}

void DrawFullBox(ImDrawList* draw, const ImVec2& min, const ImVec2& max, ImU32 color,
                 bool outline = true, bool glow = false, float thickness = 1.2f) {
    const float t = std::clamp(thickness, 0.5f, 6.0f);
    if (glow) {
        draw->AddRect(ImVec2(min.x - 3.0f, min.y - 3.0f), ImVec2(max.x + 3.0f, max.y + 3.0f),
                      WithAlpha(color, 46), 4.0f, 0, 7.0f);
        draw->AddRect(ImVec2(min.x - 1.5f, min.y - 1.5f), ImVec2(max.x + 1.5f, max.y + 1.5f),
                      WithAlpha(color, 90), 2.0f, 0, 4.0f);
    }
    if (outline) {
        draw->AddRect(ImVec2(min.x - 1.0f, min.y - 1.0f), ImVec2(max.x + 1.0f, max.y + 1.0f),
                      kOutline, 0.0f, 0, t + 1.3f);
    }
    draw->AddRect(min, max, color, 0.0f, 0, t);
}

// Corner brackets. Arm length is `cornerRatio` of the shorter side (the reference corner style
// uses a quarter), clamped so a distance-thin box still shows a corner instead of four edges.
void DrawCornerBox(ImDrawList* draw, ImVec2 min, ImVec2 max, ImU32 color, bool outline = true,
                   bool glow = false, float thickness = 1.2f, float cornerRatio = 0.25f) {
    const float boxWidth = max.x - min.x;
    const float boxHeight = max.y - min.y;
    if (boxWidth <= 1.0f || boxHeight <= 1.0f) return;

    const float shorter = std::min(boxWidth, boxHeight);
    const float ratio = std::clamp(cornerRatio, 0.05f, 0.5f);
    const float length = std::clamp(shorter * ratio, 5.0f, shorter * 0.5f);
    const float t = std::clamp(thickness, 0.5f, 6.0f);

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
        for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, kOutline, t + 1.6f);
    }
    for (const Arm& arm : arms) draw->AddLine(arm.from, arm.to, color, t);
}

// 3D box: the twelve edges of the measured world AABB, projected corner by corner. Only the
// edges whose two endpoints are both in front of the camera are drawn, so a box straddling the
// near plane loses the offending edges instead of drawing a line to a mirrored point.
void Draw3DBox(ImDrawList* draw, const Game& game, const Entity& entity, float width,
               float height, ImU32 color, bool outline, bool glow, float thickness = 1.2f) {
    const float t = std::clamp(thickness, 0.5f, 6.0f);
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
        if (outline) draw->AddLine(from, to, kOutline, t + 1.6f);
        draw->AddLine(from, to, color, t);
    }
}

// ---- per-part oriented boxes (chams + wireframe skeleton) ---------------------------------------

// The 8 corners of a part's oriented box and its 12 edges, corner bits: 1 = +X, 2 = +Y, 4 = +Z in
// the part's local frame. The rotation is row-major 3x3 as stored in Primitive.Rotation
// (offsets_roblox.hpp), so world = center + R * (local * halfExtent).
struct PartBox {
    ImVec2 screen[8];
    bool valid[8] = {};
    float depth[8] = {};
    bool any = false;
};

bool ProjectPartBox(const Game& game, const Bone& bone, const Vec3& camera, float width,
                    float height, PartBox& out) {
    if (!bone.boxValid) return false;
    const Vec3 half = bone.size;
    if (!FiniteVec3(half) || half.x <= 0.0f || half.y <= 0.0f || half.z <= 0.0f) return false;
    if (half.x > 16.0f || half.y > 16.0f || half.z > 16.0f) return false;
    const float* r = bone.rotation;
    for (int c = 0; c < 8; ++c) {
        const float lx = (c & 1) ? half.x : -half.x;
        const float ly = (c & 2) ? half.y : -half.y;
        const float lz = (c & 4) ? half.z : -half.z;
        const Vec3 world{
            bone.position.x + r[0] * lx + r[1] * ly + r[2] * lz,
            bone.position.y + r[3] * lx + r[4] * ly + r[5] * lz,
            bone.position.z + r[6] * lx + r[7] * ly + r[8] * lz,
        };
        if (!FiniteVec3(world)) continue;
        float sx = 0.0f;
        float sy = 0.0f;
        if (!game.WorldToScreen(world, width, height, sx, sy)) continue;
        if (!std::isfinite(sx) || !std::isfinite(sy)) continue;
        out.screen[c] = ImVec2(sx, sy);
        out.valid[c] = true;
        out.depth[c] = (world.x - camera.x) * (world.x - camera.x) +
                       (world.y - camera.y) * (world.y - camera.y) +
                       (world.z - camera.z) * (world.z - camera.z);
        out.any = true;
    }
    return out.any;
}

constexpr int kBoxEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                  {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
// Six faces, each four corner bits in winding order.
constexpr int kBoxFaces[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4},
                                 {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}};

void DrawPartBoxEdges(ImDrawList* draw, const PartBox& box, ImU32 color, float thickness,
                      bool outline, bool triangulate = false) {
    const float t = std::clamp(thickness, 0.5f, 5.0f);
    for (const auto& edge : kBoxEdges) {
        if (!box.valid[edge[0]] || !box.valid[edge[1]]) continue;
        if (outline) draw->AddLine(box.screen[edge[0]], box.screen[edge[1]], kOutline, t + 1.4f);
        draw->AddLine(box.screen[edge[0]], box.screen[edge[1]], color, t);
    }
    if (!triangulate) return;
    // One diagonal per face: the mesh-wireframe look the reference chams shows, without the
    // engine's tessellation data (an external reader only has the part box).
    const ImU32 diag = WithAlpha(color, 130);
    for (int f = 0; f < 6; ++f) {
        const int a = kBoxFaces[f][0];
        const int b = kBoxFaces[f][2];
        const int c = kBoxFaces[f][1];
        const int d = kBoxFaces[f][3];
        if (box.valid[a] && box.valid[b]) draw->AddLine(box.screen[a], box.screen[b], diag, t * 0.65f);
        if (box.valid[c] && box.valid[d]) draw->AddLine(box.screen[c], box.screen[d], diag, t * 0.65f);
    }
}

void DrawPartBoxFaces(ImDrawList* draw, const PartBox& box, ImU32 color, int alpha) {
    struct FaceDraw {
        ImVec2 p[4];
        float depth = 0.0f;
        bool ok = false;
    };
    FaceDraw faces[6];
    int count = 0;
    for (int f = 0; f < 6; ++f) {
        FaceDraw& face = faces[count];
        face.ok = true;
        face.depth = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const int c = kBoxFaces[f][i];
            if (!box.valid[c]) {
                face.ok = false;
                break;
            }
            face.p[i] = box.screen[c];
            face.depth += box.depth[c];
        }
        if (face.ok) {
            face.depth *= 0.25f;
            ++count;
        }
    }
    std::sort(faces, faces + count,
              [](const FaceDraw& a, const FaceDraw& b) { return a.depth > b.depth; });
    const ImU32 fill = WithAlpha(color, std::clamp(alpha, 0, 255));
    for (int i = 0; i < count; ++i) {
        draw->AddConvexPolyFilled(faces[i].p, 4, fill);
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

// Out-of-FOV arrow placed on a circle of `radius` pixels around the screen centre, with an arrow
// of `size` pixels; both come from the reference OOF Arrow card (Radius 100, Arrow Size 7.50).
void DrawEdgeArrow(ImDrawList* draw, float width, float height, float dirX, float dirY,
                   ImU32 color, float radius, float size) {
    const float centerX = width * 0.5f;
    const float centerY = height * 0.5f;
    const float r = std::max(radius, 8.0f);
    const float length = std::clamp(size, 2.0f, 80.0f);
    float px = centerX + dirX * r;
    float py = centerY + dirY * r;
    px = std::clamp(px, length + 4.0f, std::max(width - length - 4.0f, 4.0f));
    py = std::clamp(py, length + 4.0f, std::max(height - length - 4.0f, 4.0f));
    const ImVec2 tip(px + dirX * length, py + dirY * length);
    const ImVec2 base(px - dirX * length * 0.6f, py - dirY * length * 0.6f);
    const float perpX = -dirY * length * 0.6f;
    const float perpY = dirX * length * 0.6f;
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

    // "Enemies only" is an explicit request: hide every player that shares the local team's Team
    // object. Players whose team cannot be read (teamKnown false) still pass, because the filter
    // cannot tell whether they are teammates. A FFA game where nobody is on a Team has
    // localTeam == 0 (or teamKnown false), so it is unaffected.
    const bool filterTeammates =
        config.espTeamCheck && status.localTeamKnown && status.localTeam != 0;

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
    const float boxThickness = std::clamp(config.espBoxThickness, 0.5f, 4.0f);
    const float cornerRatio = std::clamp(config.espCornerLength, 0.05f, 0.5f);
    const float skeletonThickness = std::clamp(config.espSkeletonThickness, 0.5f, 4.0f);
    const float tracerThickness = std::clamp(config.espTracerThickness, 0.5f, 4.0f);
    const float headDotRadius = std::clamp(config.espHeadDotSize, 1.0f, 8.0f);
    const float maxWidth = width - kEdgeInset;
    const float maxHeight = height - kEdgeInset;
    // Tracer origin: 0 Top, 1 Middle, 2 Bottom, 3 Mouse (reference Tracer Origin list).
    ImVec2 tracerOrigin(width * 0.5f, height - 1.0f);
    switch (config.espTracerOrigin) {
        case 0: tracerOrigin = ImVec2(width * 0.5f, 1.0f); break;
        case 1: tracerOrigin = ImVec2(width * 0.5f, height * 0.5f); break;
        case 3: tracerOrigin = ImGui::GetMousePos(); break;
        default: tracerOrigin = ImVec2(width * 0.5f, height - 1.0f); break;
    }
    tracerOrigin.x = std::clamp(tracerOrigin.x, 0.0f, width);
    tracerOrigin.y = std::clamp(tracerOrigin.y, 0.0f, height);
    int arrowsDrawn = 0;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid) continue;
        if (!config.espSelf && game.IsSelf(entity)) continue;
        if (filterTeammates && entity.teamKnown && entity.team == status.localTeam) continue;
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
        const ImU32 healthTextColor = forceColor ? entityColor : FromRgb(config.espColorHealthText, 255);
        const ImU32 headDotColor = forceColor ? entityColor : FromRgb(config.espColorHeadDot, 255);
        const ImU32 headDotGlowColor = FromRgb(config.espColorHeadDotGlow, 255);
        const ImU32 distanceColor = forceColor ? entityColor : FromRgb(config.espColorDistance, 255);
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
                    DrawEdgeArrow(draw, width, height, dirX, dirY, entityColor, config.espOofRadius,
                                  config.espOofSize);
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

        // Chams: per-part oriented boxes projected from Primitive.Size/Rotation, so the body is
        // highlighted limb by limb through walls. The four effects are the reference menu's list:
        // 0 Solid (translucent body fill), 1 Wireframe (part edges), 2 Glow (fill + halo edges),
        // 3 Outline (hollow, bright limbs). Characters whose parts had no readable box fall back to
        // the measured AABB fill so the feature never silently disappears.
        if (config.espChams && chamsAlpha > 0) {
            const int effect = std::clamp(config.espChamsEffect, 0, 3);
            int boxesDrawn = 0;
            for (const Bone& bone : entity.bones) {
                if (!bone.boxValid) continue;
                PartBox partBox;
                if (!ProjectPartBox(game, bone, origin, width, height, partBox)) continue;
                ++boxesDrawn;
                switch (effect) {
                    case 0:  // Solid
                        DrawPartBoxFaces(draw, partBox, chamsColor, chamsAlpha);
                        break;
                    case 1:  // Wireframe
                        DrawPartBoxEdges(draw, partBox, WithAlpha(chamsColor, std::max(chamsAlpha, 180)),
                                         boxThickness, false, true);
                        break;
                    case 2:  // Glow: translucent fill plus a bright soft-rimmed edge
                        DrawPartBoxFaces(draw, partBox, chamsColor,
                                         std::clamp(chamsAlpha * 3 / 4, 12, 255));
                        DrawPartBoxEdges(draw, partBox, WithAlpha(chamsColor, 70), 5.5f, false);
                        DrawPartBoxEdges(draw, partBox, WithAlpha(chamsColor, 255), 1.2f, false);
                        break;
                    default:  // Outline
                        DrawPartBoxFaces(draw, partBox, chamsColor, 26);
                        DrawPartBoxEdges(draw, partBox, WithAlpha(chamsColor, 255), 1.8f, false);
                        break;
                }
            }
            if (boxesDrawn == 0) {
                draw->AddRectFilled(boxMin, boxMax, WithAlpha(chamsColor, chamsAlpha));
                if (config.espChamsStyle == 1) {
                    draw->AddRect(boxMin, boxMax, WithAlpha(chamsColor, 255), 0.0f, 0, 1.5f);
                }
            }
        }

        if (config.espBoxFill && fillAlpha > 0) {
            draw->AddRectFilled(boxMin, boxMax, WithAlpha(fillColor, fillAlpha));
        }

        if (config.espBoxes) {
            if (worldBox) {
                Draw3DBox(draw, game, entity, width, height, boxColor, outlineStrokes, boxGlow,
                          boxThickness);
            } else if (cornerStyle) {
                DrawCornerBox(draw, boxMin, boxMax, boxColor, outlineStrokes, boxGlow, boxThickness,
                              cornerRatio);
            } else {
                DrawFullBox(draw, boxMin, boxMax, boxColor, outlineStrokes, boxGlow, boxThickness);
            }
        }

        if (config.espTracers) {
            // The head point is used raw; the segment is clipped, so a target in a corner still
            // produces a line that stops at the client edge.
            DrawOutlinedLine(draw, tracerOrigin.x, tracerOrigin.y, headPoint.x, headPoint.y,
                             tracerColor, width, height, tracerThickness);
        }

        if (config.espSkeleton && config.espSkeletonStyle == 2) {
            // Wireframe skeleton: every part drawn as its own oriented box (the green wire body
            // the reference preview shows). Falls through to the line skeleton if boxes are
            // missing on an entity.
            int boxesDrawn = 0;
            for (const Bone& bone : entity.bones) {
                if (!bone.boxValid) continue;
                PartBox partBox;
                if (!ProjectPartBox(game, bone, origin, width, height, partBox)) continue;
                ++boxesDrawn;
                DrawPartBoxEdges(draw, partBox, skeletonColor, skeletonThickness, outlineStrokes);
            }
            if (boxesDrawn == 0) {
                // no boxes on this entity: do nothing, the line skeleton below is skipped only
                // when the style is wireframe and no bones exist at all
            }
        }

        if (config.espSkeleton && config.espSkeletonStyle != 2) {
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
                DrawOutlinedLine(draw, ax, ay, bx, by, skeletonColor, width, height,
                                 skeletonThickness);
                if (config.espSkeletonStyle == 1) {
                    // Joints style: a bright node at both ends of every link.
                    for (const ImVec2& joint : {ImVec2(ax, ay), ImVec2(bx, by)}) {
                        draw->AddCircleFilled(joint, skeletonThickness + 1.3f, kOutline);
                        draw->AddCircleFilled(joint, skeletonThickness + 0.4f, skeletonColor);
                    }
                }
            }
            // Head ring, drawn around the projected head bone when the part box allows it.
            if (config.espSkeletonHead) {
                const Bone* head = headBone;
                PartBox headBox;
                if (head != nullptr && ProjectPartBox(game, *head, origin, width, height, headBox)) {
                    float radius = 0.0f;
                    for (int c = 0; c < 8; ++c) {
                        if (headBox.valid[c]) {
                            radius = std::max(radius, std::hypot(headBox.screen[c].x - headPoint.x,
                                                                 headBox.screen[c].y - headPoint.y));
                        }
                    }
                    if (std::isfinite(radius) && radius > 1.5f && radius < 400.0f) {
                        if (outlineStrokes) {
                            draw->AddCircle(headPoint, radius, kOutline, 0,
                                            skeletonThickness + 1.6f);
                        }
                        draw->AddCircle(headPoint, radius, skeletonColor, 0, skeletonThickness);
                    }
                }
            }
        }

        if (config.espHeadDot) {
            ImVec2 center = headProjected ? headPoint : ImVec2(midX, minY + 6.0f);
            center.x = std::clamp(center.x, 4.0f, width - 4.0f);
            center.y = std::clamp(center.y, 4.0f, height - 4.0f);
            if (config.espHeadDotGlow) {
                draw->AddCircleFilled(center, headDotRadius * 2.6f, WithAlpha(headDotGlowColor, 26));
                draw->AddCircleFilled(center, headDotRadius * 1.8f, WithAlpha(headDotGlowColor, 60));
            }
            draw->AddCircleFilled(center, headDotRadius + 1.0f, kOutline);
            draw->AddCircleFilled(center, headDotRadius, headDotColor);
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
            ShadowedText(draw, ImVec2(labelX, labelY), healthTextColor, healthLabel);
        } else if (healthLabel != nullptr && config.espHealthTextPos == 3) {
            // On Healthbar (reference default): the number sits centred over the bar.
            const ImVec2 size = ImGui::CalcTextSize(healthLabel);
            const float barX = (minX - 4.5f >= 0.0f) ? (minX - 4.5f) : (maxX + 4.5f);
            const float labelX = std::clamp(barX - size.x * 0.5f, 0.0f, width - size.x);
            const float labelY = std::clamp((minY + maxY) * 0.5f - size.y * 0.5f, 0.0f,
                                            height - size.y);
            ShadowedText(draw, ImVec2(labelX, labelY), healthTextColor, healthLabel);
        }

        if (config.espDistance) {
            char buffer[48];
            if (config.espDistanceUnit == 1) {
                std::snprintf(buffer, sizeof(buffer), "%d studs", static_cast<int>(distance));
            } else {
                std::snprintf(buffer, sizeof(buffer), "%d m",
                              static_cast<int>(distance / kStudsPerMetre));
            }
            CenteredText(draw, buffer, midX, belowY, distanceColor, width, height, plate,
                         plateColor);
            belowY += ImGui::GetTextLineHeight() + 1.0f;
        }

        // Equipped item: the Tool the character is holding, read at scan time from the model's
        // children. Nothing is drawn for an empty-handed character.
        if (config.espEquippedItem && !entity.tool.empty()) {
            CenteredText(draw, entity.tool.c_str(), midX, belowY, textColor, width, height, plate,
                         plateColor);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// ESP Preview: a shaded Roblox avatar (R15 or R6 rig) drawn with the current ESP settings. Only
// elements the reference video's preview window shows are drawn: the avatar, the optional box /
// fill overlay, the vertical health bar on the left and the weapon label at the bottom right.

namespace {

struct PreviewVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// One body part of the preview avatar. `colour` indexes the six-colour palette
// {head, torso, leftArm, rightArm, leftLeg, rightLeg}; `depthBias` pulls a part toward the
// camera in the painter's sort so the torso covers the leg tops that sit inside it.
struct PreviewPart {
    PreviewVec3 center;
    PreviewVec3 half;
    int colour = 0;
    float depthBias = 0.0f;
};

constexpr int kPreviewMaxParts = 15;

// R15 rest pose. Part sizes were read from the live client's R15 avatar (build 0.751.0.7511602,
// 2026-12-20, tools/probe_avatar_rig.py): Head 1.2, UpperTorso 2 x 1.6 x 1, LowerTorso 2 x 0.4
// x 1, UpperArm 1 x 1.169, LowerArm 1 x 1.052, Hand 1 x 0.3, UpperLeg 1 x 1.217, LowerLeg
// 1 x 1.193, Foot 1 x 0.3. Centres follow the Studio R15 joint offsets (Openrig Studio rig.js)
// scaled to those sizes; the live walking pose measured within 0.07 studs of them. Model space:
// +x = the avatar's left, +y up, +z toward the viewer; origin = HumanoidRootPart centre.
int BuildR15Parts(PreviewPart* out) {
    int n = 0;
    const auto add = [&](float cx, float cy, float cz, float hx, float hy, float hz, int colour,
                         float bias = 0.0f) {
        out[n++] = PreviewPart{{cx, cy, cz}, {hx, hy, hz}, colour, bias};
    };
    add(0.0f, 1.6f, 0.0f, 0.6f, 0.6f, 0.6f, 0);           // 0 Head
    add(0.0f, 0.2f, 0.0f, 1.0f, 0.8f, 0.5f, 1, 0.3f);     // 1 UpperTorso
    add(0.0f, -0.8f, 0.0f, 1.0f, 0.2f, 0.5f, 1, 0.3f);    // 2 LowerTorso
    add(1.5f, 0.369f, 0.0f, 0.5f, 0.5845f, 0.5f, 2);      // 3 LeftUpperArm
    add(1.5f, -0.224f, 0.0f, 0.5f, 0.526f, 0.5f, 2);      // 4 LeftLowerArm
    add(1.5f, -0.850f, 0.0f, 0.5f, 0.15f, 0.5f, 2);       // 5 LeftHand
    add(-1.5f, 0.369f, 0.0f, 0.5f, 0.5845f, 0.5f, 3);     // 6 RightUpperArm
    add(-1.5f, -0.224f, 0.0f, 0.5f, 0.526f, 0.5f, 3);     // 7 RightLowerArm
    add(-1.5f, -0.850f, 0.0f, 0.5f, 0.15f, 0.5f, 3);      // 8 RightHand
    add(0.5f, -1.421f, 0.0f, 0.5f, 0.6085f, 0.5f, 4);     // 9 LeftUpperLeg
    add(0.5f, -2.201f, 0.0f, 0.5f, 0.5965f, 0.5f, 4);     // 10 LeftLowerLeg
    add(0.5f, -2.850f, 0.0f, 0.5f, 0.15f, 0.5f, 4);       // 11 LeftFoot
    add(-0.5f, -1.421f, 0.0f, 0.5f, 0.6085f, 0.5f, 5);    // 12 RightUpperLeg
    add(-0.5f, -2.201f, 0.0f, 0.5f, 0.5965f, 0.5f, 5);    // 13 RightLowerLeg
    add(-0.5f, -2.850f, 0.0f, 0.5f, 0.15f, 0.5f, 5);      // 14 RightFoot
    return n;
}

// R6 rest pose (classic six-part rig): Torso 2 x 2 x 1 at the root, Head 1.25 cube on top,
// arms 1 x 2 x 1 at the torso sides, legs 1 x 2 x 1 below (Openrig Studio RIG_R6).
int BuildR6Parts(PreviewPart* out) {
    int n = 0;
    const auto add = [&](float cx, float cy, float cz, float hx, float hy, float hz, int colour,
                         float bias = 0.0f) {
        out[n++] = PreviewPart{{cx, cy, cz}, {hx, hy, hz}, colour, bias};
    };
    add(0.0f, 1.5f, 0.0f, 0.625f, 0.625f, 0.625f, 0);     // 0 Head (display scale 1.25)
    add(0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.5f, 1, 0.3f);    // 1 Torso
    add(1.5f, 0.0f, 0.0f, 0.5f, 1.0f, 0.5f, 2);           // 2 Left Arm
    add(-1.5f, 0.0f, 0.0f, 0.5f, 1.0f, 0.5f, 3);          // 3 Right Arm
    add(0.5f, -2.0f, 0.0f, 0.5f, 1.0f, 0.5f, 4);          // 4 Left Leg
    add(-0.5f, -2.0f, 0.0f, 0.5f, 1.0f, 0.5f, 5);         // 5 Right Leg
    return n;
}

struct PreviewCamera {
    float cosYaw = 1.0f;
    float sinYaw = 0.0f;
    float cosPitch = 1.0f;
    float sinPitch = 0.0f;
    float dist = 24.0f;
    float scale = 1.0f;
    float cx = 0.0f;
    float cy = 0.0f;
};

PreviewVec3 PreviewToView(const PreviewVec3& v, const PreviewCamera& cam) {
    // Yaw turns the avatar's right arm (-x) toward the viewer (+z); pitch tilts the top faces in.
    const float x1 = v.x * cam.cosYaw + v.z * cam.sinYaw;
    const float z1 = -v.x * cam.sinYaw + v.z * cam.cosYaw;
    const float y2 = v.y * cam.cosPitch - z1 * cam.sinPitch;
    const float z2 = v.y * cam.sinPitch + z1 * cam.cosPitch;
    return PreviewVec3{x1, y2, z2};
}

ImVec2 PreviewProject(const PreviewVec3& v, const PreviewCamera& cam) {
    const PreviewVec3 r = PreviewToView(v, cam);
    const float depth = std::max(cam.dist - r.z, 0.5f);
    const float s = cam.scale * cam.dist / depth;
    return ImVec2(cam.cx + r.x * s, cam.cy - r.y * s);
}

ImU32 PreviewShade(uint32_t rgb, float mul) {
    const auto channel = [mul](uint32_t c) {
        const long value = std::lround(static_cast<float>(c) * mul);
        return static_cast<int>(std::clamp(value, 0L, 255L));
    };
    return IM_COL32(channel((rgb >> 16) & 0xFF), channel((rgb >> 8) & 0xFF), channel(rgb & 0xFF),
                    255);
}

// Rounded blocky parts: a superellipsoid with this exponent approximates the beveled blocks
// Roblox's blocky R15/R6 bodies use. The implicit form is
//   |x/hx|^(2/e) + |y/hy|^(2/e) + |z/hz|^(2/e) = 1,
// so the unit sphere of the parametrisation touches the box extents at the axis directions.
constexpr int kPreviewLatSegs = 8;
constexpr int kPreviewLonSegs = 12;
constexpr float kPreviewRoundExponent = 0.26f;

PreviewVec3 PreviewSuperPoint(const PreviewPart& part, float lat, float lon) {
    const auto sp = [](float v) {
        return (v < 0.0f ? -1.0f : 1.0f) * std::pow(std::abs(v), kPreviewRoundExponent);
    };
    const float cv = sp(std::cos(lat));
    const float sv = sp(std::sin(lat));
    const float cu = sp(std::cos(lon));
    const float su = sp(std::sin(lon));
    return PreviewVec3{part.center.x + part.half.x * cv * cu,
                       part.center.y + part.half.y * sv,
                       part.center.z + part.half.z * cv * su};
}

// Outward normal from the gradient of the implicit superellipsoid.
PreviewVec3 PreviewSuperNormal(const PreviewPart& part, const PreviewVec3& p) {
    const float power = 2.0f / kPreviewRoundExponent;
    const auto axis = [power](float d, float h) {
        if (h <= 1e-6f) return 0.0f;
        const float t = std::abs(d) / h;
        if (t <= 1e-6f) return 0.0f;
        return (d < 0.0f ? -1.0f : 1.0f) * std::pow(t, power - 1.0f) / h;
    };
    PreviewVec3 n{axis(p.x - part.center.x, part.half.x),
                  axis(p.y - part.center.y, part.half.y),
                  axis(p.z - part.center.z, part.half.z)};
    const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (len > 1e-6f) {
        n.x /= len;
        n.y /= len;
        n.z /= len;
    }
    return n;
}

}  // namespace

void DrawEspPreview(ImDrawList* draw, float x, float y, float width, float height,
                    const Config& config, const EspPreviewSkin& skin) {
    if (draw == nullptr) return;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height)) {
        return;
    }
    if (width < 60.0f || height < 90.0f) return;

    const uint32_t palette[6] = {skin.head,    skin.torso,   skin.leftArm,
                                 skin.rightArm, skin.leftLeg, skin.rightLeg};

    PreviewPart parts[kPreviewMaxParts];
    const int partCount =
        skin.rig == EspPreviewRig::R6 ? BuildR6Parts(parts) : BuildR15Parts(parts);
    if (partCount <= 0) return;

    // Model bounds for the camera fit.
    float modelMinY = FLT_MAX;
    float modelMaxY = -FLT_MAX;
    float modelMinX = FLT_MAX;
    float modelMaxX = -FLT_MAX;
    for (int i = 0; i < partCount; ++i) {
        modelMinY = std::min(modelMinY, parts[i].center.y - parts[i].half.y);
        modelMaxY = std::max(modelMaxY, parts[i].center.y + parts[i].half.y);
        modelMinX = std::min(modelMinX, parts[i].center.x - parts[i].half.x);
        modelMaxX = std::max(modelMaxX, parts[i].center.x + parts[i].half.x);
    }

    // Fixed three-quarter view: the avatar is turned so its right side is toward the viewer and
    // the camera sits slightly above, which is the pose the reference preview uses.
    PreviewCamera cam{};
    constexpr float kPi = 3.14159265358979f;
    const float yaw = 26.0f * kPi / 180.0f;
    const float pitch = 10.0f * kPi / 180.0f;
    cam.cosYaw = std::cos(yaw);
    cam.sinYaw = std::sin(yaw);
    cam.cosPitch = std::cos(pitch);
    cam.sinPitch = std::sin(pitch);
    cam.dist = 26.0f;
    const float spanY = std::max(modelMaxY - modelMinY, 0.1f);
    const float spanX = std::max(modelMaxX - modelMinX, 0.1f);
    cam.scale = std::min((height * 0.66f) / spanY, (width * 0.88f) / spanX);
    cam.cx = x + width * 0.53f;
    // Map the model's mid-height to the canvas centre.
    const float midY = (modelMinY + modelMaxY) * 0.5f;
    cam.cy = y + height * 0.50f + midY * cam.scale;

    // Light from above and in front, in view space: top faces brightest, front faces next, the
    // side face noticeably darker, so adjacent blocks of the same colour still read as boxes.
    const PreviewVec3 lightDir{0.15f, 0.72f, 0.68f};

    // Chams fill settings, applied to the visible surface quads while the avatar is drawn.
    const int chamsAlpha =
        static_cast<int>(std::lround(std::clamp(config.espChamsOpacity, 0.0f, 1.0f) * 255.0f));
    const int chamsEffect = std::clamp(config.espChamsEffect, 0, 3);
    const ImU32 chamsColor = FromRgb(config.espColorChams, 255);
    const bool chamsFill = config.espChams &&
                           (chamsEffect == 0 || chamsEffect == 2 || chamsEffect == 3);
    const int chamsFillAlpha = chamsEffect == 0
                                   ? chamsAlpha
                                   : (chamsEffect == 2 ? std::max(chamsAlpha * 3 / 4, 24) : 32);

    // Parts are convex, so their visible surface never overlaps itself; sorting the parts far to
    // near by centroid depth is enough for the whole avatar.
    struct PartOrder {
        int index = 0;
        float depth = 0.0f;
    };
    PartOrder order[kPreviewMaxParts];
    for (int i = 0; i < partCount; ++i) {
        const PreviewVec3 c = PreviewToView(parts[i].center, cam);
        order[i].index = i;
        order[i].depth = cam.dist - c.z - parts[i].depthBias;
    }
    std::sort(order, order + partCount,
              [](const PartOrder& a, const PartOrder& b) { return a.depth > b.depth; });

    const ImVec2 whiteUv = ImGui::GetFontTexUvWhitePixel();
    float minX = FLT_MAX;
    float minY = FLT_MAX;
    float maxX = -FLT_MAX;
    float maxY = -FLT_MAX;
    int drawnQuads = 0;

    for (int oi = 0; oi < partCount; ++oi) {
        const PreviewPart& part = parts[order[oi].index];
        const uint32_t rgb = palette[part.colour % 6];
        PreviewVec3 world[kPreviewLatSegs + 1][kPreviewLonSegs];
        PreviewVec3 normal[kPreviewLatSegs + 1][kPreviewLonSegs];
        ImVec2 screen[kPreviewLatSegs + 1][kPreviewLonSegs];
        for (int i = 0; i <= kPreviewLatSegs; ++i) {
            const float lat = -kPi * 0.5f + kPi * static_cast<float>(i) / kPreviewLatSegs;
            for (int j = 0; j < kPreviewLonSegs; ++j) {
                const float lon = 2.0f * kPi * static_cast<float>(j) / kPreviewLonSegs;
                world[i][j] = PreviewSuperPoint(part, lat, lon);
                normal[i][j] = PreviewSuperNormal(part, world[i][j]);
                screen[i][j] = PreviewProject(world[i][j], cam);
                minX = std::min(minX, screen[i][j].x);
                minY = std::min(minY, screen[i][j].y);
                maxX = std::max(maxX, screen[i][j].x);
                maxY = std::max(maxY, screen[i][j].y);
            }
        }
        for (int i = 0; i < kPreviewLatSegs; ++i) {
            for (int j = 0; j < kPreviewLonSegs; ++j) {
                const int j2 = (j + 1) % kPreviewLonSegs;
                const PreviewVec3& p0 = world[i][j];
                const PreviewVec3& p1 = world[i][j2];
                const PreviewVec3& p2 = world[i + 1][j2];
                const PreviewVec3& p3 = world[i + 1][j];
                const PreviewVec3 n0 = PreviewToView(normal[i][j], cam);
                const PreviewVec3 n1 = PreviewToView(normal[i][j2], cam);
                const PreviewVec3 n2 = PreviewToView(normal[i + 1][j2], cam);
                const PreviewVec3 n3 = PreviewToView(normal[i + 1][j], cam);
                const PreviewVec3 mid{(p0.x + p1.x + p2.x + p3.x) * 0.25f,
                                      (p0.y + p1.y + p2.y + p3.y) * 0.25f,
                                      (p0.z + p1.z + p2.z + p3.z) * 0.25f};
                const PreviewVec3 midView = PreviewToView(mid, cam);
                const PreviewVec3 toCamera{-midView.x, -midView.y, cam.dist - midView.z};
                const float facing = (n0.x + n1.x + n2.x + n3.x) * toCamera.x +
                                     (n0.y + n1.y + n2.y + n3.y) * toCamera.y +
                                     (n0.z + n1.z + n2.z + n3.z) * toCamera.z;
                if (facing <= 0.0f) continue;  // backface

                const PreviewVec3* pts[4] = {&p0, &p1, &p2, &p3};
                const PreviewVec3 norms[4] = {n0, n1, n2, n3};
                ImU32 colours[4];
                for (int k = 0; k < 4; ++k) {
                    const float diffuse = std::max(0.0f, norms[k].x * lightDir.x +
                                                            norms[k].y * lightDir.y +
                                                            norms[k].z * lightDir.z);
                    const float yNorm = std::clamp(
                        (pts[k]->y - (part.center.y - part.half.y)) / (2.0f * part.half.y), 0.0f,
                        1.0f);
                    colours[k] = PreviewShade(rgb, (0.74f + 0.36f * diffuse) * (0.90f + 0.18f * yNorm));
                }
                const ImVec2 q[4] = {screen[i][j], screen[i][j2], screen[i + 1][j2], screen[i + 1][j]};
                const ImDrawIdx base = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
                draw->PrimReserve(6, 4);
                draw->PrimWriteIdx(base);
                draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1));
                draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
                draw->PrimWriteIdx(base);
                draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
                draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 3));
                draw->PrimWriteVtx(q[0], whiteUv, colours[0]);
                draw->PrimWriteVtx(q[1], whiteUv, colours[1]);
                draw->PrimWriteVtx(q[2], whiteUv, colours[2]);
                draw->PrimWriteVtx(q[3], whiteUv, colours[3]);
                if (chamsFill) {
                    draw->AddConvexPolyFilled(q, 4, WithAlpha(chamsColor, chamsFillAlpha));
                }
                ++drawnQuads;
            }
        }
    }

    if (drawnQuads == 0 || !(maxX > minX) || !(maxY > minY)) return;

    // Classic Roblox face on the head's front plane: two vertical oval eyes and a smile.
    {
        const PreviewPart& head = parts[0];
        const float faceZ = head.center.z + head.half.z + 0.004f;
        const auto facePoint = [&](float lx, float ly) {
            return PreviewProject(PreviewVec3{head.center.x + lx, head.center.y + ly, faceZ}, cam);
        };
        const ImU32 ink = IM_COL32(26, 26, 30, 255);
        for (const float side : {-1.0f, 1.0f}) {
            ImVec2 eye[12];
            for (int i = 0; i < 12; ++i) {
                const float a = (2.0f * kPi * static_cast<float>(i)) / 12.0f;
                eye[i] = facePoint(side * 0.22f + std::cos(a) * 0.075f,
                                   0.08f + std::sin(a) * 0.14f);
            }
            draw->AddConvexPolyFilled(eye, 12, ink);
        }
        ImVec2 smile[13];
        for (int i = 0; i < 13; ++i) {
            const float t = -1.0f + 2.0f * static_cast<float>(i) / 12.0f;
            smile[i] = facePoint(0.28f * t, -0.10f - 0.14f * (1.0f - t * t));
        }
        draw->AddPolyline(smile, 13, ink, 0, 2.2f);
    }

    // Chams preview: the same four effects the live ESP draws, applied to the preview avatar's
    // faces and part edges so the Chams card can be judged without joining a game.
    const auto partCorner = [&](const PreviewPart& box, int c) {
        return PreviewProject(PreviewVec3{box.center.x + ((c & 1) ? box.half.x : -box.half.x),
                                          box.center.y + ((c & 2) ? box.half.y : -box.half.y),
                                          box.center.z + ((c & 4) ? box.half.z : -box.half.z)}, cam);
    };
    if (config.espChams && chamsEffect != 0) {
        const float t = chamsEffect == 2 ? 1.2f : 1.8f;
        if (chamsEffect == 2) {
            for (int bi = 0; bi < partCount; ++bi) {
                ImVec2 corner[8];
                for (int c = 0; c < 8; ++c) corner[c] = partCorner(parts[bi], c);
                for (const auto& edge : kBoxEdges) {
                    draw->AddLine(corner[edge[0]], corner[edge[1]], WithAlpha(chamsColor, 64), 5.5f);
                }
            }
        }
        for (int bi = 0; bi < partCount; ++bi) {
            ImVec2 corner[8];
            for (int c = 0; c < 8; ++c) corner[c] = partCorner(parts[bi], c);
            for (const auto& edge : kBoxEdges) {
                draw->AddLine(corner[edge[0]], corner[edge[1]], chamsColor, t);
            }
            // Mesh diagonals, matching the triangulated wireframe of the reference preview.
            const ImU32 diag = WithAlpha(chamsColor, 120);
            for (int f = 0; f < 6; ++f) {
                draw->AddLine(corner[kBoxFaces[f][0]], corner[kBoxFaces[f][2]], diag, t * 0.65f);
                draw->AddLine(corner[kBoxFaces[f][1]], corner[kBoxFaces[f][3]], diag, t * 0.65f);
            }
        }
    }

    // Skeleton preview: the same three styles the live ESP offers, drawn between the preview
    // avatar's part centres / part boxes.
    if (config.espSkeleton) {
        const ImU32 boneColor = FromRgb(config.espColorSkeleton, 255);
        const float t = std::clamp(config.espSkeletonThickness, 0.5f, 4.0f);
        struct PreviewLink {
            int a;
            int b;
        };
        static const PreviewLink kR15Links[] = {
            {0, 1}, {1, 2}, {1, 3}, {3, 4}, {4, 5}, {1, 6}, {6, 7}, {7, 8},
            {2, 9}, {9, 10}, {10, 11}, {2, 12}, {12, 13}, {13, 14},
        };
        static const PreviewLink kR6Links[] = {{0, 1}, {1, 2}, {1, 3}, {1, 4}, {1, 5}};
        const bool r6 = skin.rig == EspPreviewRig::R6;
        const PreviewLink* links = r6 ? kR6Links : kR15Links;
        const int linkCount = r6 ? static_cast<int>(sizeof(kR6Links) / sizeof(kR6Links[0]))
                                 : static_cast<int>(sizeof(kR15Links) / sizeof(kR15Links[0]));
        auto centre = [&](const PreviewPart& box) {
            return PreviewProject(box.center, cam);
        };
        if (config.espSkeletonStyle == 2) {
            for (int bi = 0; bi < partCount; ++bi) {
                ImVec2 corner[8];
                for (int c = 0; c < 8; ++c) corner[c] = partCorner(parts[bi], c);
                for (const auto& edge : kBoxEdges) {
                    if (config.espOutline) {
                        draw->AddLine(corner[edge[0]], corner[edge[1]], kOutline, t + 1.4f);
                    }
                    draw->AddLine(corner[edge[0]], corner[edge[1]], boneColor, t);
                }
            }
        } else {
            for (int li = 0; li < linkCount; ++li) {
                const ImVec2 a = centre(parts[links[li].a]);
                const ImVec2 b = centre(parts[links[li].b]);
                if (config.espOutline) draw->AddLine(a, b, kOutline, t + 1.4f);
                draw->AddLine(a, b, boneColor, t);
            }
            if (config.espSkeletonStyle == 1) {
                for (int bi = 0; bi < partCount; ++bi) {
                    const ImVec2 c = centre(parts[bi]);
                    draw->AddCircleFilled(c, t + 1.4f, kOutline);
                    draw->AddCircleFilled(c, t + 0.5f, boneColor);
                }
            }
        }
        if (config.espSkeletonHead) {
            const ImVec2 head = centre(parts[0]);
            const float radius = parts[0].half.y * cam.scale * 1.15f;
            draw->AddCircle(head, radius, boneColor, 0, t);
        }
    }

    // Box overlay: live box style, colour and fill settings around the avatar's bounds.
    const ImVec2 boxMin(minX, minY);
    const ImVec2 boxMax(maxX, maxY);
    const ImU32 entityColor = config.espTeamColors ? kHostile : FromRgb(config.espColorBox, 235);
    const int fillAlpha =
        static_cast<int>(std::lround(std::clamp(config.espFillOpacity, 0.0f, 1.0f) * 255.0f));
    if (config.espBoxFill && fillAlpha > 0) {
        draw->AddRectFilled(boxMin, boxMax, WithAlpha(FromRgb(config.espColorFill, 255), fillAlpha));
    }
    if (config.espBoxes) {
        if (config.espBoxStyle == 1) {
            DrawCornerBox(draw, boxMin, boxMax, entityColor, config.espOutline, config.espGlow,
                          config.espBoxThickness, config.espCornerLength);
        } else {
            DrawFullBox(draw, boxMin, boxMax, entityColor, config.espOutline, config.espGlow,
                        config.espBoxThickness);
        }
    }

    // Health bar on the left of the figure: black backing, dark track, coloured fill rising from
    // the bottom. The preview figure stands at a fixed sample health (55 %), the same partial bar
    // the reference preview shows.
    if (config.espHealth) {
        constexpr float kBarWidth = 3.0f;
        constexpr float kSampleHealth = 0.55f;
        // The bar sits at a fixed inset on the left of the canvas, as in the reference window.
        const float barLeft = x + 12.0f;
        if (barLeft + kBarWidth < maxX) {
            const float top = minY;
            const float bottom = maxY;
            draw->AddRectFilled(ImVec2(barLeft - 1.0f, top - 1.0f),
                                ImVec2(barLeft + kBarWidth + 1.0f, bottom + 1.0f),
                                IM_COL32(0, 0, 0, 235));
            draw->AddRectFilled(ImVec2(barLeft, top), ImVec2(barLeft + kBarWidth, bottom),
                                IM_COL32(22, 22, 28, 255));
            const float fillTop = bottom - (bottom - top) * kSampleHealth;
            draw->AddRectFilled(ImVec2(barLeft, fillTop), ImVec2(barLeft + kBarWidth, bottom),
                                FromRgb(config.espColorHealth, 255));
        }
    }

    // Equipped-item label, right-aligned at the bottom right of the canvas.
    const char* label = skin.weapon.empty() ? "Weapon" : skin.weapon.c_str();
    const ImVec2 labelSize = ImGui::CalcTextSize(label);
    const float labelX = std::max(x + 4.0f, x + width - 10.0f - labelSize.x);
    const float labelY = y + height - 10.0f - labelSize.y;
    draw->AddText(ImVec2(labelX, labelY), kText, label);
}
