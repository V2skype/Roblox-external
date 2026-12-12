//! Colour tokens and theme presets for the menu.
//!
//! The C++ front end used to hardcode the palette as `const ImVec4` literals plus a single mutable
//! accent. That means the "theme" was whatever the last build happened to bake in, and a preset
//! could only change the accent. Here the whole token set is data: eight `0xRRGGBB` values that
//! can be edited, replaced by a built-in preset, or written to and read from a file. The C++ side
//! asks for resolved colours once per rebuild and does not know the defaults.
//!
//! Derived colours (the brighter accent used for hover, slider thumbs and check marks) are
//! computed here too, so a caller cannot drift from the token it came from.

use std::fmt::Write as _;
use std::path::Path;

/// Token order. The C++ side indexes by these positions, so they must stay stable.
pub const BACKGROUND: usize = 0;
pub const PANEL: usize = 1;
pub const FIELD: usize = 2;
pub const BORDER: usize = 3;
pub const BORDER_STRONG: usize = 4;
pub const ACCENT: usize = 5;
pub const TEXT: usize = 6;
pub const MUTED: usize = 7;
pub const TOKEN_COUNT: usize = 8;

/// Keys written to a preset file, in token order. Used for both save and load, so a file cannot
/// contain a key this module would not read back.
pub const TOKEN_KEYS: [&str; TOKEN_COUNT] = [
    "background",
    "panel",
    "field",
    "border",
    "border_strong",
    "accent",
    "text",
    "muted",
];

/// Display names, shown verbatim in the appearance panel.
pub const TOKEN_NAMES: [&str; TOKEN_COUNT] = [
    "Background",
    "Panel",
    "Field",
    "Border",
    "Border strong",
    "Accent",
    "Text",
    "Muted text",
];

/// The default palette, sampled from the artwork the tool ships as its character figure: cream-gold
/// hair (225, 221, 186), a slate-violet outfit (102, 96, 112) and pale warm skin. Window #121017,
/// panels #1A1820, fields #15131A, borders #2C2833 / #3F3948, muted #9C94A2, accent #E4B85F.
pub const DEFAULT_TOKENS: [u32; TOKEN_COUNT] = [
    0x121017, 0x1A1820, 0x15131A, 0x2C2833, 0x3F3948, 0xE4B85F, 0xF0E9DD, 0x9C94A2,
];

/// The measured magenta palette the menu used before the figure theme, kept as a preset so the old
/// look is one click away and an ini written by an older build still resolves to it.
pub const ILLUMINATI_TOKENS: [u32; TOKEN_COUNT] = [
    0x18171D, 0x212025, 0x1C1B22, 0x2D2C31, 0x37363C, 0xB607AE, 0xD4D3DA, 0x8A898F,
];

/// The blue palette the menu carried briefly, kept last so its preset index is stable.
pub const SAPPHIRE_TOKENS: [u32; TOKEN_COUNT] = [
    0x0F141C, 0x161E2A, 0x111823, 0x24303F, 0x31435A, 0x3FA9F5, 0xDCE7F5, 0x7F92A8,
];

/// Built-in presets. The first one is the default, so "reset" is just applying preset 0.
pub const PRESETS: [(&str, [u32; TOKEN_COUNT]); 9] = [
    ("Aurelia", DEFAULT_TOKENS),
    ("Illuminati", ILLUMINATI_TOKENS),
    (
        "AMOLED",
        [0x000000, 0x0B0B0E, 0x121216, 0x1E1E23, 0x2B2B31, 0xB607AE, 0xE8E7EE, 0x7C7B84],
    ),
    (
        "Violet",
        [0x15131B, 0x1F1C29, 0x191723, 0x2C2838, 0x392F4C, 0x8B5CF6, 0xD8D5E4, 0x8C89A0],
    ),
    (
        "Cyan",
        [0x101619, 0x182226, 0x12191C, 0x25333A, 0x2E4048, 0x06B6D4, 0xD3E3E8, 0x7E9299],
    ),
    (
        "Emerald",
        [0x101714, 0x18211D, 0x121A16, 0x25322C, 0x2E4038, 0x22C55E, 0xD4E6DA, 0x7E9486],
    ),
    (
        "Ember",
        [0x191210, 0x241A17, 0x1C1512, 0x372823, 0x473430, 0xFF5722, 0xEADCD6, 0x98857E],
    ),
    (
        "Mono",
        [0x141416, 0x1D1D20, 0x171719, 0x2A2A2E, 0x35353A, 0xD4D3DA, 0xEDECF1, 0x8F8E95],
    ),
    ("Sapphire", SAPPHIRE_TOKENS),
];

