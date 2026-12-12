//! Global hotkey state and key naming.
//!
//! The overlay polls the physical keyboard with `GetAsyncKeyState`, which is a syscall per key.
//! The C++ menu used to call it once per key per feature per frame, and the rebind row scanned all
//! 254 codes every frame while waiting for a key. This module samples the whole keyboard once per
//! frame into an array and answers every query from that snapshot, so the cost is one pass no
//! matter how many features read a key.
//!
//! Edge semantics are kept exactly as the C++ module had them: a press is reported to one caller
//! per frame. That matters because several hotkeys can be bound to the same code in the ini, and
//! two features reacting to one key press would double-toggle.

/// Highest virtual-key code `GetAsyncKeyState` documents.
pub const MAX_VK: i32 = 0xFE;
const TABLE: usize = 0x100;

#[link(name = "user32")]
extern "system" {
    fn GetAsyncKeyState(vk: i32) -> i16;
}

/// The C++ module's display names, kept identical so the chips do not change text.
pub fn name(vk: i32) -> &'static str {
    if vk == 0 {
        return "NONE";
    }
    if vk < 0 || vk > MAX_VK {
        return "UNKNOWN";
    }

    const LETTERS: [&str; 26] = [
        "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R",
        "S", "T", "U", "V", "W", "X", "Y", "Z",
    ];
    if (0x41..=0x5A).contains(&vk) {
        return LETTERS[(vk - 0x41) as usize];
    }

    const DIGITS: [&str; 10] = ["0", "1", "2", "3", "4", "5", "6", "7", "8", "9"];
    if (0x30..=0x39).contains(&vk) {
        return DIGITS[(vk - 0x30) as usize];
    }

    const FUNCTION: [&str; 24] = [
        "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "F13", "F14",
        "F15", "F16", "F17", "F18", "F19", "F20", "F21", "F22", "F23", "F24",
    ];
    if (0x70..=0x87).contains(&vk) {
        return FUNCTION[(vk - 0x70) as usize];
    }

    const NUMPAD: [&str; 10] = [
        "NUM0", "NUM1", "NUM2", "NUM3", "NUM4", "NUM5", "NUM6", "NUM7", "NUM8", "NUM9",
    ];
    if (0x60..=0x69).contains(&vk) {
        return NUMPAD[(vk - 0x60) as usize];
    }

    match vk {
        0x01 => "MOUSE1",
        0x02 => "MOUSE2",
        0x04 => "MOUSE3",
        0x05 => "MOUSE4",
        0x06 => "MOUSE5",
        0x03 => "CANCEL",
        0x08 => "BACKSPACE",
        0x09 => "TAB",
        0x0C => "CLEAR",
        0x0D => "ENTER",
        0x10 | 0xA0 => "SHIFT",
        0xA1 => "RSHIFT",
        0x11 | 0xA2 => "CTRL",
        0xA3 => "RCTRL",
        0x12 | 0xA4 => "ALT",
        0xA5 => "RALT",
        0x13 => "PAUSE",
        0x14 => "CAPSLOCK",
        0x1B => "ESCAPE",
        0x20 => "SPACE",
        0x21 => "PAGEUP",
        0x22 => "PAGEDOWN",
        0x23 => "END",
        0x24 => "HOME",
        0x25 => "LEFT",
        0x26 => "UP",
        0x27 => "RIGHT",
        0x28 => "DOWN",
        0x2C => "PRINTSCREEN",
        0x2D => "INSERT",
        0x2E => "DELETE",
        0x5B => "LWIN",
        0x5C => "RWIN",
        0x5D => "MENUKEY",
        0x6A => "NUMMUL",
        0x6B => "NUMPLUS",
        0x6D => "NUMMINUS",
        0x6E => "NUMDOT",
        0x6F => "NUMDIV",
        0x90 => "NUMLOCK",
        0x91 => "SCROLLLOCK",
        0xBA => "SEMICOLON",
        0xBB => "EQUALS",
        0xBC => "COMMA",
        0xBD => "MINUS",
        0xBE => "PERIOD",
        0xBF => "SLASH",
        0xC0 => "TILDE",
        0xDB => "LBRACKET",
        0xDC => "BACKSLASH",
        0xDD => "RBRACKET",
        0xDE => "QUOTE",
        _ => "UNKNOWN",
    }
}

/// Snapshot of the keyboard for one frame.
#[derive(Debug)]
pub struct KeyState {
    down: [bool; TABLE],
    prev: [bool; TABLE],
    consumed: [bool; TABLE],
    /// False until a key has a meaningful previous state. A key held at the first poll (or right
    /// after a focus loss) has nothing to compare against, so it must not report a press.
    known: [bool; TABLE],
    polls: u64,
}

impl Default for KeyState {
    fn default() -> Self {
        Self::new()
    }
}

impl KeyState {
    pub fn new() -> Self {
        KeyState {
            down: [false; TABLE],
            prev: [false; TABLE],
            consumed: [false; TABLE],
            known: [false; TABLE],
            polls: 0,
        }
    }

