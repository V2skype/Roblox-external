//! Frame timing, session clock and counters.
//!
//! The smoothing is the same exponential average the C++ frame loop used (0.9 old / 0.1 new) so
//! the number on screen does not change character when this takes over. The percentile is new:
//! a 600-frame window (about 10 s at 60 fps) so the panel can show the stall that the average
//! hides.

/// Frames kept for the percentile window.
const WINDOW: usize = 600;

#[derive(Debug)]
pub struct Telemetry {
    fps: f64,
    frames: u64,
    session_seconds: f64,
    window: Vec<f32>,
    cursor: usize,
}

impl Default for Telemetry {
    fn default() -> Self {
        Self::new()
    }
}

impl Telemetry {
    pub fn new() -> Self {
        Telemetry {
            fps: 0.0,
            frames: 0,
            session_seconds: 0.0,
            window: Vec::with_capacity(WINDOW),
            cursor: 0,
        }
    }

    /// One frame. `delta_seconds` is clamped to a sane range so a breakpoint or a dragged window
    /// cannot poison the average with a multi-second "frame".
    pub fn frame(&mut self, delta_seconds: f64) {
        if !delta_seconds.is_finite() || delta_seconds <= 0.0 {
            return;
        }
        let delta = delta_seconds.min(10.0);
        let instant = 1.0 / delta;
        if self.fps <= 0.0 {
            self.fps = instant;
        } else {
            self.fps = self.fps * 0.9 + instant * 0.1;
        }
        self.frames = self.frames.saturating_add(1);
        self.session_seconds += delta;

        let ms = (delta * 1000.0) as f32;
        if self.window.len() < WINDOW {
            self.window.push(ms);
        } else {
            self.window[self.cursor] = ms;
            self.cursor = (self.cursor + 1) % WINDOW;
        }
    }

    pub fn fps(&self) -> f64 {
        self.fps
    }

    pub fn frames(&self) -> u64 {
        self.frames
    }

    pub fn session_seconds(&self) -> f64 {
        self.session_seconds
    }

    /// 95th percentile frame time in milliseconds, 0 with no samples. Neumaier-free simple sum of
    /// squares is unnecessary; a sorted copy of at most 600 floats is fine at this rate.
    pub fn frame_ms_p95(&self) -> f64 {
        if self.window.is_empty() {
            return 0.0;
        }
        let mut sorted = self.window.clone();
        sorted.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let index = ((sorted.len() as f64 - 1.0) * 0.95).round() as usize;
        sorted[index.min(sorted.len() - 1)] as f64
    }

    pub fn frame_ms_average(&self) -> f64 {
        if self.window.is_empty() {
            return 0.0;
        }
        let total: f64 = self.window.iter().map(|value| *value as f64).sum();
        total / self.window.len() as f64
    }

    /// Mean of the slowest 1 % of the window (at least one sample), which is the "1 % low" the
    /// panel shows: the stalls a player feels, not the average. Moved here from the C++ panel so
    /// both the number and its window live in one place.
    pub fn frame_ms_low1(&self) -> f64 {
        if self.window.is_empty() {
            return 0.0;
        }
        let mut sorted = self.window.clone();
        sorted.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let worst = (sorted.len() / 100).max(1);
        let total: f64 = sorted[sorted.len() - worst..]
            .iter()
            .map(|value| *value as f64)
            .sum();
        total / worst as f64
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn first_frame_sets_the_rate() {
        let mut telemetry = Telemetry::new();
        telemetry.frame(0.01);
        assert!((telemetry.fps() - 100.0).abs() < 1e-9);
        assert_eq!(telemetry.frames(), 1);
    }

    #[test]
    fn smoothing_matches_the_cpp_average() {
        let mut telemetry = Telemetry::new();
        telemetry.frame(0.01); // 100 fps
        telemetry.frame(0.02); // 50 fps
        let expected = 100.0 * 0.9 + 50.0 * 0.1;
        assert!((telemetry.fps() - expected).abs() < 1e-9);
    }

    #[test]
    fn invalid_deltas_are_ignored() {
        let mut telemetry = Telemetry::new();
        telemetry.frame(f64::NAN);
        telemetry.frame(-1.0);
        telemetry.frame(0.0);
        assert_eq!(telemetry.frames(), 0);
        assert_eq!(telemetry.fps(), 0.0);
    }

    #[test]
    fn long_frame_is_clamped() {
        let mut telemetry = Telemetry::new();
        telemetry.frame(30.0);
        assert!((telemetry.session_seconds() - 10.0).abs() < 1e-9);
        assert!(telemetry.fps() > 0.0);
    }

    #[test]
    fn low1_is_the_mean_of_the_slowest_percent() {
        let mut telemetry = Telemetry::new();
        for _ in 0..99 {
            telemetry.frame(0.001); // 1 ms
        }
        telemetry.frame(0.05); // 50 ms stall
        let low = telemetry.frame_ms_low1();
        // 100 samples -> the worst 1 % is exactly the stall.
        assert!((low - 50.0).abs() < 0.01, "low1 was {low}");
        assert!(telemetry.frame_ms_average() < 2.0);
    }

    #[test]
    fn low1_of_an_empty_window_is_zero() {
        assert_eq!(Telemetry::new().frame_ms_low1(), 0.0);
    }

    #[test]
    fn p95_is_the_high_tail_not_the_median() {
        let mut telemetry = Telemetry::new();
        for _ in 0..99 {
            telemetry.frame(0.001); // 1 ms
        }
        telemetry.frame(0.05); // 50 ms stall
        let p95 = telemetry.frame_ms_p95();
        assert!(p95 >= 1.0 && p95 < 50.0, "p95 was {p95}");
        assert!(telemetry.frame_ms_average() < 2.0);
    }
}
