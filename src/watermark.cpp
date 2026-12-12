#include "watermark.hpp"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace {

// Presentation constants only; nothing here describes game memory.
const ImU32 kCard = IM_COL32(10, 10, 13, 214);
const ImU32 kAccent = IM_COL32(57, 211, 140, 255);
const ImU32 kName = IM_COL32(238, 238, 244, 255);
const ImU32 kMetric = IM_COL32(190, 196, 206, 255);
const ImU32 kBuild = IM_COL32(132, 138, 150, 255);
const ImU32 kDivider = IM_COL32(64, 70, 80, 210);
const ImU32 kLive = IM_COL32(96, 214, 118, 255);
const ImU32 kForeign = IM_COL32(232, 196, 88, 255);
const ImU32 kOffline = IM_COL32(226, 96, 88, 255);

constexpr float kMargin = 10.0f;      // distance from the client rect edges, pixels
constexpr float kPadX = 9.0f;
constexpr float kPadY = 5.0f;
constexpr float kMarker = 6.0f;       // accent square, pixels
constexpr float kMarkerGap = 7.0f;
constexpr float kSegmentGap = 8.0f;   // space on each side of a divider
constexpr float kCardRounding = 6.0f;
constexpr float kTextSize = 13.0f;

// Heuristic caps: ignore a nonsensical zero/negative frame time and stop one long hitch from
// dominating the 30-frame average for the next half second.
constexpr float kMinSampleMs = 0.05f;
constexpr float kMaxSampleMs = 1000.0f;

}  // namespace

void Watermark::Tick(double now, float frameMs, const Game& game) {
    m_now = now;

    if (std::isfinite(frameMs) && frameMs > 0.0f) {
        PushSample(std::clamp(frameMs, kMinSampleMs, kMaxSampleMs));
        const float average = AverageFrameMs();
        m_fps = (average > 0.0f) ? 1000.0f / average : 0.0f;
    }

    const GameStatus& status = game.Status();
    if (!status.resolved) {
        m_state = State::Offline;
    } else if (!status.buildMatches) {
        m_state = State::ForeignBuild;
    } else {
        m_state = State::Live;
    }

    int tracked = 0;
    for (const Entity& entity : game.Entities()) {
        if (entity.valid && !entity.isLocal) ++tracked;
    }
    m_entityCount = tracked;

    m_buildId[0] = '\0';
    constexpr std::size_t kMaxBuildId = sizeof(m_buildId) - 1;
    if (status.resolved && !status.buildId.empty() && status.buildId.size() <= kMaxBuildId) {
        std::snprintf(m_buildId, sizeof(m_buildId), "%s", status.buildId.c_str());
    }
}

void Watermark::PushSample(float frameMs) {
    m_frameMs[m_sampleIndex] = frameMs;
    m_sampleIndex = (m_sampleIndex + 1) % kSmoothingFrames;
    if (m_sampleCount < kSmoothingFrames) ++m_sampleCount;
}

float Watermark::AverageFrameMs() const {
    if (m_sampleCount <= 0) return 0.0f;
    float sum = 0.0f;
    for (int i = 0; i < m_sampleCount; ++i) sum += m_frameMs[i];
    return sum / static_cast<float>(m_sampleCount);
}

