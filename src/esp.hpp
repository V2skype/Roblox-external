#pragma once

#include "config.hpp"
#include "game.hpp"

#include <cstdint>
#include <string>

struct ImDrawList;

// Draws the entity overlay into the given draw list. Coordinates are overlay pixels, i.e. the
// same space the engine view matrix projects into (the Roblox client area). Every primitive is
// kept inside [0, width] x [0, height]; the draw list belongs to the client rect, not the desktop.
//
// The drawing is driven entirely by Config (box style, fill opacity, team colours, health text,
// offscreen arrows) and by Entity (bounds, bones, health, team). Nothing here reads game memory.
void DrawEsp(ImDrawList* draw, const Game& game, const Config& config, float width, float height);

// Which Roblox rig the preview avatar is drawn with. The caller passes the local character's
// rig when it can be read (Game::LocalAvatarRig); R15 is the fallback.
enum class EspPreviewRig { R15, R6 };

// Body colours and label for the ESP preview. The six colours are the local avatar's BodyColors
// when the caller resolved them (`fromLocal`), otherwise the classic R15 block palette seen in
// the reference video (Bright yellow head/arms, Bright blue torso, Br. yellowish green legs).
// `weapon` is the equipped tool name; empty shows the generic "Weapon" label.
struct EspPreviewSkin {
    bool fromLocal = false;
    uint32_t head = 0xF5CD30;
    uint32_t torso = 0x0D69AC;
    uint32_t leftArm = 0xF5CD30;
    uint32_t rightArm = 0xF5CD30;
    uint32_t leftLeg = 0xA4BD47;
    uint32_t rightLeg = 0xA4BD47;
    std::string weapon;
    EspPreviewRig rig = EspPreviewRig::R15;
};

// Draws the Roblox avatar (R15: 15 parts, R6: 6 parts) into the preview rectangle using the
// current ESP settings. Only the elements the reference video shows: the avatar, the optional
// box / fill overlay, the vertical health bar left of the figure and the weapon label at the
// bottom right. Pure layout: it reads no game memory; the caller passes the skin and rig.
void DrawEspPreview(ImDrawList* draw, float x, float y, float width, float height,
                    const Config& config, const EspPreviewSkin& skin);
