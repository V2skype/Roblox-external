//! Small state files the overlay keeps next to the exe.
//!
//! Two of them are plain lists that the C++ side used to parse itself: `friends.ini` (one display
//! name per line) and `waypoints.ini` (`name|x|y|z`). Both live here now so the formats, their
//! limits and their validation are in one place and testable without a game.
//!
//! Compatibility matters more than tidiness: existing files must load unchanged, and a save must
//! still produce a file the old reader would have accepted.

use std::path::Path;

/// Upper bound the C++ reader enforced; keeping it here keeps a hand-edited file from growing the
/// list without limit.
pub const MAX_FRIENDS: usize = 512;
pub const MAX_WAYPOINTS: usize = 200;
/// Longest waypoint label in bytes. The overlay's input box is 48 bytes too.
pub const MAX_NAME_BYTES: usize = 48;

const FRIENDS_HEADER: &str = "# one display name per line; these are never targeted";
const WAYPOINTS_HEADER: &str = "# name|x|y|z";

fn write_file(path: &Path, text: &str) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            std::fs::create_dir_all(parent).map_err(|error| error.to_string())?;
        }
    }
    std::fs::write(path, text).map_err(|error| error.to_string())
}

// ---------------------------------------------------------------------------------------------
// friends
// ---------------------------------------------------------------------------------------------

/// Case-insensitive display-name set. Roblox display names are not stable in case, so two entries
/// that differ only by case are the same friend.
#[derive(Debug, Default, Clone)]
pub struct Friends {
    names: Vec<String>,
}

impl Friends {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn parse(text: &str) -> Self {
        let mut friends = Friends::new();
        for raw in text.lines() {
            let name = raw.trim();
            if name.is_empty() || name.starts_with('#') || name.starts_with(';') {
                continue;
            }
            if friends.names.len() >= MAX_FRIENDS {
                break;
            }
            friends.add(name);
        }
        friends
    }

    pub fn to_text(&self) -> String {
        let mut text = String::with_capacity(64 + self.names.iter().map(|n| n.len() + 1).sum::<usize>());
        text.push_str(FRIENDS_HEADER);
        text.push('\n');
        for name in &self.names {
            text.push_str(name);
            text.push('\n');
        }
        text
    }

    pub fn load(path: &Path) -> Result<Self, String> {
        let text = std::fs::read_to_string(path).map_err(|error| error.to_string())?;
        Ok(Friends::parse(&text))
    }

    pub fn save(&self, path: &Path) -> Result<(), String> {
        write_file(path, &self.to_text())
    }

    pub fn contains(&self, name: &str) -> bool {
        let wanted = name.trim().to_lowercase();
        if wanted.is_empty() {
            return false;
        }
        self.names.iter().any(|entry| entry.to_lowercase() == wanted)
    }

    /// Adds a name. Returns false when the list is full, the name is blank, or it is already there.
    pub fn add(&mut self, name: &str) -> bool {
        let name = name.trim();
        if name.is_empty() || self.names.len() >= MAX_FRIENDS || self.contains(name) {
            return false;
        }
        self.names.push(name.to_string());
        true
    }

    /// Removes every entry matching `name` case-insensitively. True when something went.
    pub fn remove(&mut self, name: &str) -> bool {
        let wanted = name.trim().to_lowercase();
        if wanted.is_empty() {
            return false;
        }
        let before = self.names.len();
        self.names.retain(|entry| entry.to_lowercase() != wanted);
        self.names.len() != before
    }

    pub fn len(&self) -> usize {
        self.names.len()
    }

    pub fn is_empty(&self) -> bool {
        self.names.is_empty()
    }

    pub fn name_at(&self, index: usize) -> Option<&str> {
        self.names.get(index).map(String::as_str)
    }
}

// ---------------------------------------------------------------------------------------------
// waypoints
// ---------------------------------------------------------------------------------------------

#[derive(Debug, Clone, PartialEq)]
pub struct Waypoint {
    pub name: String,
    pub x: f32,
    pub y: f32,
    pub z: f32,
}

impl Waypoint {
    fn finite(&self) -> bool {
        self.x.is_finite() && self.y.is_finite() && self.z.is_finite()
    }
}

