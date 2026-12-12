#pragma once

#include "config.hpp"

#include <cstddef>
#include <deque>
#include <string>

struct ImDrawList;

// Toast stack drawn straight onto the background draw list, so it is visible while the menu is
// closed. Newest on top, slide in from the right, hold for Config::notificationsDuration, fade out.
// Kinds: 0 info, 1 hit, 2 kill, 3 warning. Entries are copied and length-capped on push.
class Notifications {
public:
    void Push(const std::string& title, const std::string& text, int kind, double now);
    void PushHit(const std::string& name, float damage, double now);
    void PushKill(const std::string& name, double now);

    void Tick(double now, const Config& config);
    void Draw(ImDrawList* draw, float width, float height, const Config& config);

private:
    struct Entry {
        std::string title;
        std::string text;
        int kind = 0;
        double born = 0.0;
        double dying = -1.0;  // set once the fade has started, so it cannot restart
    };

    static constexpr std::size_t kMaxEntries = 48;

    std::deque<Entry> m_entries;
    double m_clock = 0.0;  // last Tick clock; Draw ages against it so both share one time base
};
