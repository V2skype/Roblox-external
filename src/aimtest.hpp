#pragma once

#include <algorithm>
#include <cstddef>
#include <random>
#include <vector>

// "Quick aim test": a click-the-dot trainer that lives inside the menu and measures how the user
// actually moves the mouse, so the Humanizer can imitate that hand instead of a hand-tuned guess.
//
// It measures, per trial: reaction time (target spawn -> first real movement), settle time
// (movement -> on target), peak speed, sideways curve, hand tremor, overshoot past the target and
// the spread of those times across trials. Apply turns the medians into Humanizer settings.
//
// Pure math over canvas-local pixels and a caller-supplied monotonic clock: no Win32, no game
// state, and it never moves the cursor. The menu feeds it ImGui's mouse position and click.
class AimTest {
public:
    static constexpr float kTargetRadius = 18.0f;  // canvas px
    static constexpr float kSettleRadius = 11.0f;  // a pull counts as landed inside this
    static constexpr int kTrials = 12;

    struct Trial {
        bool hit = false;
        float travelPx = 0.0f;
        float reactionMs = 0.0f;
        float settleMs = 0.0f;
        float peakSpeed = 0.0f;   // px/s
        float curve = 0.0f;       // max sideways offset / pull distance
        float tremor = 0.0f;      // px RMS residual around the smoothed path
        float overshootPx = 0.0f; // px past the target along the approach
    };

    struct Profile {
        bool valid = false;
        int trials = 0;
        int hits = 0;
        float accuracy = 0.0f;    // %
        float travelPx = 0.0f;    // median pull distance the profile was measured over
        float reactionMs = 0.0f;  // median
        float settleMs = 0.0f;    // median
        float peakSpeed = 0.0f;   // 75th percentile
        float curve = 0.0f;       // median sideways offset fraction
        float tremor = 0.0f;      // median px
        float overshootPx = 0.0f; // median px, 0 when the cursor never crossed the target
        float variance = 0.0f;    // 0..1 coefficient of variation of the settle time
    };

    struct Sample {
        float x = 0.0f;
        float y = 0.0f;
        float t = 0.0f;  // seconds since the target appeared
    };

    // Starts a fresh run of kTrials targets inside a canvas of this size.
    void Begin(float width, float height, double now);

    // Discards the run in progress; the last finished profile is kept.
    void Cancel();

    // Samples the cursor once per frame. `clicked` is true on the frame the left button went down
    // over the canvas. Spawns the next target by itself until kTrials is reached.
    void Tick(double now, float cursorX, float cursorY, bool clicked);

    bool Running() const { return m_running; }
    bool TrialActive() const { return m_running && m_trialActive; }
    int TrialsDone() const { return m_trials; }
    int Hits() const { return m_hits; }
    float TargetX() const { return m_targetX; }
    float TargetY() const { return m_targetY; }
    float SecondsUntilSpawn(double now) const {
        return static_cast<float>(std::max(0.0, m_spawnTime - now));
    }
    const std::vector<Sample>& Samples() const { return m_samples; }
    const Profile& LastProfile() const { return m_profile; }

    // Pure: one trial's numbers from its raw samples. Public so the math can be checked without
    // the menu.
    static Trial Analyze(const std::vector<Sample>& samples, float targetX, float targetY,
                         float originX, float originY, double endTimeSeconds, bool clicked);

private:
    void Spawn(double now);
    void Commit(const Trial& trial, double now);
    void Finish();

    bool m_running = false;
    bool m_trialActive = false;
    float m_width = 100.0f;
    float m_height = 100.0f;
    float m_targetX = 0.0f;
    float m_targetY = 0.0f;
    float m_lastTargetX = -1000.0f;
    float m_lastTargetY = -1000.0f;
    float m_originX = 0.0f;
    float m_originY = 0.0f;
    float m_lastSampleX = 0.0f;
    float m_lastSampleY = 0.0f;
    double m_spawnTime = 0.0;
    int m_trials = 0;
    int m_hits = 0;
    std::vector<Sample> m_samples;
    std::vector<Trial> m_history;
    Profile m_profile;
    std::mt19937 m_rng{0x71a5c0deu};
};
