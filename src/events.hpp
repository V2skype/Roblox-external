#pragma once

#include <cstdint>
#include <string>

// One damage event observed by the health-delta tracker in the hit-sound module. The module that
// detects it pushes it; the hit marker and the kill counter consume it. Kept in its own header so
// those never include each other.
struct HitEvent {
    std::string name;       // display name of the damaged character
    float damage = 0.0f;    // health lost since the previous sample
    bool killed = false;    // health reached zero with this event
    uintptr_t model = 0;    // Model address, so the marker can be drawn over that character
};
