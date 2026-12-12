#include "aimtest.hpp"

#include <cmath>

namespace {

float Distance(float ax, float ay, float bx, float by) {
    const float dx = bx - ax;
    const float dy = by - ay;
    return std::sqrt(dx * dx + dy * dy);
}

float Median(std::vector<float> values) {
    if (values.empty()) return 0.0f;
    const std::size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(middle),
                     values.end());
    return values[middle];
}

// p in (0,1]; used for the speed figure, where the median understates a flick.
float Percentile(std::vector<float> values, float p) {
    if (values.empty()) return 0.0f;
    std::sort(values.begin(), values.end());
    const std::size_t index = static_cast<std::size_t>(
        std::clamp(p * static_cast<float>(values.size() - 1), 0.0f,
                   static_cast<float>(values.size() - 1)));
    return values[index];
}

}  // namespace

void AimTest::Begin(float width, float height, double now) {
    m_width = std::max(width, 120.0f);
    m_height = std::max(height, 90.0f);
    m_running = true;
    m_trialActive = false;
    m_trials = 0;
    m_hits = 0;
    m_samples.clear();
    m_history.clear();
    m_profile = Profile{};
    m_lastTargetX = -1000.0f;
    m_lastTargetY = -1000.0f;
    m_lastSampleX = m_width * 0.5f;
    m_lastSampleY = m_height * 0.5f;
    Spawn(now);
}

void AimTest::Cancel() {
    m_running = false;
    m_trialActive = false;
    m_samples.clear();
}

void AimTest::Spawn(double now) {
    const float pad = kTargetRadius + 10.0f;
    const float maxX = std::max(m_width - pad, pad + 1.0f);
    const float maxY = std::max(m_height - pad, pad + 1.0f);
    std::uniform_real_distribution<float> xRange(pad, maxX);
    std::uniform_real_distribution<float> yRange(pad, maxY);

    // Keep the new dot away from the previous one and away from the cursor, otherwise a run of
    // no-movement "hits" would be recorded as an incredibly fast hand.
    m_targetX = m_width * 0.5f;
    m_targetY = m_height * 0.5f;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const float x = xRange(m_rng);
        const float y = yRange(m_rng);
        if (Distance(x, y, m_lastTargetX, m_lastTargetY) < 60.0f) continue;
        if (Distance(x, y, m_lastSampleX, m_lastSampleY) < 45.0f) continue;
        m_targetX = x;
        m_targetY = y;
        break;
    }

    m_spawnTime = now;
    m_trialActive = true;
    m_samples.clear();
}

AimTest::Trial AimTest::Analyze(const std::vector<Sample>& samples, float targetX, float targetY,
                                float originX, float originY, double endTimeSeconds, bool clicked) {
    Trial trial;
    trial.travelPx = Distance(originX, originY, targetX, targetY);
    const float endMs = static_cast<float>(std::max(endTimeSeconds, 0.0) * 1000.0);

    if (samples.empty()) {
        trial.settleMs = endMs;
        return trial;
    }

    float closest = Distance(samples.front().x, samples.front().y, targetX, targetY);
    for (const Sample& sample : samples) {
        closest = std::min(closest, Distance(sample.x, sample.y, targetX, targetY));
    }
    trial.hit = clicked && closest <= kSettleRadius;

    for (const Sample& sample : samples) {
        if (Distance(sample.x, sample.y, originX, originY) >= 2.0f) {
            trial.reactionMs = sample.t * 1000.0f;
            break;
        }
    }

    for (std::size_t i = 1; i < samples.size(); ++i) {
        const double dt = static_cast<double>(samples[i].t) - static_cast<double>(samples[i - 1].t);
        if (dt <= 1e-6) continue;
        const float speed =
            Distance(samples[i].x, samples[i].y, samples[i - 1].x, samples[i - 1].y) /
            static_cast<float>(dt);
        if (std::isfinite(speed)) trial.peakSpeed = std::max(trial.peakSpeed, speed);
    }

    const float dx = targetX - originX;
    const float dy = targetY - originY;
    float length = std::sqrt(dx * dx + dy * dy);
    float ux = 1.0f;
    float uy = 0.0f;
    if (length > 1.0f) {
        ux = dx / length;
        uy = dy / length;
    } else {
        length = 1.0f;
    }

    // Sideways wander from the straight line, relative to the pull distance: the number the
    // humanizer's `curve` setting is built from.
    float maxSideways = 0.0f;
    for (const Sample& sample : samples) {
        const float rx = sample.x - originX;
        const float ry = sample.y - originY;
        maxSideways = std::max(maxSideways, std::fabs(rx * -uy + ry * ux));
    }
    trial.curve = maxSideways / length;

    // Distance travelled past the target along the approach line (0 when it never crossed).
    float past = 0.0f;
    for (const Sample& sample : samples) {
        const float along = (sample.x - targetX) * ux + (sample.y - targetY) * uy;
        past = std::max(past, along);
    }
    trial.overshootPx = past;

    // Tremor: the part of each sample that neither of its neighbours explains. A smooth reach
    // leaves a small residual, a shaking hand a large one.
    double residual = 0.0;
    int residuals = 0;
    for (std::size_t i = 1; i + 1 < samples.size(); ++i) {
        const float span = samples[i + 1].t - samples[i - 1].t;
        if (span <= 1e-6f) continue;
        const float a = (samples[i].t - samples[i - 1].t) / span;
        const float px = samples[i - 1].x + (samples[i + 1].x - samples[i - 1].x) * a;
        const float py = samples[i - 1].y + (samples[i + 1].y - samples[i - 1].y) * a;
        const float r = Distance(px, py, samples[i].x, samples[i].y);
        residual += static_cast<double>(r) * r;
        ++residuals;
    }
    trial.tremor = residuals > 0 ? static_cast<float>(std::sqrt(residual / residuals)) : 0.0f;

    bool settled = false;
    for (const Sample& sample : samples) {
        const float ms = sample.t * 1000.0f;
        if (ms < trial.reactionMs) continue;
        if (Distance(sample.x, sample.y, targetX, targetY) <= kSettleRadius) {
            trial.settleMs = ms;
            settled = true;
            break;
        }
    }
    if (!settled) trial.settleMs = endMs;

    return trial;
}

