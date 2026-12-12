#pragma once

// Key polling and the rebindable key-chip row for the ImGui menu.
//
// Down()/Pressed() poll the physical keyboard and mouse through GetAsyncKeyState, so they
// report the same state whether or not the overlay window has focus. Capture() draws one
// settings row (label left, key chip right) and edits a Config key field in place.

namespace keys {

// Static, human-readable name: "F2", "MOUSE5", "CTRL", "PAGEUP". "NONE" for 0, "UNKNOWN"
// for a code this module has no name for.
const char* Name(int vk);

// True while the key is held.
bool Down(int vk);

// True on the frame the key went down. A key that has not been sampled yet reports false,
// so a stale or unknown state can never produce a phantom press.
bool Pressed(int vk);

// True while a Capture() row is waiting for a key. The app should skip hotkey handling
// while this is set, otherwise the key being bound would also toggle its own feature.
bool Capturing();

// One menu row. Click the chip, then press a key to bind it. Esc cancels; the mouse buttons
// bind like any other key. `width` is the chip width in pixels. Returns true when `vk`
// actually changed.
bool Capture(const char* label, int& vk, float width);

}  // namespace keys