#[derive(Clone, Debug, PartialEq)]
pub struct Theme {
    tokens: [u32; TOKEN_COUNT],
}

impl Default for Theme {
    fn default() -> Self {
        Self {
            tokens: DEFAULT_TOKENS,
        }
    }
}

impl Theme {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn from_preset(index: usize) -> Option<Self> {
        PRESETS.get(index).map(|(_, tokens)| Theme { tokens: *tokens })
    }

    pub fn token(&self, index: usize) -> Option<u32> {
        self.tokens.get(index).copied()
    }

    /// Accepts any 32-bit value but masks to RGB, so a colour picker cannot produce a token that
    /// would round-trip differently through the file or the ini.
    pub fn set_token(&mut self, index: usize, rgb: u32) -> bool {
        match self.tokens.get_mut(index) {
            Some(slot) => {
                *slot = rgb & 0xFFFFFF;
                true
            }
            None => false,
        }
    }

    pub fn tokens(&self) -> [u32; TOKEN_COUNT] {
        self.tokens
    }

    /// The brighter accent the active controls use. Same arithmetic as the C++ helper it replaces
    /// (+0.11 red, +0.08 green, +0.11 blue, clamped) so the default theme looks unchanged.
    pub fn accent_bright(&self) -> u32 {
        lighten(self.tokens[ACCENT], 0.11, 0.08, 0.11)
    }

    /// Accent mixed towards the panel colour, used for the faint accent fill behind active rows.
    pub fn accent_soft(&self) -> u32 {
        mix(self.tokens[ACCENT], self.tokens[PANEL], 0.22)
    }

    pub fn apply_preset(&mut self, index: usize) -> bool {
        match Self::from_preset(index) {
            Some(theme) => {
                self.tokens = theme.tokens;
                true
            }
            None => false,
        }
    }

    /// Writes the preset file. Returns `Err` with a reason the caller can log rather than silently
    /// leaving a stale file behind.
    pub fn save(&self, path: &Path) -> Result<(), String> {
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent).map_err(|error| error.to_string())?;
            }
        }
        let mut text = String::with_capacity(256);
        text.push_str("# illuminati theme v1\n");
        for (index, key) in TOKEN_KEYS.iter().enumerate() {
            let _ = writeln!(text, "{key}=0x{:06X}", self.tokens[index]);
        }
        std::fs::write(path, text).map_err(|error| error.to_string())
    }

    /// Reads a preset file into this theme. Unknown keys are ignored and missing tokens keep their
    /// current value, so a file written by an older build still loads.
    pub fn load(&mut self, path: &Path) -> Result<usize, String> {
        let text = std::fs::read_to_string(path).map_err(|error| error.to_string())?;
        let mut applied = 0usize;
        for line in text.lines() {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let Some((key, value)) = line.split_once('=') else {
                continue;
            };
            let key = key.trim();
            let value = value.trim();
            let Some(index) = TOKEN_KEYS.iter().position(|known| *known == key) else {
                continue;
            };
            if let Some(rgb) = parse_rgb(value) {
                self.tokens[index] = rgb;
                applied += 1;
            }
        }
        if applied == 0 {
            return Err("no tokens in file".to_string());
        }
        Ok(applied)
    }
}

/// `0xRRGGBB`, `#RRGGBB` or a plain decimal. Rejects anything that does not fit 24 bits rather
/// than truncating a typo into a different colour.
pub fn parse_rgb(text: &str) -> Option<u32> {
    let cleaned = text.trim();
    let digits = cleaned
        .strip_prefix("0x")
        .or_else(|| cleaned.strip_prefix("0X"))
        .or_else(|| cleaned.strip_prefix('#'))
        .unwrap_or(cleaned);
    let value = if digits.len() <= 6 && !digits.is_empty() {
        u32::from_str_radix(digits, 16).ok()?
    } else {
        return None;
    };
    if value > 0xFFFFFF {
        return None;
    }
    Some(value)
}

/// Uniform lift, `amount` in 0..1 of the 0..255 range.
pub fn lighten_amount(rgb: u32, amount: f32) -> u32 {
    lighten(rgb, amount, amount, amount)
}

fn lighten(rgb: u32, red: f32, green: f32, blue: f32) -> u32 {
    let channel = |shift: u32, amount: f32| {
        let base = ((rgb >> shift) & 0xFF) as f32;
        (base + amount * 255.0).round().clamp(0.0, 255.0) as u32
    };
    (channel(16, red) << 16) | (channel(8, green) << 8) | channel(0, blue)
}

