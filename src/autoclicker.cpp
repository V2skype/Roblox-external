#include "autoclicker.hpp"

#include <algorithm>
#include <climits>
#include <cmath>

namespace {

// A tap shorter than this must not produce a click, so a single key press cannot fire one.
constexpr double kArmDelaySeconds = 0.150;

// The click rate is a floor/ceiling on whatever the config holds; the panel can edit it live.
constexpr int kMinCps = 1;
constexpr int kMaxCps = 25;

}  // namespace

int AutoClicker::ClicksSent() const { return m_clicks; }

void AutoClicker::Tick(const Config& config, HWND window, double now) {
    if (!std::isfinite(now)) {
        Reset();
        return;
    }
    // m_elapsed only moves forward; a jump backwards would park the deadline far in the future,
    // so the schedule is rebuilt rather than left stalled.
    if (m_lastTick > 0.0 && now < m_lastTick) Reset();
    m_lastTick = now;

    // A partial send in an earlier tick left the button down; retry the release once per frame.
    if (m_buttonHeld) ReleaseButton();

    const int cps = std::clamp(config.autoclickerCps, kMinCps, kMaxCps);

    // VK_LBUTTON is refused as a hotkey: SendInput also updates the async key state, so the
    // module would read its own injected clicks as a held key and latch itself on.
    const bool keyHeld = config.autoclickerKey > 0 && config.autoclickerKey < 256 &&
                         config.autoclickerKey != VK_LBUTTON &&
                         (GetAsyncKeyState(config.autoclickerKey) & 0x8000) != 0;

    // Re-checked every tick: the menu, another app or an alt-tab can take focus mid-hold, and
    // injected clicks must never land outside the game.
    const bool focused = window != nullptr && GetForegroundWindow() == window;

    if (!config.autoclickerEnabled || !keyHeld || !focused) {
        Reset();
        return;
    }

    if (!m_armed || m_window != window || m_cps != cps) {
        m_armed = true;
        m_window = window;
        m_cps = cps;
        // The first deadline is one arm delay out; every later one is a multiple of the interval
        // from this instant, so the rate cannot drift.
        m_nextClick = now + kArmDelaySeconds;
        return;
    }

    if (now < m_nextClick) return;

    SendClick();

    const double interval = 1.0 / static_cast<double>(m_cps);
    m_nextClick += interval;
    if (m_nextClick <= now) {
        // The frame was longer than the interval (or several were): fire once, then jump to the
        // first grid slot still ahead instead of queuing the missed clicks as a burst.
        const double steps = std::floor((now - m_nextClick) / interval) + 1.0;
        m_nextClick += steps * interval;
    }
}

void AutoClicker::SendClick() {
    // Both events in one SendInput call: the up is queued with the down, so no state between
    // them can leave the button pressed.
    INPUT input[2]{};
    input[0].type = INPUT_MOUSE;
    input[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    input[1].type = INPUT_MOUSE;
    input[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;

    m_buttonHeld = true;
    const UINT sent = SendInput(2, input, sizeof(INPUT));

    if (sent == 2) {
        m_buttonHeld = false;
        if (m_clicks < INT_MAX) ++m_clicks;
        return;
    }
    if (sent == 1) {
        // SendInput does not say which event was dropped, so release unconditionally. The down
        // reached the game, so the click counts.
        ReleaseButton();
        if (m_clicks < INT_MAX) ++m_clicks;
        return;
    }

    // Nothing inserted (UIPI mismatch, dead input queue, ...): no down exists to release.
    m_buttonHeld = false;
}

bool AutoClicker::ReleaseButton() {
    INPUT up{};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (SendInput(1, &up, sizeof(INPUT)) == 1) {
        m_buttonHeld = false;
        return true;
    }
    return false;
}

void AutoClicker::Shutdown() {
    // Only a down this module inserted is released; a failure here has already been retried
    // each tick, and m_buttonHeld is the only proof that the release is still ours to send.
    if (m_buttonHeld) ReleaseButton();
    Reset();
}

void AutoClicker::Reset() {
    m_window = nullptr;
    m_armed = false;
    m_cps = 0;
    m_nextClick = 0.0;
    m_lastTick = 0.0;
}
