#include "playerlist.hpp"

#include "friends.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kMaxRows = 200;

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct Row {
    const Entity* entity = nullptr;
    float distance = 0.0f;
    bool friendTag = false;
    bool dead = false;
    std::string name;
};

}  // namespace

void PlayerList::DrawContent(const Game& game, Friends& friends) {
    const GameStatus& status = game.Status();

    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##player_filter", "search", m_filter, sizeof(m_filter));
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.62f, 0.62f, 0.66f, 1.0f), "%zu tracked",
                       game.Entities().size());

    ImGui::Separator();

    Vec3 origin{};
    bool haveOrigin = false;
    for (const Entity& entity : game.Entities()) {
        if (entity.isLocal) {
            origin = entity.center;
            haveOrigin = true;
            break;
        }
    }
    if (!haveOrigin) origin = status.cameraPosition;

    const std::string filter = Lower(m_filter);

    std::vector<Row> rows;
    rows.reserve(game.Entities().size());
    for (const Entity& entity : game.Entities()) {
        if (entity.model == 0 || !entity.valid) continue;

        std::string name = entity.name.empty() ? "?" : entity.name;
        if (!filter.empty() && Lower(name).find(filter) == std::string::npos) continue;

        const float dx = entity.center.x - origin.x;
        const float dy = entity.center.y - origin.y;
        const float dz = entity.center.z - origin.z;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);

        Row row;
        row.entity = &entity;
        row.distance = std::isfinite(distance) ? distance : 0.0f;
        row.friendTag = friends.IsFriend(name);
        row.dead = !(entity.health > 0.0f);
        row.name = std::move(name);
        rows.push_back(std::move(row));
    }

    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.friendTag != b.friendTag) return !a.friendTag;
        return a.distance < b.distance;
    });

    if (rows.size() > kMaxRows) rows.resize(kMaxRows);

    if (rows.empty()) {
        ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.60f, 1.0f), "no characters tracked yet");
    } else {
        ImGui::BeginChild("##player_rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        for (std::size_t index = 0; index < rows.size(); ++index) {
            const Row& row = rows[index];
            ImGui::PushID(static_cast<int>(index));

            const bool selected = !m_selected.empty() && m_selected == row.name;
            if (index % 2 == 1) {
                const ImVec2 start = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    start, ImVec2(start.x + ImGui::GetContentRegionAvail().x, start.y + 22.0f),
                    IM_COL32(0xFF, 0xFF, 0xFF, 10));
            }

            const char* star = row.friendTag ? "*" : " ";
            if (ImGui::SmallButton(star)) friends.Toggle(row.name);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(row.friendTag ? "remove friend" : "mark as friend");
            ImGui::SameLine();

            ImVec4 color(0.82f, 0.82f, 0.86f, 1.0f);
            if (row.dead) color = ImVec4(0.86f, 0.36f, 0.36f, 1.0f);
            else if (row.friendTag) color = ImVec4(0.36f, 0.83f, 0.61f, 1.0f);
            else if (row.entity->isLocal) color = ImVec4(0.96f, 0.96f, 0.96f, 1.0f);

            ImGui::TextColored(color, "%s", row.name.c_str());
            if (ImGui::IsItemClicked()) m_selected = row.name;
            ImGui::SameLine();

            // Health bar, 60 px wide.
            const float fraction = row.entity->maxHealth > 0.0f
                                       ? std::clamp(row.entity->health / row.entity->maxHealth, 0.0f, 1.0f)
                                       : 0.0f;
            const ImVec2 barStart = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(barStart, ImVec2(barStart.x + 60.0f, barStart.y + 8.0f),
                                                      IM_COL32(0x2A, 0x2A, 0x2E, 255), 2.0f);
            ImGui::GetWindowDrawList()->AddRectFilled(
                barStart, ImVec2(barStart.x + 60.0f * fraction, barStart.y + 8.0f),
                fraction > 0.6f ? IM_COL32(0x5C, 0xD3, 0x9B, 255)
                                : (fraction > 0.3f ? IM_COL32(0xE8, 0xB4, 0x5C, 255) : IM_COL32(0xE8, 0x5C, 0x5C, 255)),
                2.0f);
            ImGui::Dummy(ImVec2(66.0f, 8.0f));

            ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.60f, 1.0f), "%5.0f", row.distance);
            if (row.entity->teamKnown && row.entity->team != 0) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.45f, 0.45f, 0.50f, 1.0f), "team %llu",
                                   static_cast<unsigned long long>(row.entity->team));
            }
            if (selected) ImGui::TextColored(ImVec4(0.36f, 0.83f, 0.61f, 1.0f), "selected");

            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    ImGui::Separator();
    if (ImGui::Button("Clear friends")) {
        for (const std::string& name : std::vector<std::string>(friends.Names().begin(),
                                                                friends.Names().end())) {
            friends.Remove(name);
        }
    }
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.60f, 1.0f), "%zu friends", friends.Names().size());
}