    /// One frame: reads every key. `sample` is injectable so the state machine can be tested
    /// without a keyboard.
    pub fn poll_with<F>(&mut self, sample: F)
    where
        F: Fn(i32) -> bool,
    {
        for vk in 1..=MAX_VK {
            let index = vk as usize;
            let now = sample(vk);
            if self.known[index] {
                self.prev[index] = self.down[index];
            } else {
                // First observation: seed the previous state with it, so it reads as steady.
                self.prev[index] = now;
                self.known[index] = true;
            }
            self.down[index] = now;
            self.consumed[index] = false;
        }
        self.polls = self.polls.saturating_add(1);
    }

    /// One frame against the real keyboard.
    pub fn poll(&mut self) {
        self.poll_with(|vk| (unsafe { GetAsyncKeyState(vk) } as u16 & 0x8000) != 0);
    }

    /// Focus loss: the stored state no longer matches the keyboard. The next poll records state
    /// without producing an edge, instead of reporting a press for a key that was already held.
    pub fn reset(&mut self) {
        self.known = [false; TABLE];
        self.consumed = [false; TABLE];
    }

    pub fn polls(&self) -> u64 {
        self.polls
    }

    pub fn down(&self, vk: i32) -> bool {
        if vk < 1 || vk > MAX_VK {
            return false;
        }
        self.down[vk as usize]
    }

    /// True once per press. The first caller in the frame takes the edge; later callers in the same
    /// frame get false, which is what the C++ module did and what keeps a doubly-bound key from
    /// toggling two features.
    pub fn pressed(&mut self, vk: i32) -> bool {
        if vk < 1 || vk > MAX_VK {
            return false;
        }
        let index = vk as usize;
        if !self.known[index] || self.consumed[index] {
            return false;
        }
        let edge = self.down[index] && !self.prev[index];
        if edge {
            self.consumed[index] = true;
        }
        edge
    }

    /// True on the frame a held key was released, under the same one-consumer rule.
    pub fn released(&mut self, vk: i32) -> bool {
        if vk < 1 || vk > MAX_VK {
            return false;
        }
        let index = vk as usize;
        if !self.known[index] || self.consumed[index] {
            return false;
        }
        let edge = !self.down[index] && self.prev[index];
        if edge {
            self.consumed[index] = true;
        }
        edge
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_match_the_cpp_table() {
        assert_eq!(name(0), "NONE");
        assert_eq!(name(-1), "UNKNOWN");
        assert_eq!(name(0x41), "A");
        assert_eq!(name(0x5A), "Z");
        assert_eq!(name(0x30), "0");
        assert_eq!(name(0x70), "F1");
        assert_eq!(name(0x87), "F24");
        assert_eq!(name(0x60), "NUM0");
        assert_eq!(name(0x01), "MOUSE1");
        assert_eq!(name(0x02), "MOUSE2");
        assert_eq!(name(0xA2), "CTRL");
        assert_eq!(name(0xA3), "RCTRL");
        assert_eq!(name(0x22), "PAGEDOWN");
        assert_eq!(name(0xDB), "LBRACKET");
        assert_eq!(name(0xFF), "UNKNOWN");
        assert_eq!(name(0x07), "UNKNOWN");
    }

    #[test]
    fn first_poll_never_reports_a_press() {
        let mut keys = KeyState::new();
        keys.poll_with(|_| true);
        assert!(keys.down(0x41));
        assert!(!keys.pressed(0x41), "held at first sample is not a press");
    }

    #[test]
    fn press_is_reported_once() {
        let mut keys = KeyState::new();
        keys.poll_with(|_| false);
        keys.poll_with(|vk| vk == 0x41);
        assert!(keys.pressed(0x41));
        assert!(!keys.pressed(0x41), "second caller in the same frame is refused");
        keys.poll_with(|vk| vk == 0x41);
        assert!(!keys.pressed(0x41), "still held, no new edge");
    }

    #[test]
    fn release_edge_is_reported_once() {
        let mut keys = KeyState::new();
        keys.poll_with(|vk| vk == 0x41);
        keys.poll_with(|_| false);
        assert!(keys.released(0x41));
        assert!(!keys.released(0x41));
    }

    #[test]
    fn reset_suppresses_the_next_edge() {
        let mut keys = KeyState::new();
        keys.poll_with(|_| false);
        keys.reset();
        keys.poll_with(|vk| vk == 0x41);
        assert!(keys.down(0x41));
        assert!(!keys.pressed(0x41), "state after focus loss is unknown, not an edge");
    }

    #[test]
    fn out_of_range_codes_are_refused() {
        let mut keys = KeyState::new();
        keys.poll_with(|_| true);
        assert!(!keys.down(0));
        assert!(!keys.down(-5));
        assert!(!keys.down(0xFF));
        assert!(!keys.pressed(0));
        assert!(!keys.released(0xFF));
    }
}