/// Saved world positions. The file is `name|x|y|z`; `|` inside a name is stored as `\p` and a
/// backslash as `\\`, which is what the C++ writer did.
#[derive(Debug, Default, Clone)]
pub struct Waypoints {
    points: Vec<Waypoint>,
}

/// Escapes the two bytes the format uses. `\r` and `\n` become spaces so one entry stays one line.
fn escape_name(name: &str) -> String {
    let mut out = String::with_capacity(name.len());
    for c in name.chars() {
        match c {
            '|' => out.push_str("\\p"),
            '\\' => out.push_str("\\\\"),
            '\n' | '\r' => out.push(' '),
            other => out.push(other),
        }
    }
    out
}

fn unescape_name(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars();
    while let Some(c) = chars.next() {
        if c == '\\' {
            match chars.next() {
                Some('p') => out.push('|'),
                Some(other) => out.push(other),
                None => break,
            }
        } else {
            out.push(c);
        }
    }
    out
}

/// Truncates to `limit` bytes without splitting a UTF-8 sequence.
fn truncate_name(name: &str, limit: usize) -> String {
    if name.len() <= limit {
        return name.to_string();
    }
    let mut end = limit;
    while end > 0 && !name.is_char_boundary(end) {
        end -= 1;
    }
    name[..end].to_string()
}

fn parse_coordinate(text: &str) -> Option<f32> {
    let value: f32 = text.trim().parse().ok()?;
    value.is_finite().then_some(value)
}

impl Waypoints {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn parse(text: &str) -> Self {
        let mut waypoints = Waypoints::new();
        for raw in text.lines() {
            if waypoints.points.len() >= MAX_WAYPOINTS {
                break;
            }
            let line = raw.trim_end_matches('\r');
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let mut parts = line.splitn(4, '|');
            let (Some(name), Some(x), Some(y), Some(z)) =
                (parts.next(), parts.next(), parts.next(), parts.next())
            else {
                continue;
            };
            let name = unescape_name(name);
            let (Some(x), Some(y), Some(z)) = (
                parse_coordinate(x),
                parse_coordinate(y),
                parse_coordinate(z),
            ) else {
                continue;
            };
            let point = Waypoint { name, x, y, z };
            if point.name.is_empty() || point.name.len() > MAX_NAME_BYTES || !point.finite() {
                continue;
            }
            waypoints.points.push(point);
        }
        waypoints
    }

    pub fn to_text(&self) -> String {
        let mut text = String::with_capacity(32 + self.points.len() * 40);
        text.push_str(WAYPOINTS_HEADER);
        text.push('\n');
        for point in &self.points {
            // Shortest round-trip float form; the old `operator<<` six-significant-digit form
            // still parses here, so files written before this change keep working.
            text.push_str(&escape_name(&point.name));
            text.push('|');
            text.push_str(&point.x.to_string());
            text.push('|');
            text.push_str(&point.y.to_string());
            text.push('|');
            text.push_str(&point.z.to_string());
            text.push('\n');
        }
        text
    }

    pub fn load(path: &Path) -> Result<Self, String> {
        let text = std::fs::read_to_string(path).map_err(|error| error.to_string())?;
        Ok(Waypoints::parse(&text))
    }

    pub fn save(&self, path: &Path) -> Result<(), String> {
        write_file(path, &self.to_text())
    }

    /// Adds a point, truncating the label and refusing non-finite coordinates or a full list.
    /// A blank label becomes the same default the C++ module used.
    pub fn add(&mut self, name: &str, x: f32, y: f32, z: f32) -> bool {
        if self.points.len() >= MAX_WAYPOINTS {
            return false;
        }
        let point = Waypoint {
            name: truncate_name(name.trim(), MAX_NAME_BYTES),
            x,
            y,
            z,
        };
        let mut point = point;
        if point.name.is_empty() {
            point.name = "waypoint".to_string();
        }
        if !point.finite() {
            return false;
        }
        self.points.push(point);
        true
    }

    pub fn remove(&mut self, index: usize) -> bool {
        if index >= self.points.len() {
            return false;
        }
        self.points.remove(index);
        true
    }

    pub fn clear(&mut self) {
        self.points.clear();
    }

    pub fn len(&self) -> usize {
        self.points.len()
    }