/// Blend two tokens. `amount` is clamped to 0..1. Exported so the overlay derives its text tints
/// and title band from the tokens here instead of repeating this arithmetic in C++.
pub fn mix(from: u32, to: u32, amount: f32) -> u32 {
    let amount = amount.clamp(0.0, 1.0);
    let channel = |shift: u32| {
        let a = ((from >> shift) & 0xFF) as f32;
        let b = ((to >> shift) & 0xFF) as f32;
        (a + (b - a) * amount).round().clamp(0.0, 255.0) as u32
    };
    (channel(16) << 16) | (channel(8) << 8) | channel(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_is_the_figure_palette() {
        let theme = Theme::new();
        assert_eq!(theme.token(ACCENT), Some(0xE4B85F));
        assert_eq!(theme.token(BACKGROUND), Some(0x121017));
    }

    #[test]
    fn the_sapphire_palette_is_still_available() {
        assert_eq!(
            Theme::from_preset(PRESETS.len() - 1).unwrap().tokens(),
            SAPPHIRE_TOKENS
        );
    }

    #[test]
    fn the_measured_magenta_palette_is_still_a_preset() {
        assert_eq!(Theme::from_preset(1).unwrap().tokens(), ILLUMINATI_TOKENS);
    }

    #[test]
    fn accent_bright_matches_the_cpp_arithmetic() {
        // #E4B85F + 0.11 / 0.08 / 0.11, rounded to 8-bit (255, 204, 123) is what the C++ fallback
        // multiplies into the hover and slider colours.
        assert_eq!(Theme::new().accent_bright(), 0xFFCC7B);
    }

    #[test]
    fn tokens_are_masked_to_rgb() {
        let mut theme = Theme::new();
        assert!(theme.set_token(ACCENT, 0xFF112233));
        assert_eq!(theme.token(ACCENT), Some(0x112233));
    }

    #[test]
    fn out_of_range_index_is_refused() {
        let mut theme = Theme::new();
        assert_eq!(theme.token(TOKEN_COUNT), None);
        assert!(!theme.set_token(99, 0));
    }

    #[test]
    fn every_preset_has_a_valid_accent() {
        for (name, tokens) in PRESETS {
            assert!(tokens[ACCENT] <= 0xFFFFFF, "{name} accent out of range");
            assert!(tokens[BACKGROUND] <= 0xFFFFFF, "{name} background out of range");
        }
    }

    #[test]
    fn save_then_load_round_trips_every_token() {
        let dir = std::env::temp_dir().join("illuminati_core_theme_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("round_trip.theme");

        let mut source = Theme::new();
        source.apply_preset(3); // Violet
        source.set_token(TEXT, 0x010203);
        source.save(&path).unwrap();

        let mut loaded = Theme::from_preset(6).unwrap(); // Ember, so the load really overwrites
        let applied = loaded.load(&path).unwrap();
        assert_eq!(applied, TOKEN_COUNT);
        assert_eq!(loaded.tokens(), source.tokens());

        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn partial_file_keeps_untouched_tokens() {
        let dir = std::env::temp_dir().join("illuminati_core_theme_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("partial.theme");
        std::fs::write(&path, "# older build\naccent=0x123456\nunknown=7\n").unwrap();

        let mut theme = Theme::new();
        let applied = theme.load(&path).unwrap();
        assert_eq!(applied, 1);
        assert_eq!(theme.token(ACCENT), Some(0x123456));
        assert_eq!(theme.token(BORDER), Some(0x2C2833));

        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn garbage_file_is_an_error() {
        let dir = std::env::temp_dir().join("illuminati_core_theme_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("garbage.theme");
        std::fs::write(&path, "nothing useful here\n").unwrap();
        assert!(Theme::new().load(&path).is_err());
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn rgb_parsing_accepts_the_three_forms_and_rejects_overflow() {
        assert_eq!(parse_rgb("0xB607AE"), Some(0xB607AE));
        assert_eq!(parse_rgb("#00ff10"), Some(0x00FF10));
        assert_eq!(parse_rgb("123ABC"), Some(0x123ABC));
        assert_eq!(parse_rgb("0x1FFFFFF"), None);
        assert_eq!(parse_rgb(""), None);
        assert_eq!(parse_rgb("zzz"), None);
    }

    #[test]
    fn apply_preset_out_of_range_is_refused() {
        let mut theme = Theme::new();
        assert!(!theme.apply_preset(PRESETS.len()));
        assert_eq!(theme.tokens(), DEFAULT_TOKENS);
    }
}
