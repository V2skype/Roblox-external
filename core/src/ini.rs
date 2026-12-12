//! The overlay's configuration document.
//!
//! Format is the flat `key=value` ini the C++ side has always written: one pair per line, keys
//! lowercased, `#` and `;` start a comment line, empty lines ignored, first `=` splits. The
//! document keeps insertion order so a save rewrites the file in the order the caller set the
//! keys, which is what makes a round-trip byte-comparable instead of just semantically equal.

/// Ordered key/value document. Keys are stored lowercased because the C++ reader lowercases every
/// key before matching, so `Aim_FOV` and `aim_fov` are the same setting there and must be here.
#[derive(Debug, Default, Clone)]
pub struct IniDocument {
    entries: Vec<(String, String)>,
    /// Optional leading comment line, written as `# <header>`. The file has always opened with
    /// one; keeping it in the document means a save still produces the same first line.
    header: Option<String>,
}

impl IniDocument {
    pub fn new() -> Self {
        Self::default()
    }

    /// Parses the file format described above. Lines that the C++ reader would ignore (blank,
    /// comment, missing `=`, empty key, empty value) are ignored here too, so Load behaves
    /// identically on both sides.
    pub fn parse(text: &str) -> Self {
        let mut document = IniDocument::new();
        for raw in text.split('\n') {
            let line = raw.trim_end_matches('\r');
            let trimmed = line.trim();
            if trimmed.is_empty() || trimmed.starts_with('#') || trimmed.starts_with(';') {
                continue;
            }
            let Some((key, value)) = line.split_once('=') else {
                continue;
            };
            let key = key.trim().to_ascii_lowercase();
            let value = value.trim();
            // The C++ reader skips pairs whose value is empty; matching it keeps a document that
            // was hand-edited to `key=` from changing behaviour when loaded by either side.
            if key.is_empty() || value.is_empty() {
                continue;
            }
            document.set(&key, value);
        }
        document
    }

    /// Leading comment line. Empty text clears it, because `# \n` would be a comment the reader
    /// drops anyway and a file that starts with an empty comment is noise.
    pub fn set_header(&mut self, text: &str) {
        let trimmed = text.trim();
        self.header = if trimmed.is_empty() {
            None
        } else {
            Some(trimmed.to_string())
        };
    }

    pub fn header(&self) -> Option<&str> {
        self.header.as_deref()
    }

    /// Serialises back to the file format: `key=value\n`, in insertion order, with the optional
    /// header first.
    pub fn to_text(&self) -> String {
        let mut text = String::with_capacity(self.entries.iter().map(|(k, v)| k.len() + v.len() + 2).sum());
        if let Some(header) = &self.header {
            text.push_str("# ");
            text.push_str(header);
            text.push('\n');
        }
        for (key, value) in &self.entries {
            text.push_str(key);
            text.push('=');
            text.push_str(value);
            text.push('\n');
        }
        text
    }

    pub fn get(&self, key: &str) -> Option<&str> {
        let key = key.to_ascii_lowercase();
        self.entries
            .iter()
            .find(|(existing, _)| *existing == key)
            .map(|(_, value)| value.as_str())
    }

    /// Sets or replaces a key. An empty value is refused because the format cannot represent it
    /// (the reader would drop the line, silently losing the setting).
    pub fn set(&mut self, key: &str, value: &str) -> bool {
        let key = key.trim().to_ascii_lowercase();
        let value = value.trim();
        if key.is_empty() || value.is_empty() {
            return false;
        }
        if let Some(entry) = self.entries.iter_mut().find(|(existing, _)| *existing == key) {
            entry.1 = value.to_string();
        } else {
            self.entries.push((key, value.to_string()));
        }
        true
    }

    pub fn remove(&mut self, key: &str) -> bool {
        let key = key.to_ascii_lowercase();
        let before = self.entries.len();
        self.entries.retain(|(existing, _)| *existing != key);
        self.entries.len() != before
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn key_at(&self, index: usize) -> Option<&str> {
        self.entries.get(index).map(|(key, _)| key.as_str())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_the_flat_format() {
        let text = "# comment\n\nmenu_key=34\naim_fov = 220 \n; other\nbroken line\nempty=\n";
        let document = IniDocument::parse(text);
        assert_eq!(document.get("menu_key"), Some("34"));
        assert_eq!(document.get("aim_fov"), Some("220"));
        assert_eq!(document.get("empty"), None);
        assert_eq!(document.len(), 2);
    }

    #[test]
    fn keys_are_case_insensitive() {
        let mut document = IniDocument::new();
        assert!(document.set("Aim_FOV", "220"));
        assert_eq!(document.get("aim_fov"), Some("220"));
        assert_eq!(document.get("AIM_FOV"), Some("220"));
        assert_eq!(document.len(), 1);
    }

    #[test]
    fn empty_values_are_refused() {
        let mut document = IniDocument::new();
        assert!(!document.set("key", ""));
        assert!(!document.set("", "value"));
        assert!(document.is_empty());
    }

    #[test]
    fn round_trip_preserves_order_and_values() {
        let mut document = IniDocument::new();
        document.set("b_key", "2");
        document.set("a_key", "1");
        document.set("a_key", "3");
        let text = document.to_text();
        assert_eq!(text, "b_key=2\na_key=3\n");

        let reparsed = IniDocument::parse(&text);
        assert_eq!(reparsed.to_text(), text);
    }

    #[test]
    fn header_is_written_first_and_round_trips() {
        let mut document = IniDocument::new();
        document.set_header("roblox-external settings");
        document.set("a", "1");
        let text = document.to_text();
        assert_eq!(text, "# roblox-external settings\na=1\n");
        let reparsed = IniDocument::parse(&text);
        assert_eq!(reparsed.get("a"), Some("1"));
    }

    #[test]
    fn remove_drops_the_key() {
        let mut document = IniDocument::parse("a=1\nb=2\n");
        assert!(document.remove("A"));
        assert_eq!(document.get("a"), None);
        assert_eq!(document.len(), 1);
    }
}