void AimTest::Tick(double now, float cursorX, float cursorY, bool clicked) {
    if (!m_running) return;
    if (!m_trialActive) Spawn(now);

    if (std::isfinite(cursorX) && std::isfinite(cursorY)) {
        if (m_samples.empty()) {
            // The cursor position at the instant the dot appeared is the start of this pull.
            m_originX = cursorX;
            m_originY = cursorY;
        }
        Sample sample;
        sample.x = cursorX;
        sample.y = cursorY;
        sample.t = static_cast<float>(std::max(0.0, now - m_spawnTime));
        m_samples.push_back(sample);
        if (m_samples.size() > 4000) m_samples.erase(m_samples.begin());
        m_lastSampleX = cursorX;
        m_lastSampleY = cursorY;
    }

    const double elapsed = now - m_spawnTime;
    // The click that starts a run must not count as a hit on the first dot.
    if (clicked && elapsed > 0.05) {
        const Trial trial = Analyze(m_samples, m_targetX, m_targetY, m_originX, m_originY, elapsed,
                                    true);
        Commit(trial, now);
        return;
    }

    // An abandoned dot would otherwise leave the run stuck forever.
    if (elapsed > 4.0) {
        const Trial trial = Analyze(m_samples, m_targetX, m_targetY, m_originX, m_originY, elapsed,
                                    false);
        Commit(trial, now);
    }
}

void AimTest::Commit(const Trial& trial, double now) {
    m_history.push_back(trial);
    ++m_trials;
    if (trial.hit) ++m_hits;

    m_lastTargetX = m_targetX;
    m_lastTargetY = m_targetY;
    m_trialActive = false;
    m_samples.clear();

    if (m_trials >= kTrials) {
        Finish();
        return;
    }
    Spawn(now);
}

void AimTest::Finish() {
    m_running = false;
    m_trialActive = false;
    m_samples.clear();

    Profile profile;
    profile.valid = !m_history.empty();
    profile.trials = static_cast<int>(m_history.size());
    profile.hits = m_hits;
    profile.accuracy =
        profile.trials > 0 ? 100.0f * static_cast<float>(m_hits) / static_cast<float>(profile.trials)
                           : 0.0f;
    if (!profile.valid) {
        m_profile = profile;
        return;
    }

    std::vector<float> travel;
    std::vector<float> reaction;
    std::vector<float> settle;
    std::vector<float> speed;
    std::vector<float> curve;
    std::vector<float> tremor;
    std::vector<float> overshoot;
    travel.reserve(m_history.size());
    reaction.reserve(m_history.size());
    settle.reserve(m_history.size());
    speed.reserve(m_history.size());
    curve.reserve(m_history.size());
    tremor.reserve(m_history.size());
    overshoot.reserve(m_history.size());

    for (const Trial& trial : m_history) {
        travel.push_back(trial.travelPx);
        reaction.push_back(trial.reactionMs);
        settle.push_back(trial.settleMs);
        speed.push_back(trial.peakSpeed);
        curve.push_back(trial.curve);
        tremor.push_back(trial.tremor);
        overshoot.push_back(trial.overshootPx);
    }

    profile.travelPx = Median(travel);
    profile.reactionMs = Median(reaction);
    profile.settleMs = Median(settle);
    profile.peakSpeed = Percentile(speed, 0.75f);
    profile.curve = Median(curve);
    profile.tremor = Median(tremor);
    profile.overshootPx = Median(overshoot);

    float mean = 0.0f;
    for (const float value : settle) mean += value;
    mean /= static_cast<float>(settle.size());
    float variance = 0.0f;
    for (const float value : settle) variance += (value - mean) * (value - mean);
    variance /= static_cast<float>(settle.size());
    const float deviation = std::sqrt(variance);
    profile.variance = mean > 1.0f ? std::clamp(deviation / mean, 0.0f, 1.0f) : 0.0f;

    m_profile = profile;
}
