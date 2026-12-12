#pragma once

#include "config.hpp"
#include "events.hpp"
#include "game.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>

struct ImDrawList;

// Hit feedback: four diagonal ticks around the crosshair plus a damage number floating upwards.
// Push() is called once per damaged target (the health-delta tracker owns that decision), Tick()
// ages and retires the markers, Draw() renders them.
//
// The anchor is the damaged character itself: the marker projects that entity's head from the
// current view matrix, so the ticks and the number sit over the body that lost health instead of
// at the cursor. A marker whose character has left the entity list is dropped rather than drawn
// in a made-up place. Draw() clamps the anchor so a marker near the edge stays whole, and clips to
// the draw list's display area so nothing can draw outside it.
class HitMarker {
public:
    void Push(const HitEvent& event);
    void Tick(double now);
    void Draw(ImDrawList* draw, const Game& game, const Config& config);

private:
    struct Marker {
        // Stamped by the next Tick that has a clock; Push() carries no time of its own.
        double spawn = -1.0;
        float damage = 0.0f;
        bool killed = false;
        uintptr_t model = 0;  // character the damage was dealt to
    };

    // Oldest first. Capped in Push so the module stays bounded even if Tick stalls.
    std::deque<Marker> m_markers;
    double m_now = 0.0;  // last Tick clock; Draw() ages against it
};
