#pragma once

#include "config.hpp"
#include "game.hpp"

struct ImDrawList;
class Friends;

// Top-down radar drawn straight onto the background draw list, bottom-left of the client rect.
// Rotation comes from the view matrix's forward axis (the negated m[12..14] row that WorldToScreen
// already uses for depth), never from the camera CFrame, which this build cannot read.
void DrawRadar(ImDrawList* draw, const Game& game, const Config& config, const Friends* friends,
               float width, float height);
