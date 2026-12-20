#include "waypoints.hpp"

#include "mocha_core.h"
#include "offsets_roblox.hpp"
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

// Same look as the Matcha widgets in app.cpp (filled square toggle, value-right slider), rebuilt
// here from the shared ImGui theme colours so this card matches the rest of the menu.
ImU32 MixPacked(ImU32 from, ImU32 to, float amount) {
    const auto channel = [&](int shift) {
        const float a = static_cast<float>((from >> shift) & 0xFF);
        const float b = static_cast<float>((to >> shift) & 0xFF);
        return static_cast<ImU32>(std::clamp(a + (b - a) * amount, 0.0f, 255.0f) + 0.5f);
    };
    return IM_COL32(channel(IM_COL32_R_SHIFT), channel(IM_COL32_G_SHIFT),
                    channel(IM_COL32_B_SHIFT), channel(IM_COL32_A_SHIFT));
}

bool MatchaToggle(const char* label, bool* value) {
    ImGui::PushID(label);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float w = std::max(ImGui::GetContentRegionAvail().x, 40.0f);
    const float height = 24.0f;
    const bool pressed = ImGui::InvisibleButton("##row", ImVec2(w, height));
    if (pressed) *value = !*value;
    if (ImGui::IsItemHovered()) {
        draw->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + height), IM_COL32(255, 255, 255, 12), 5.0f);
    }
    const float box = 18.0f;
    const ImVec2 boxMin(pos.x, pos.y + (height - box) * 0.5f);
    const ImVec2 boxMax(boxMin.x + box, boxMin.y + box);
    const ImU32 accent = ImGui::GetColorU32(style.Colors[ImGuiCol_SliderGrab]);
    const ImU32 background = ImGui::GetColorU32(style.Colors[ImGuiCol_WindowBg]);
    const ImU32 fill = *value ? MixPacked(accent, background, 0.62f)
                              : ImGui::GetColorU32(style.Colors[ImGuiCol_FrameBg]);
    draw->AddRectFilled(boxMin, boxMax, fill, 5.0f);
    draw->AddRect(boxMin, boxMax,
                  *value ? accent : ImGui::GetColorU32(style.Colors[ImGuiCol_Border]), 5.0f, 0, 1.0f);
    draw->AddText(ImVec2(boxMax.x + 10.0f, pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f),
                  ImGui::GetColorU32(*value ? style.Colors[ImGuiCol_Text]
                                            : style.Colors[ImGuiCol_TextDisabled]),
                  label);
    ImGui::PopID();
    return pressed;
}

bool MatchaSlider(const char* label, float* value, float low, float high, const char* fmt) {
    ImGui::PushID(label);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float rowHeight = 32.0f;
    const bool pressed = ImGui::InvisibleButton("##slider", ImVec2(width, rowHeight));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;
    if ((pressed || active) && width > 1.0f) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - pos.x) / width, 0.0f, 1.0f);
        const float next = low + t * (high - low);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }
    char text[64];
    std::snprintf(text, sizeof(text), fmt, *value);
    const ImVec2 valueSize = ImGui::CalcTextSize(text);
    draw->AddText(pos, ImGui::GetColorU32(style.Colors[ImGuiCol_TextDisabled]), label);
    draw->AddText(ImVec2(pos.x + width - valueSize.x, pos.y),
                  ImGui::GetColorU32(style.Colors[ImGuiCol_Text]), text);
    const float trackY = pos.y + 22.0f;
    const float trackHeight = 4.0f;
    float t = high > low ? (*value - low) / (high - low) : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float handleX = pos.x + width * t;
    draw->AddRectFilled(ImVec2(pos.x, trackY), ImVec2(pos.x + width, trackY + trackHeight),
                        ImGui::GetColorU32(style.Colors[ImGuiCol_FrameBg]), trackHeight * 0.5f);
    const ImU32 fillColor = ImGui::GetColorU32(style.Colors[hovered || active ? ImGuiCol_SliderGrabActive
                                                                               : ImGuiCol_SliderGrab]);
    draw->AddRectFilled(ImVec2(pos.x, trackY), ImVec2(handleX, trackY + trackHeight), fillColor,
                        trackHeight * 0.5f);
    draw->AddRectFilled(ImVec2(handleX - 2.0f, trackY - 5.0f),
                        ImVec2(handleX + 2.0f, trackY + trackHeight + 5.0f),
                        IM_COL32(0xF2, 0xF0, 0xF5, 255), 2.0f);
    ImGui::PopID();
    return changed;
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

