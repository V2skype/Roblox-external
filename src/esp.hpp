#pragma once

#include "config.hpp"
#include "game.hpp"

struct ImDrawList;

// Draws the entity overlay into the given draw list. Coordinates are overlay pixels, i.e. the
// same space the engine view matrix projects into (the Roblox client area). Every primitive is
// kept inside [0, width] x [0, height]; the draw list belongs to the client rect, not the desktop.
//
// The drawing is driven entirely by Config (box style, fill opacity, team colours, health text,
// offscreen arrows) and by Entity (bounds, bones, health, team). Nothing here reads game memory.
void DrawEsp(ImDrawList* draw, const Game& game, const Config& config, float width, float height);

// Draws a sample character into a rectangle so the menu can show what the current ESP settings
// look like before they are used on a real target. It uses the same colours, box style, fill and
// chams settings as DrawEsp against a fixed stylised R6 figure; it does not read the game, and it
// is not the local player's avatar texture (an external cannot fetch that).
void DrawEspPreview(ImDrawList* draw, float x, float y, float width, float height,
                    const Config& config);
