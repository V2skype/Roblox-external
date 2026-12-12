#pragma once

#include "game.hpp"

#include <string>

class Friends;

// Character list rendered inside an already-open ImGui window. Rows are sortable only by distance
// (friends last), click selects, the star adds/removes the name from the shared Friends list.
// Everything is read from the frame snapshot; nothing here touches memory.
class PlayerList {
public:
    void DrawContent(const Game& game, Friends& friends);
    const std::string& Selected() const { return m_selected; }

private:
    std::string m_selected;
    char m_filter[64] = "";
};