void Waypoints::RequestGoto(const Game& game, const Config& config, const Vec3& target, double now) {
    const GameStatus& status = game.Status();
    if (status.primitive == 0) return;
    if (!Finite(target)) return;
    if (config.waypointTween) {
        Vec3 from{};
        bool haveFrom = false;
        for (const Entity& entity : game.Entities()) {
            if (entity.isLocal && Finite(entity.center)) {
                from = entity.center;
                haveFrom = true;
                break;
            }
        }
        if (!haveFrom) return;
        const Vec3 delta = target - from;
        const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        const float speed = std::clamp(config.waypointTweenSpeed, 1.0f, 5000.0f);
        if (!(distance > 0.05f) || !std::isfinite(distance)) return;
        m_tweenActive = true;
        m_tweenFrom = from;
        m_tweenTo = target;
        m_tweenStart = now;
        m_tweenSpeed = speed;
        m_tweenDuration = static_cast<double>(distance / speed);
        return;
    }
    // Direct goto: one root translation write, validated and tagged as an explicit user action.
    game.WriteTagged(Game::WriteTag::Other, status.primitive + RbxOffsets::PrimitivePosition,
                     &target, sizeof(target));
}

void Waypoints::Tick(const Game& game, const Config& config, double now, bool writesAllowed) {
    if (!m_tweenActive) return;
    if (!writesAllowed || !config.waypointTween) {
        m_tweenActive = false;
        return;
    }
    const GameStatus& status = game.Status();
    if (status.primitive == 0) {
        m_tweenActive = false;
        return;
    }
    double t = m_tweenDuration > 1.0e-6 ? (now - m_tweenStart) / m_tweenDuration : 1.0;
    t = std::clamp(t, 0.0, 1.0);
    Vec3 position{m_tweenFrom.x + (m_tweenTo.x - m_tweenFrom.x) * static_cast<float>(t),
                  m_tweenFrom.y + (m_tweenTo.y - m_tweenFrom.y) * static_cast<float>(t),
                  m_tweenFrom.z + (m_tweenTo.z - m_tweenFrom.z) * static_cast<float>(t)};
    if (!Finite(position)) {
        m_tweenActive = false;
        return;
    }
    game.WriteTagged(Game::WriteTag::Other, status.primitive + RbxOffsets::PrimitivePosition,
                     &position, sizeof(position));
    if (t >= 1.0) m_tweenActive = false;
}

// Reference Waypoint card: All pill + "+", Name field, Create, Search, "Waypoints / Sort: Oldest"
// list, Remove / Goto, Tween goto / Tween speed, Visualize waypoint.
void Waypoints::DrawList(const Game& game, Config& config, bool& changed) {
    changed = false;
    ImGui::PushID("##waypoints");

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.16f, 0.52f, 1.0f));
    if (ImGui::SmallButton("All")) {
        m_selected = -1;
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("+")) {
        m_newName[0] = '\0';
    }

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##wp_name", "Name", m_newName, sizeof(m_newName));
    if (ImGui::Button("Create", ImVec2(-1.0f, 0.0f))) {
        AddFromLocal(game, m_newName);
        changed = true;
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##wp_search", "Search...", m_search, sizeof(m_search));

    ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "Waypoints");
    const ImVec2 sortSize = ImGui::CalcTextSize("Sort: Oldest");
    ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - sortSize.x + ImGui::GetCursorPosX(),
                             0.0f));
    ImGui::TextDisabled("Sort: Oldest");

    std::string filter = m_search;
    std::transform(filter.begin(), filter.end(), filter.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    ImGui::BeginChild("##wp_list", ImVec2(0.0f, 150.0f), ImGuiChildFlags_Borders);
    int shown = 0;
    for (std::size_t index = 0; index < m_points.size(); ++index) {
        if (!filter.empty()) {
            std::string lower = m_points[index].name;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(filter) == std::string::npos) continue;
        }
        ++shown;
        ImGui::PushID(static_cast<int>(index));
        if (ImGui::Selectable(m_points[index].name.c_str(), m_selected == static_cast<int>(index))) {
            m_selected = static_cast<int>(index);
        }
        ImGui::PopID();
    }
    if (shown == 0) {
        ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "No saved waypoints");
    }
    ImGui::EndChild();

    ImGui::BeginDisabled(m_selected < 0 || m_selected >= static_cast<int>(m_points.size()));
    if (ImGui::Button("Remove", ImVec2(120.0f, 0.0f))) {
        Remove(static_cast<std::size_t>(m_selected));
        m_selected = -1;
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Goto", ImVec2(120.0f, 0.0f))) {
        const std::vector<Point>& points = m_points;
        if (m_selected >= 0 && m_selected < static_cast<int>(points.size())) {
            RequestGoto(game, config, points[static_cast<std::size_t>(m_selected)].position,
                        static_cast<double>(GetTickCount64()) * 0.001);
        }
    }
    ImGui::EndDisabled();

    changed |= MatchaToggle("Tween goto", &config.waypointTween);
    changed |= MatchaSlider("Tween speed", &config.waypointTweenSpeed, 1.0f, 5000.0f, "%.2f");
    changed |= MatchaToggle("Visualize waypoint", &config.waypointVisualize);
    ImGui::PopID();
}