    pub fn is_empty(&self) -> bool {
        self.points.is_empty()
    }

    pub fn get(&self, index: usize) -> Option<&Waypoint> {
        self.points.get(index)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn friends_parse_skips_comments_and_blank_lines() {
        let friends = Friends::parse("# header\n\nAlice\n  Bob  \n; note\nCarol\n");
        assert_eq!(friends.len(), 3);
        assert_eq!(friends.name_at(2), Some("Carol"));
        assert!(friends.contains("bob"));
    }

    #[test]
    fn friends_are_case_insensitive_and_deduplicated() {
        let mut friends = Friends::new();
        assert!(friends.add("Jens"));
        assert!(!friends.add("jens"));
        assert!(friends.contains("JENS"));
        assert_eq!(friends.len(), 1);
        assert!(friends.remove("jEnS"));
        assert!(friends.is_empty());
        assert!(!friends.remove("jens"));
    }

    #[test]
    fn friends_refuse_blank_and_overflow() {
        let mut friends = Friends::new();
        assert!(!friends.add("   "));
        for index in 0..MAX_FRIENDS {
            assert!(friends.add(&format!("player{index}")));
        }
        assert!(!friends.add("one-too-many"));
        assert_eq!(friends.len(), MAX_FRIENDS);
    }

    #[test]
    fn friends_file_starts_with_the_old_header() {
        let mut friends = Friends::new();
        friends.add("Alice");
        let text = friends.to_text();
        assert_eq!(text, "# one display name per line; these are never targeted\nAlice\n");
        let reparsed = Friends::parse(&text);
        assert_eq!(reparsed.name_at(0), Some("Alice"));
    }

    #[test]
    fn waypoints_parse_the_existing_format() {
        let text = "# name|x|y|z\nSpawn|10|20|30\n\nBroken|1|2\nNotANumber|a|b|c\n";
        let waypoints = Waypoints::parse(text);
        assert_eq!(waypoints.len(), 1);
        let point = waypoints.get(0).unwrap();
        assert_eq!(point.name, "Spawn");
        assert_eq!((point.x, point.y, point.z), (10.0, 20.0, 30.0));
    }

    #[test]
    fn waypoints_round_trip_names_with_pipes_and_backslashes() {
        let mut waypoints = Waypoints::new();
        assert!(waypoints.add("a|b\\c", 1.5, -2.25, 3.0));
        let text = waypoints.to_text();
        assert!(text.contains("a\\pb\\\\c|1.5|-2.25|3"));
        let reparsed = Waypoints::parse(&text);
        assert_eq!(reparsed.get(0).unwrap().name, "a|b\\c");
        assert_eq!(reparsed.get(0).unwrap().x, 1.5);
    }

    #[test]
    fn waypoints_reject_non_finite_and_empty_names() {
        let mut waypoints = Waypoints::new();
        assert!(!waypoints.add("bad", f32::NAN, 0.0, 0.0));
        assert!(!waypoints.add("bad", 0.0, f32::INFINITY, 0.0));
        assert!(waypoints.add("", 1.0, 2.0, 3.0));
        assert_eq!(waypoints.get(0).unwrap().name, "waypoint");
        assert!(Waypoints::parse("n|nan|0|0\n").is_empty());
    }

    #[test]
    fn waypoint_names_are_truncated_on_a_char_boundary() {
        let mut waypoints = Waypoints::new();
        let long = "é".repeat(40); // 80 bytes
        assert!(waypoints.add(&long, 0.0, 0.0, 0.0));
        let name = &waypoints.get(0).unwrap().name;
        assert!(name.len() <= MAX_NAME_BYTES);
        assert!(name.chars().all(|c| c == 'é'));
    }

    #[test]
    fn waypoint_add_remove_and_cap() {
        let mut waypoints = Waypoints::new();
        for index in 0..MAX_WAYPOINTS {
            assert!(waypoints.add(&format!("p{index}"), index as f32, 0.0, 0.0));
        }
        assert!(!waypoints.add("over", 0.0, 0.0, 0.0));
        assert!(waypoints.remove(0));
        assert!(!waypoints.remove(MAX_WAYPOINTS));
        waypoints.clear();
        assert!(waypoints.is_empty());
    }
}
