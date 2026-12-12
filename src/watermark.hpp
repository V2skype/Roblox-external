#pragma once

#include "config.hpp"
#include "game.hpp"

struct ImDrawList;

// Compact status chip drawn at the top-left of the client area: product name, smoothed FPS,
// the number of tracked (non-local) characters, and a build/state tag. Tick() is the only
// producer of state; Draw() never touches the game and never allocates.
class Watermark {
public:
    void Tick(double now, float frameMs, const Game& game);
    void Draw(ImDrawList* draw, float width, float height, const Config& config);

private:
    enum class State {
        Offline,       // game not resolved
        ForeignBuild,  // resolved, but the offset table describes another build
        Live,          // resolved and the build matches
    };

    void PushSample(float frameMs);
    float AverageFrameMs() const;

    static constexpr int kSmoothingFrames = 30;

    float m_frameMs[kSmoothingFrames]{};
    int m_sampleIndex = 0;
    int m_sampleCount = 0;
    float m_fps = 0.0f;

    State m_state = State::Offline;
    int m_entityCount = 0;
    char m_buildId[24]{};
    double m_now = 0.0;
};
