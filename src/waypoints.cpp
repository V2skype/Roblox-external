#include "waypoints.hpp"

#include "illuminati_core.h"
#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

namespace {

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size,
                        nullptr, nullptr);
    return out;
}

std::filesystem::path FilePath() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::filesystem::path exe(buffer, buffer + length);
    return exe.parent_path() / L"waypoints.ini";
}

bool Finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

}  // namespace

Waypoints::~Waypoints() { ill_waypoints_free(m_store); }

// The list is owned by the Rust core (core/src/store.rs): it parses the `name|x|y|z` format, applies
// the escape rules, the 48-byte label cap and the 200-entry cap. `m_points` is a mirror for
// drawing and the list panel, refreshed after every mutation.
void Waypoints::Refresh() {
    m_points.clear();
    const int count = ill_waypoints_count(m_store);
    for (int index = 0; index < count; ++index) {
        char buffer[128]{};
        if (ill_waypoints_name_at(m_store, index, buffer, static_cast<int>(sizeof(buffer))) < 0) continue;
        const Vec3 position{
            static_cast<float>(ill_waypoints_coordinate(m_store, index, 0)),
            static_cast<float>(ill_waypoints_coordinate(m_store, index, 1)),
            static_cast<float>(ill_waypoints_coordinate(m_store, index, 2))};
        m_points.push_back(Point{std::string(buffer), position});
    }
}

void Waypoints::Load() {
    ill_waypoints_free(m_store);
    m_store = ill_waypoints_load(Narrow(FilePath().wstring()).c_str());
    if (m_store == nullptr) m_store = ill_waypoints_new();  // unusable path: keep an empty list
    Refresh();
}

void Waypoints::Save() const {
    if (m_store == nullptr) return;
    ill_waypoints_save(m_store, Narrow(FilePath().wstring()).c_str());
}

void Waypoints::AddFromLocal(const Game& game, const std::string& name) {
    if (m_store == nullptr) return;
    for (const Entity& entity : game.Entities()) {
        if (!entity.isLocal) continue;
        if (!Finite(entity.center)) return;
        if (ill_waypoints_add(m_store, name.c_str(), entity.center.x, entity.center.y,
                              entity.center.z) == 0) {
            return;  // full list
        }
        Save();
        Refresh();
        return;
    }
}

void Waypoints::Remove(std::size_t index) {
    if (m_store == nullptr) return;
    if (ill_waypoints_remove(m_store, static_cast<int>(index)) == 0) return;
    Save();
    Refresh();
}

void Waypoints::Clear() {
    if (m_store == nullptr) return;
    ill_waypoints_clear(m_store);
    Save();
    Refresh();
}

void Waypoints::Draw(ImDrawList* draw, const Game& game, float width, float height) {
    if (draw == nullptr || m_points.empty()) return;

    Vec3 origin{};
    bool haveOrigin = false;
    for (const Entity& entity : game.Entities()) {
        if (entity.isLocal) {
            origin = entity.center;
            haveOrigin = true;
            break;
        }
    }
    if (!haveOrigin) origin = game.Status().cameraPosition;

    for (const Point& point : m_points) {
        const Vec3 delta = point.position - origin;
        const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (!std::isfinite(distance) || distance > 2000.0f) continue;

        float screenX = 0.0f;
        float screenY = 0.0f;
        if (!game.WorldToScreen(point.position, width, height, screenX, screenY)) continue;
        if (!std::isfinite(screenX) || !std::isfinite(screenY)) continue;
        if (screenX < -64.0f || screenX > width + 64.0f || screenY < -64.0f || screenY > height + 64.0f) continue;

        const ImVec2 centre(screenX, screenY);
        draw->AddQuadFilled(ImVec2(centre.x, centre.y - 7.0f), ImVec2(centre.x + 5.0f, centre.y),
                            ImVec2(centre.x, centre.y + 7.0f), ImVec2(centre.x - 5.0f, centre.y),
                            IM_COL32(0x6E, 0x9E, 0xE8, 230));
        draw->AddQuad(ImVec2(centre.x, centre.y - 7.0f), ImVec2(centre.x + 5.0f, centre.y),
                      ImVec2(centre.x, centre.y + 7.0f), ImVec2(centre.x - 5.0f, centre.y),
                      IM_COL32(0x0A, 0x0A, 0x0D, 255), 1.5f);

        char label[96];
        std::snprintf(label, sizeof(label), "%s  %.0f", point.name.c_str(), distance);
        draw->AddText(ImVec2(centre.x + 8.0f, centre.y - 7.0f), IM_COL32(0xD8, 0xE4, 0xFF, 240), label);
    }
}

void Waypoints::DrawList(const Game& game, bool& changed) {
    changed = false;

    ImGui::SetNextItemWidth(180.0f);
    ImGui::InputTextWithHint("##wp_name", "name", m_newName, sizeof(m_newName));
    ImGui::SameLine();
    if (ImGui::Button("Add here")) {
        AddFromLocal(game, m_newName);
        changed = true;
    }

    if (m_points.empty()) {
        ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.60f, 1.0f), "no waypoints saved");
    }

    std::size_t removeIndex = m_points.size();
    for (std::size_t index = 0; index < m_points.size(); ++index) {
        ImGui::PushID(static_cast<int>(index));
        ImGui::Text("%s", m_points[index].name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) removeIndex = index;
        ImGui::PopID();
    }
    if (removeIndex < m_points.size()) {
        Remove(removeIndex);
        changed = true;
    }

    if (!m_points.empty()) {
        ImGui::Separator();
        if (ImGui::Button("Clear waypoints")) {
            Clear();
            changed = true;
        }
    }
}
