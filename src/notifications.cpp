#include "notifications.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr double kSlideIn = 0.18;
constexpr double kFadeOut = 0.30;
constexpr std::size_t kMaxVisible = 8;
constexpr std::size_t kMaxChars = 120;

ImU32 AccentFor(int kind) {
    switch (kind) {
        case 1: return IM_COL32(0x5C, 0xD3, 0x9B, 255);  // hit
        case 2: return IM_COL32(0xE8, 0x5C, 0x5C, 255);  // kill
        case 3: return IM_COL32(0xE8, 0xB4, 0x5C, 255);  // warning
        default: return IM_COL32(0x6E, 0x9E, 0xE8, 255);  // info
    }
}

std::string Clipped(const std::string& text, std::size_t limit = kMaxChars) {
    if (text.size() <= limit) return text;
    return text.substr(0, limit - 3) + "...";
}

float EaseOut(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t);
}

}  // namespace

void Notifications::Push(const std::string& title, const std::string& text, int kind, double now) {
    Entry entry;
    entry.title = Clipped(title, 48);
    entry.text = Clipped(text);
    entry.kind = std::clamp(kind, 0, 3);
    entry.born = std::isfinite(now) ? now : 0.0;
    m_entries.push_back(std::move(entry));
    while (m_entries.size() > kMaxEntries) m_entries.pop_front();
}

void Notifications::PushHit(const std::string& name, float damage, double now) {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "%s took %.0f damage", name.c_str(),
                  std::isfinite(damage) ? damage : 0.0f);
    Push("hit", buffer, 1, now);
}

void Notifications::PushKill(const std::string& name, double now) {
    Push("kill", name, 2, now);
}

void Notifications::Tick(double now, const Config& config) {
    if (!std::isfinite(now)) return;
    m_clock = now;
    const double hold = std::clamp(static_cast<double>(config.notificationsDuration), 0.5, 20.0);

    for (Entry& entry : m_entries) {
        if (entry.dying < 0.0 && now - entry.born >= hold) entry.dying = now;
    }

    while (!m_entries.empty()) {
        const Entry& oldest = m_entries.front();
        if (oldest.dying >= 0.0 && now - oldest.dying >= kFadeOut) {
            m_entries.pop_front();
        } else {
            break;
        }
    }
    while (m_entries.size() > kMaxEntries) m_entries.pop_front();
}

void Notifications::Draw(ImDrawList* draw, float width, float height, const Config& config) {
    if (draw == nullptr || !config.notificationsEnabled || m_entries.empty()) return;
    if (width < 240.0f || height < 120.0f) return;

    ImFont* font = ImGui::GetFont();
    if (font == nullptr) return;
    const float fontSize = std::min(13.0f, font->FontSize);
    const float titleSize = std::min(14.0f, font->FontSize);

    const float padding = 10.0f;
    const float cardWidth = std::min(280.0f, width - 32.0f);
    const float margin = 12.0f;
    float cursorY = margin;

    // Newest first: walk backwards but lay out downwards from the top edge.
    std::size_t drawn = 0;
    for (auto it = m_entries.rbegin(); it != m_entries.rend() && drawn < kMaxVisible; ++it, ++drawn) {
        const Entry& entry = *it;
        const double age = entry.born >= 0.0 ? (m_clock - entry.born) : 0.0;
        const float slide = EaseOut(static_cast<float>(age / kSlideIn));
        float alpha = 1.0f;
        if (entry.dying >= 0.0) {
            const float fade = static_cast<float>(1.0 - (m_clock - entry.dying) / kFadeOut);
            alpha = std::clamp(fade, 0.0f, 1.0f);
        }
        if (alpha <= 0.0f) continue;

        const ImVec2 titleSizePx = font->CalcTextSizeA(titleSize, FLT_MAX, cardWidth - padding * 2.0f,
                                                      entry.title.c_str());
        const ImVec2 bodySizePx = font->CalcTextSizeA(fontSize, FLT_MAX, cardWidth - padding * 2.0f,
                                                     entry.text.c_str());
        const float cardHeight = padding * 2.0f + titleSizePx.y + 2.0f + bodySizePx.y;

        const float offset = (1.0f - slide) * (cardWidth + margin);
        const float left = width - cardWidth - margin + offset;
        const float top = cursorY;
        cursorY += cardHeight + 6.0f;

        const ImU32 bg = IM_COL32(0x0E, 0x0E, 0x11, static_cast<int>(235.0f * alpha));
        const ImU32 accent = AccentFor(entry.kind);
        const ImU32 accentFaded = (accent & 0x00FFFFFF) | (static_cast<ImU32>(255.0f * alpha) << 24);
        const ImU32 titleColor = IM_COL32(0xEC, 0xEC, 0xEC, static_cast<int>(255.0f * alpha));
        const ImU32 bodyColor = IM_COL32(0xB4, 0xB4, 0xB8, static_cast<int>(255.0f * alpha));

        draw->AddRectFilled(ImVec2(left, top), ImVec2(left + cardWidth, top + cardHeight), bg, 5.0f);
        draw->AddRectFilled(ImVec2(left, top), ImVec2(left + 2.0f, top + cardHeight), accentFaded, 1.0f);
        draw->AddText(font, titleSize, ImVec2(left + padding, top + padding), titleColor, entry.title.c_str(),
                      nullptr, cardWidth - padding * 2.0f);
        draw->AddText(font, fontSize, ImVec2(left + padding, top + padding + titleSizePx.y + 2.0f),
                      bodyColor, entry.text.c_str(), nullptr, cardWidth - padding * 2.0f);
    }
}
