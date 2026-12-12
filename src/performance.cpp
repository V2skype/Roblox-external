#include "performance.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

constexpr float kGuideMs = 1000.0f / 60.0f;

std::string StateOf(const GameStatus& status) {
    if (!status.resolved) {
        return status.failReason.empty() ? "not resolved" : status.failReason;
    }
    if (!status.buildKnown) return "build unknown";
    if (!status.buildMatches) return "build mismatch";
    return "live";
}

}  // namespace

Performance::~Performance() {
    ill_telemetry_free(m_telemetry);
    m_telemetry = nullptr;
}

void Performance::Tick(double now, const Game& game) {
    if (m_telemetry == nullptr) m_telemetry = ill_telemetry_new();

    if (m_lastTick >= 0.0 && now > m_lastTick) {
        const float ms = static_cast<float>((now - m_lastTick) * 1000.0f);
        m_frameMs[m_cursor] = std::clamp(ms, 0.05f, 1000.0f);
        m_cursor = (m_cursor + 1) % kSamples;
        m_filled = std::min(m_filled + 1, kSamples);
        // The core clamps and rejects invalid deltas itself, so the raw value goes in.
        ill_telemetry_frame(m_telemetry, now - m_lastTick);
    }
    m_lastTick = now;

    if (m_filled == 0) return;

    m_fps = ill_telemetry_fps(m_telemetry);
    m_averageMs = static_cast<float>(ill_telemetry_frame_ms_average(m_telemetry));
    m_onePercentLowMs = static_cast<float>(ill_telemetry_frame_ms_low1(m_telemetry));

    m_entityCount = 0;
    for (const Entity& entity : game.Entities()) {
        if (entity.valid && !entity.isLocal) ++m_entityCount;
    }
    m_state = StateOf(game.Status());

    // Cost of the process reads, sampled once a second: the number that moves when the refresh
    // cadence changes, so an optimisation is visible instead of taken on faith.
    const std::uint64_t reads = game.ReadCallCount();
    if (m_readsSampleTime < 0.0) {
        m_readsSampleTime = now;
        m_readsAtSample = reads;
    } else if (now - m_readsSampleTime >= 1.0) {
        m_readsPerSecond = static_cast<double>(reads - m_readsAtSample) / (now - m_readsSampleTime);
        m_readsAtSample = reads;
        m_readsSampleTime = now;
    }
}

void Performance::Draw(ImDrawList* draw, float width, float height, const Config& config) {
    if (draw == nullptr || !config.performanceOverlay) return;
    if (width < 260.0f || height < 150.0f) return;

    ImFont* font = ImGui::GetFont();
    if (font == nullptr) return;
    const float fontSize = std::min(13.0f, font->FontSize);
    const float bigSize = fontSize * 1.7f;

    const float panelWidth = 210.0f;
    const float panelHeight = 118.0f;
    // Watermark occupies 12..40 at the top-left; drop below it instead of drawing over it.
    const float topOffset = config.watermarkEnabled ? 44.0f : 12.0f;
    const ImVec2 topLeft(12.0f, topOffset);
    const ImVec2 bottomRight(topLeft.x + panelWidth, topLeft.y + panelHeight);

    draw->AddRectFilled(topLeft, bottomRight, IM_COL32(0x0B, 0x0B, 0x0E, 210), 6.0f);
    draw->AddRect(topLeft, bottomRight, IM_COL32(0x2F, 0x2F, 0x33, 235), 6.0f, 0, 1.0f);

    const float averageFps = static_cast<float>(m_fps);
    const float currentMs = m_filled > 0 ? m_frameMs[(m_cursor + kSamples - 1) % kSamples] : 0.0f;
    const float currentFps = currentMs > 0.0f ? 1000.0f / currentMs : 0.0f;
    const float lowFps = m_onePercentLowMs > 0.0f ? 1000.0f / m_onePercentLowMs : 0.0f;

    const bool slow = averageFps > 0.0f && averageFps < 45.0f;
    const ImU32 accent = slow ? IM_COL32(0xE8, 0x5C, 0x5C, 255) : IM_COL32(0x5C, 0xD3, 0x9B, 255);

    char line[96];
    std::snprintf(line, sizeof(line), "%.0f fps", currentFps);
    draw->AddText(font, bigSize, ImVec2(topLeft.x + 10.0f, topLeft.y + 6.0f), accent, line);

    std::snprintf(line, sizeof(line), "avg %.0f  low %.0f  %.1f ms", averageFps, lowFps, currentMs);
    draw->AddText(font, fontSize, ImVec2(topLeft.x + 10.0f, topLeft.y + 32.0f),
                  IM_COL32(0xC8, 0xC8, 0xCC, 255), line);

    std::snprintf(line, sizeof(line), "ent %d  reads %.0f/s", m_entityCount, m_readsPerSecond);
    draw->AddText(font, fontSize, ImVec2(topLeft.x + 10.0f, topLeft.y + 46.0f),
                  IM_COL32(0x96, 0x96, 0x9E, 255), line);
    std::snprintf(line, sizeof(line), "%s", m_state.c_str());
    draw->AddText(font, fontSize, ImVec2(topLeft.x + 10.0f, topLeft.y + 58.0f),
                  IM_COL32(0x7E, 0x7E, 0x86, 255), line);

    // Sparkline: newest sample on the right edge.
    const ImVec2 graphTop(topLeft.x + 10.0f, topLeft.y + 78.0f);
    const ImVec2 graphBottom(bottomRight.x - 10.0f, topLeft.y + 108.0f);
    const float graphHeight = graphBottom.y - graphTop.y;
    draw->AddRectFilled(graphTop, graphBottom, IM_COL32(0x12, 0x12, 0x15, 200), 2.0f);

    const int count = std::max(1, m_filled);
    for (int i = 0; i < count; ++i) {
        const int index = (m_cursor - count + i + kSamples * 2) % kSamples;
        const float ms = m_frameMs[index];
        const float t = std::clamp(ms / 50.0f, 0.0f, 1.0f);
        const float x = graphTop.x + (graphBottom.x - graphTop.x) * (static_cast<float>(i) / static_cast<float>(count));
        const float y = graphBottom.y - graphHeight * t;
        const ImVec2 column(x, y);
        const ImU32 color = ms > 33.0f ? IM_COL32(0xE8, 0x5C, 0x5C, 190) : IM_COL32(0x5C, 0xD3, 0x9B, 170);
        draw->AddRectFilled(ImVec2(column.x, column.y), ImVec2(column.x + 1.0f, graphBottom.y), color);
    }

    const float guide = graphBottom.y - graphHeight * std::clamp(kGuideMs / 50.0f, 0.0f, 1.0f);
    draw->AddLine(ImVec2(graphTop.x, guide), ImVec2(graphBottom.x, guide), IM_COL32(0x9A, 0x9A, 0xA2, 120), 1.0f);
}
