#pragma once

#include "config.hpp"

struct ImDrawList;

// Custom overlay crosshair: four arms around a centre dot at (centerX, centerY), in the same
// client pixel space the overlay draws in. Skipped when disabled, when the centre is outside the
// client rect, or when a value needed for the geometry is not finite.
void DrawCrosshair(ImDrawList* draw, const Config& config, float centerX, float centerY,
                   float width, float height);