void Watermark::Draw(ImDrawList* draw, float width, float height, const Config& config) {
    if (draw == nullptr || !config.watermarkEnabled) return;
    if (width < 64.0f || height < 24.0f) return;

    ImFont* font = ImGui::GetFont();
    if (font == nullptr || font->FontSize <= 0.0f) return;

    // Never upscale past the baked atlas size, so the chip stays crisp at any UI scale.
    const float textSize = std::min(kTextSize, font->FontSize);

    char fpsText[16];
    if (m_fps > 0.0f) {
        const int fps = static_cast<int>(std::lround(std::clamp(m_fps, 0.0f, 9999.0f)));
        std::snprintf(fpsText, sizeof(fpsText), "FPS %d", fps);
    } else {
        std::snprintf(fpsText, sizeof(fpsText), "FPS --");
    }

    char entityText[24];
    std::snprintf(entityText, sizeof(entityText), "ENT %d", m_entityCount);

    const char* tagText = "OFFLINE";
    ImU32 tagColor = kOffline;
    if (m_state == State::Live) {
        tagText = "LIVE";
        tagColor = kLive;
    } else if (m_state == State::ForeignBuild) {
        tagText = "BUILD";
        tagColor = kForeign;
    }

    struct Segment {
        const char* text;
        ImU32 color;
    };

    Segment segments[5];
    int segmentCount = 0;
    segments[segmentCount++] = {"ROBLOX EXTERNAL", kName};
    segments[segmentCount++] = {fpsText, kMetric};
    segments[segmentCount++] = {entityText, kMetric};
    segments[segmentCount++] = {tagText, tagColor};
    if (m_buildId[0] != '\0') segments[segmentCount++] = {m_buildId, kBuild};

    const float lineHeight = font->CalcTextSizeA(textSize, FLT_MAX, 0.0f, "Ag").y;

    float segmentsWidth = 0.0f;
    for (int i = 0; i < segmentCount; ++i) {
        segmentsWidth += font->CalcTextSizeA(textSize, FLT_MAX, 0.0f, segments[i].text).x;
        if (i + 1 < segmentCount) segmentsWidth += kSegmentGap * 2.0f + 1.0f;
    }

    const float cardWidth = kPadX * 2.0f + kMarker + kMarkerGap + segmentsWidth;
    const float cardHeight = kPadY * 2.0f + std::max(kMarker, lineHeight);
    if (cardWidth + 2.0f > width || cardHeight + 2.0f > height) return;

    float x = kMargin;
    float y = kMargin;
    if (x + cardWidth > width) x = width - cardWidth;
    if (y + cardHeight > height) y = height - cardHeight;
    x = std::max(0.0f, x);
    y = std::max(0.0f, y);

    // The accent border slowly pulses while the game is not fully usable, so a red chip reads
    // as "still waiting" rather than as a static dead frame.
    int borderAlpha = 205;
    if (m_state != State::Live) {
        const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(m_now) * 3.0f);
        borderAlpha = 120 + static_cast<int>(pulse * 120.0f);
    }

    const ImVec2 cardMin(x, y);
    const ImVec2 cardMax(x + cardWidth, y + cardHeight);
    draw->AddRectFilled(cardMin, cardMax, kCard, kCardRounding);
    draw->AddRect(cardMin, cardMax, IM_COL32(57, 211, 140, borderAlpha), kCardRounding, 0, 1.0f);

    const float markerY = y + (cardHeight - kMarker) * 0.5f;
    const ImVec2 markerMin(x + kPadX, markerY);
    draw->AddRectFilled(markerMin, ImVec2(markerMin.x + kMarker, markerMin.y + kMarker), kAccent,
                        1.5f);

    const float textY = y + (cardHeight - lineHeight) * 0.5f;
    const float dividerMidY = textY + lineHeight * 0.5f;
    const float dividerHalf = lineHeight * 0.3f;

    float cursorX = x + kPadX + kMarker + kMarkerGap;
    for (int i = 0; i < segmentCount; ++i) {
        draw->AddText(font, textSize, ImVec2(cursorX, textY), segments[i].color, segments[i].text);
        cursorX += font->CalcTextSizeA(textSize, FLT_MAX, 0.0f, segments[i].text).x;
        if (i + 1 < segmentCount) {
            const float dividerX = cursorX + kSegmentGap + 0.5f;
            draw->AddLine(ImVec2(dividerX, dividerMidY - dividerHalf),
                          ImVec2(dividerX, dividerMidY + dividerHalf), kDivider, 1.0f);
            cursorX += kSegmentGap * 2.0f + 1.0f;
        }
    }
}
