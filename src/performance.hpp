#pragma once

#include "config.hpp"
#include "game.hpp"
#include "illuminati_core.h"

#include <array>

struct ImDrawList;

// Frame-time panel for the top-left corner: current/average/1 % low FPS, frame time, tracked entity
// count, the game's scan state and a 240-sample sparkline with a 16.7 ms guide. Fixed storage, no
// allocation per frame. Only drawn while Config::performanceOverlay is on.
class Performance {
public:
    Performance() = default;
    ~Performance();
    Performance(const Performance&) = delete;
    Performance& operator=(const Performance&) = delete;

    void Tick(double now, const Game& game);
    void Draw(ImDrawList* draw, float width, float height, const Config& config);
    double ReadsPerSecond() const { return m_readsPerSecond; }

private:
    static constexpr int kSamples = 240;

    // Raw samples are kept only for the sparkline; every number printed comes from the Rust
    // telemetry (core/src/telemetry.rs), so there is one definition of "average" and "1 % low".
    std::array<float, kSamples> m_frameMs{};
    int m_cursor = 0;
    int m_filled = 0;
    double m_lastTick = -1.0;
    IllTelemetry* m_telemetry = nullptr;

    double m_fps = 0.0;
    float m_averageMs = 16.7f;
    float m_onePercentLowMs = 16.7f;
    int m_entityCount = 0;
    std::string m_state = "idle";

    // ReadProcessMemory calls per second, sampled once a second from Game::ReadCallCount().
    std::uint64_t m_readsAtSample = 0;
    double m_readsSampleTime = -1.0;
    double m_readsPerSecond = 0.0;
};
