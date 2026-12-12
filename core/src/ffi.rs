//! C ABI. Everything the overlay calls lives here; nothing above this module knows about raw
//! pointers.
//!
//! Conventions, so the C++ side stays simple:
//! * Handles are opaque pointers returned by `*_new`/`*_load` and released by the matching
//!   `*_free`. A null handle is always refused rather than dereferenced.
//! * String-returning calls copy into a caller buffer, NUL-terminate it, and return the number of
//!   bytes copied. A null buffer, a zero capacity, or an overlong value returns -1 and writes
//!   nothing, so a short buffer is a visible failure instead of a truncated setting.
//! * Paths are UTF-8. The overlay builds them from its own install directory.

use core::ffi::c_char;
use std::ffi::CStr;
use std::path::Path;

use crate::ini::IniDocument;
use crate::keys::{self, KeyState};
use crate::store;
use crate::telemetry::Telemetry;

const VERSION: &str = env!("CARGO_PKG_VERSION");

// Built once and kept alive for the process lifetime, so the pointer handed out is stable and
// never points at freed memory. The version text stays in Cargo.toml instead of being duplicated
// in a literal that could drift from the crate.
static VERSION_C: std::sync::OnceLock<std::ffi::CString> = std::sync::OnceLock::new();

fn version_string() -> *const c_char {
    VERSION_C
        .get_or_init(|| std::ffi::CString::new(VERSION).unwrap_or_default())
        .as_ptr()
}

fn copy_out(text: &str, out: *mut c_char, capacity: i32) -> i32 {
    if out.is_null() || capacity <= 0 {
        return -1;
    }
    let bytes = text.as_bytes();
    // Need room for the value plus the terminator.
    if bytes.len() + 1 > capacity as usize {
        return -1;
    }
    unsafe {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), out as *mut u8, bytes.len());
        *out.add(bytes.len()) = 0;
    }
    bytes.len() as i32
}

/// Reads a caller-supplied NUL-terminated string, or None when the pointer is null or the bytes
/// are not UTF-8.
unsafe fn read_str<'a>(text: *const c_char) -> Option<&'a str> {
    if text.is_null() {
        return None;
    }
    CStr::from_ptr(text).to_str().ok()
}

// ---------------------------------------------------------------------------------------------
// version
// ---------------------------------------------------------------------------------------------

#[no_mangle]
pub extern "C" fn ill_core_version() -> *const c_char {
    version_string()
}

// ---------------------------------------------------------------------------------------------
// config document
// ---------------------------------------------------------------------------------------------

/// Boxed document handed to the caller as an opaque pointer.
pub struct IllIni {
    document: IniDocument,
}

#[no_mangle]
pub extern "C" fn ill_ini_new() -> *mut IllIni {
    Box::into_raw(Box::new(IllIni {
        document: IniDocument::new(),
    }))
}

/// Loads and parses `path`. Returns null when the file cannot be read, which the caller treats as
/// "no settings yet" - the same outcome as the old `ifstream` failure path.
#[no_mangle]
pub unsafe extern "C" fn ill_ini_load(path: *const c_char) -> *mut IllIni {
    let Some(path) = read_str(path) else {
        return std::ptr::null_mut();
    };
    let Ok(text) = std::fs::read_to_string(Path::new(path)) else {
        return std::ptr::null_mut();
    };
    let mut document = IniDocument::parse(&text);
    // The comment line is not part of parse(); keep the file's own header if it has one, so a
    // load/save round trip does not delete it.
    if let Some(first) = text.lines().next() {
        if let Some(header) = first.strip_prefix("# ") {
            document.set_header(header);
        }
    }
    Box::into_raw(Box::new(IllIni { document }))
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_free(document: *mut IllIni) {
    if !document.is_null() {
        drop(Box::from_raw(document));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_set_header(document: *mut IllIni, header: *const c_char) -> i32 {
    let (Some(document), Some(header)) = (document.as_mut(), read_str(header)) else {
        return -1;
    };
    document.document.set_header(header);
    0
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_set(
    document: *mut IllIni,
    key: *const c_char,
    value: *const c_char,
) -> i32 {
    let (Some(document), Some(key), Some(value)) =
        (document.as_mut(), read_str(key), read_str(value))
    else {
        return -1;
    };
    if document.document.set(key, value) {
        0
    } else {
        -1
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_remove(document: *mut IllIni, key: *const c_char) -> i32 {
    let (Some(document), Some(key)) = (document.as_mut(), read_str(key)) else {
        return -1;
    };
    if document.document.remove(key) {
        0
    } else {
        -1
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_count(document: *const IllIni) -> i32 {
    let Some(document) = document.as_ref() else {
        return 0;
    };
    document.document.len() as i32
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_key_at(
    document: *const IllIni,
    index: i32,
    out: *mut c_char,
    capacity: i32,
) -> i32 {
    let Some(document) = document.as_ref() else {
        return -1;
    };
    if index < 0 {
        return -1;
    }
    match document.document.key_at(index as usize) {
        Some(key) => copy_out(key, out, capacity),
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_value_at(
    document: *const IllIni,
    index: i32,
    out: *mut c_char,
    capacity: i32,
) -> i32 {
    let Some(document) = document.as_ref() else {
        return -1;
    };
    if index < 0 {
        return -1;
    }
    let Some(key) = document.document.key_at(index as usize) else {
        return -1;
    };
    match document.document.get(key) {
        Some(value) => copy_out(value, out, capacity),
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_ini_get(
    document: *const IllIni,
    key: *const c_char,
    out: *mut c_char,
    capacity: i32,
) -> i32 {
    let (Some(document), Some(key)) = (document.as_ref(), read_str(key)) else {
        return -1;
    };
    match document.document.get(key) {
        Some(value) => copy_out(value, out, capacity),
        None => -1,
    }
}

/// Writes the document. Returns 0 on success, -1 when the path is null, unreadable or not UTF-8.
#[no_mangle]
pub unsafe extern "C" fn ill_ini_save(document: *const IllIni, path: *const c_char) -> i32 {
    let (Some(document), Some(path)) = (document.as_ref(), read_str(path)) else {
        return -1;
    };
    match std::fs::write(Path::new(path), document.document.to_text()) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

// ---------------------------------------------------------------------------------------------
// telemetry
// ---------------------------------------------------------------------------------------------

pub struct IllTelemetry {
    state: Telemetry,
}

#[no_mangle]
pub extern "C" fn ill_telemetry_new() -> *mut IllTelemetry {
    Box::into_raw(Box::new(IllTelemetry {
        state: Telemetry::new(),
    }))
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_free(telemetry: *mut IllTelemetry) {
    if !telemetry.is_null() {
        drop(Box::from_raw(telemetry));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_frame(telemetry: *mut IllTelemetry, delta_seconds: f64) {
    if let Some(telemetry) = telemetry.as_mut() {
        telemetry.state.frame(delta_seconds);
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_fps(telemetry: *const IllTelemetry) -> f64 {
    telemetry.as_ref().map_or(0.0, |telemetry| telemetry.state.fps())
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_frame_ms_p95(telemetry: *const IllTelemetry) -> f64 {
    telemetry
        .as_ref()
        .map_or(0.0, |telemetry| telemetry.state.frame_ms_p95())
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_frame_ms_average(telemetry: *const IllTelemetry) -> f64 {
    telemetry
        .as_ref()
        .map_or(0.0, |telemetry| telemetry.state.frame_ms_average())
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_session_seconds(telemetry: *const IllTelemetry) -> f64 {
    telemetry
        .as_ref()
        .map_or(0.0, |telemetry| telemetry.state.session_seconds())
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_frames(telemetry: *const IllTelemetry) -> u64 {
    telemetry.as_ref().map_or(0, |telemetry| telemetry.state.frames())
}

#[no_mangle]
pub unsafe extern "C" fn ill_telemetry_frame_ms_low1(telemetry: *const IllTelemetry) -> f64 {
    telemetry
        .as_ref()
        .map_or(0.0, |telemetry| telemetry.state.frame_ms_low1())
}

// ---------------------------------------------------------------------------------------------
// hotkeys
// ---------------------------------------------------------------------------------------------

/// Keyboard snapshot handed to the caller as an opaque pointer. One per process is enough; the
/// overlay creates it on first use and keeps it for the process lifetime.
pub struct IllKeys {
    state: KeyState,
}

#[no_mangle]
pub extern "C" fn ill_keys_new() -> *mut IllKeys {
    Box::into_raw(Box::new(IllKeys {
        state: KeyState::new(),
    }))
}

#[no_mangle]
pub unsafe extern "C" fn ill_keys_free(keys: *mut IllKeys) {
    if !keys.is_null() {
        drop(Box::from_raw(keys));
    }
}

/// One frame: samples the whole keyboard. Call once per drawn frame, before any query.
#[no_mangle]
pub unsafe extern "C" fn ill_keys_poll(keys: *mut IllKeys) {
    if let Some(keys) = keys.as_mut() {
        keys.state.poll();
    }
}

/// Focus loss: forget the sampled state so the next poll cannot invent a press.
#[no_mangle]
pub unsafe extern "C" fn ill_keys_reset(keys: *mut IllKeys) {
    if let Some(keys) = keys.as_mut() {
        keys.state.reset();
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_keys_down(keys: *const IllKeys, vk: i32) -> i32 {
    keys.as_ref().is_some_and(|keys| keys.state.down(vk)) as i32
}

/// Press edge, consumed by the first caller in the frame.
#[no_mangle]
pub unsafe extern "C" fn ill_keys_pressed(keys: *mut IllKeys, vk: i32) -> i32 {
    keys.as_mut().is_some_and(|keys| keys.state.pressed(vk)) as i32
}

/// Release edge, same one-consumer rule.
#[no_mangle]
pub unsafe extern "C" fn ill_keys_released(keys: *mut IllKeys, vk: i32) -> i32 {
    keys.as_mut().is_some_and(|keys| keys.state.released(vk)) as i32
}

/// Display name for a virtual-key code. Returns the byte count, or -1 on a short buffer.
#[no_mangle]
pub unsafe extern "C" fn ill_keys_name(vk: i32, out: *mut c_char, capacity: i32) -> i32 {
    copy_out(keys::name(vk), out, capacity)
}

// ---------------------------------------------------------------------------------------------
// theme tokens
// ---------------------------------------------------------------------------------------------

pub struct IllTheme {
    theme: Theme,
}

use crate::theme::{self, Theme};

#[no_mangle]
pub extern "C" fn ill_theme_new() -> *mut IllTheme {
    Box::into_raw(Box::new(IllTheme {
        theme: Theme::new(),
    }))
}

/// Built-in preset copied into a fresh theme, or null for an index out of range.
#[no_mangle]
pub extern "C" fn ill_theme_from_preset(index: i32) -> *mut IllTheme {
    if index < 0 {
        return core::ptr::null_mut();
    }
    match Theme::from_preset(index as usize) {
        Some(theme) => Box::into_raw(Box::new(IllTheme { theme })),
        None => core::ptr::null_mut(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_theme_free(theme: *mut IllTheme) {
    if !theme.is_null() {
        drop(Box::from_raw(theme));
    }
}

#[no_mangle]
pub extern "C" fn ill_theme_token_count() -> i32 {
    theme::TOKEN_COUNT as i32
}

#[no_mangle]
pub extern "C" fn ill_theme_preset_count() -> i32 {
    theme::PRESETS.len() as i32
}

/// Display name of a token copied into the caller's buffer. Byte count, or -1.
/// Returned by copy rather than as a borrowed pointer because a Rust `&str` is not NUL-terminated
/// and handing its bytes out as a C string would read past the end.
#[no_mangle]
pub unsafe extern "C" fn ill_theme_token_name(index: i32, out: *mut c_char, capacity: i32) -> i32 {
    if index < 0 || index as usize >= theme::TOKEN_COUNT {
        return -1;
    }
    copy_out(theme::TOKEN_NAMES[index as usize], out, capacity)
}

/// Preset name copied into the caller's buffer. Byte count, or -1.
#[no_mangle]
pub unsafe extern "C" fn ill_theme_preset_name(index: i32, out: *mut c_char, capacity: i32) -> i32 {
    if index < 0 || index as usize >= theme::PRESETS.len() {
        return -1;
    }
    copy_out(theme::PRESETS[index as usize].0, out, capacity)
}

/// `0xRRGGBB` for one token, or -1 for a null handle / bad index.
#[no_mangle]
pub unsafe extern "C" fn ill_theme_get(theme: *const IllTheme, index: i32) -> i32 {
    if index < 0 {
        return -1;
    }
    match theme.as_ref().and_then(|theme| theme.theme.token(index as usize)) {
        Some(value) => value as i32,
        None => -1,
    }
}

/// Masked to RGB. Returns 0 on success, -1 for a null handle or bad index.
#[no_mangle]
pub unsafe extern "C" fn ill_theme_set(theme: *mut IllTheme, index: i32, rgb: i32) -> i32 {
    if index < 0 || rgb < 0 {
        return -1;
    }
    match theme.as_mut() {
        Some(theme) => {
            if theme.theme.set_token(index as usize, rgb as u32) {
                0
            } else {
                -1
            }
        }
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_theme_apply_preset(theme: *mut IllTheme, index: i32) -> i32 {
    if index < 0 {
        return -1;
    }
    match theme.as_mut() {
        Some(theme) => {
            if theme.theme.apply_preset(index as usize) {
                0
            } else {
                -1
            }
        }
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_theme_accent_bright(theme: *const IllTheme) -> i32 {
    match theme.as_ref() {
        Some(theme) => theme.theme.accent_bright() as i32,
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_theme_accent_soft(theme: *const IllTheme) -> i32 {
    match theme.as_ref() {
        Some(theme) => theme.theme.accent_soft() as i32,
        None => -1,
    }
}

/// Blend of two `0xRRGGBB` values. Pure, so the caller does not need a theme document.
#[no_mangle]
pub extern "C" fn ill_theme_mix_rgb(from: i32, to: i32, amount: f32) -> i32 {
    if from < 0 || to < 0 {
        return -1;
    }
    theme::mix(from as u32, to as u32, amount) as i32
}

/// Uniform lift of a `0xRRGGBB` value by `amount` (0..1 of full scale).
#[no_mangle]
pub extern "C" fn ill_theme_lighten_rgb(rgb: i32, amount: f32) -> i32 {
    if rgb < 0 {
        return -1;
    }
    theme::lighten_amount(rgb as u32, amount) as i32
}

#[no_mangle]
pub unsafe extern "C" fn ill_theme_save(theme: *const IllTheme, path: *const c_char) -> i32 {
    let (Some(theme), Some(path)) = (theme.as_ref(), read_str(path)) else {
        return -1;
    };
    match theme.theme.save(Path::new(path)) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Token count written, or -1. The reason is not exposed over the ABI; the caller only needs to
/// know the file was not usable.
#[no_mangle]
pub unsafe extern "C" fn ill_theme_load(theme: *mut IllTheme, path: *const c_char) -> i32 {
    let (Some(theme), Some(path)) = (theme.as_mut(), read_str(path)) else {
        return -1;
    };
    match theme.theme.load(Path::new(path)) {
        Ok(applied) => applied as i32,
        Err(_) => -1,
    }
}

// ---------------------------------------------------------------------------------------------
// friends
// ---------------------------------------------------------------------------------------------

pub struct IllFriends {
    friends: store::Friends,
}

/// Loads `path`. A missing or unreadable file still yields a handle with an empty list, because the
/// overlay's friend list is optional: refusing the handle would make every caller handle two cases.
#[no_mangle]
pub unsafe extern "C" fn ill_friends_load(path: *const c_char) -> *mut IllFriends {
    let friends = match read_str(path) {
        Some(path) => store::Friends::load(Path::new(path)).unwrap_or_default(),
        None => return std::ptr::null_mut(),
    };
    Box::into_raw(Box::new(IllFriends { friends }))
}

#[no_mangle]
pub extern "C" fn ill_friends_new() -> *mut IllFriends {
    Box::into_raw(Box::new(IllFriends {
        friends: store::Friends::new(),
    }))
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_free(friends: *mut IllFriends) {
    if !friends.is_null() {
        drop(Box::from_raw(friends));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_save(friends: *const IllFriends, path: *const c_char) -> i32 {
    let (Some(friends), Some(path)) = (friends.as_ref(), read_str(path)) else {
        return -1;
    };
    match friends.friends.save(Path::new(path)) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_count(friends: *const IllFriends) -> i32 {
    friends.as_ref().map_or(0, |friends| friends.friends.len() as i32)
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_name_at(
    friends: *const IllFriends,
    index: i32,
    out: *mut c_char,
    capacity: i32,
) -> i32 {
    let Some(friends) = friends.as_ref() else {
        return -1;
    };
    if index < 0 {
        return -1;
    }
    match friends.friends.name_at(index as usize) {
        Some(name) => copy_out(name, out, capacity),
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_contains(friends: *const IllFriends, name: *const c_char) -> i32 {
    let (Some(friends), Some(name)) = (friends.as_ref(), read_str(name)) else {
        return 0;
    };
    i32::from(friends.friends.contains(name))
}

/// 1 when the name was added, 0 when it was blank, already present, or the list is full.
#[no_mangle]
pub unsafe extern "C" fn ill_friends_add(friends: *mut IllFriends, name: *const c_char) -> i32 {
    let (Some(friends), Some(name)) = (friends.as_mut(), read_str(name)) else {
        return 0;
    };
    i32::from(friends.friends.add(name))
}

#[no_mangle]
pub unsafe extern "C" fn ill_friends_remove(friends: *mut IllFriends, name: *const c_char) -> i32 {
    let (Some(friends), Some(name)) = (friends.as_mut(), read_str(name)) else {
        return 0;
    };
    i32::from(friends.friends.remove(name))
}

// ---------------------------------------------------------------------------------------------
// waypoints
// ---------------------------------------------------------------------------------------------

pub struct IllWaypoints {
    waypoints: store::Waypoints,
}

#[no_mangle]
pub extern "C" fn ill_waypoints_new() -> *mut IllWaypoints {
    Box::into_raw(Box::new(IllWaypoints {
        waypoints: store::Waypoints::new(),
    }))
}

/// Same contract as `ill_friends_load`: an unreadable file is an empty list, not a null handle.
#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_load(path: *const c_char) -> *mut IllWaypoints {
    let waypoints = match read_str(path) {
        Some(path) => store::Waypoints::load(Path::new(path)).unwrap_or_default(),
        None => return std::ptr::null_mut(),
    };
    Box::into_raw(Box::new(IllWaypoints { waypoints }))
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_free(waypoints: *mut IllWaypoints) {
    if !waypoints.is_null() {
        drop(Box::from_raw(waypoints));
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_save(
    waypoints: *const IllWaypoints,
    path: *const c_char,
) -> i32 {
    let (Some(waypoints), Some(path)) = (waypoints.as_ref(), read_str(path)) else {
        return -1;
    };
    match waypoints.waypoints.save(Path::new(path)) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_count(waypoints: *const IllWaypoints) -> i32 {
    waypoints
        .as_ref()
        .map_or(0, |waypoints| waypoints.waypoints.len() as i32)
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_name_at(
    waypoints: *const IllWaypoints,
    index: i32,
    out: *mut c_char,
    capacity: i32,
) -> i32 {
    let Some(waypoints) = waypoints.as_ref() else {
        return -1;
    };
    if index < 0 {
        return -1;
    }
    match waypoints.waypoints.get(index as usize) {
        Some(point) => copy_out(&point.name, out, capacity),
        None => -1,
    }
}

/// Coordinate of one entry, or 0 when the handle or index is invalid. A real 0 and a refused read
/// are not distinguished because the caller always pairs this with a successful `name_at`, which is
/// what tells it the index exists.
#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_coordinate(
    waypoints: *const IllWaypoints,
    index: i32,
    axis: i32,
) -> f64 {
    let Some(waypoints) = waypoints.as_ref() else {
        return 0.0;
    };
    if index < 0 {
        return 0.0;
    }
    let Some(point) = waypoints.waypoints.get(index as usize) else {
        return 0.0;
    };
    match axis {
        0 => point.x as f64,
        1 => point.y as f64,
        2 => point.z as f64,
        _ => 0.0,
    }
}

/// 1 when added, 0 when the list is full or a coordinate is not finite.
#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_add(
    waypoints: *mut IllWaypoints,
    name: *const c_char,
    x: f64,
    y: f64,
    z: f64,
) -> i32 {
    let (Some(waypoints), Some(name)) = (waypoints.as_mut(), read_str(name)) else {
        return 0;
    };
    i32::from(waypoints.waypoints.add(name, x as f32, y as f32, z as f32))
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_remove(waypoints: *mut IllWaypoints, index: i32) -> i32 {
    let Some(waypoints) = waypoints.as_mut() else {
        return 0;
    };
    if index < 0 {
        return 0;
    }
    i32::from(waypoints.waypoints.remove(index as usize))
}

#[no_mangle]
pub unsafe extern "C" fn ill_waypoints_clear(waypoints: *mut IllWaypoints) {
    if let Some(waypoints) = waypoints.as_mut() {
        waypoints.waypoints.clear();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CString;
    use std::ptr;

    #[test]
    fn version_is_readable() {
        assert!(!ill_core_version().is_null());
    }

    #[test]
    fn set_get_round_trip() {
        let document = ill_ini_new();
        let key = CString::new("Aim_FOV").unwrap();
        let value = CString::new("220").unwrap();
        unsafe {
            assert_eq!(ill_ini_set(document, key.as_ptr(), value.as_ptr()), 0);
            let mut out = [0i8; 16];
            assert_eq!(ill_ini_get(document, key.as_ptr(), out.as_mut_ptr(), 16), 3);
            assert_eq!(CStr::from_ptr(out.as_ptr()).to_str(), Ok("220"));
            ill_ini_free(document);
        }
    }

    #[test]
    fn short_buffer_is_a_failure_not_a_truncation() {
        let document = ill_ini_new();
        let key = CString::new("k").unwrap();
        let value = CString::new("123456").unwrap();
        unsafe {
            ill_ini_set(document, key.as_ptr(), value.as_ptr());
            let mut out = [0i8; 4];
            assert_eq!(ill_ini_get(document, key.as_ptr(), out.as_mut_ptr(), 4), -1);
            ill_ini_free(document);
        }
    }

    #[test]
    fn null_handles_are_refused() {
        unsafe {
            assert_eq!(ill_ini_count(ptr::null()), 0);
            assert_eq!(ill_ini_get(ptr::null(), ptr::null(), ptr::null_mut(), 0), -1);
            ill_ini_free(ptr::null_mut());
            assert_eq!(ill_telemetry_fps(ptr::null()), 0.0);
            assert_eq!(ill_telemetry_frame_ms_low1(ptr::null()), 0.0);
            ill_telemetry_free(ptr::null_mut());
            assert_eq!(ill_keys_down(ptr::null(), 0x41), 0);
            assert_eq!(ill_keys_pressed(ptr::null_mut(), 0x41), 0);
            assert_eq!(ill_keys_name(0x41, ptr::null_mut(), 0), -1);
            ill_keys_free(ptr::null_mut());
            assert_eq!(ill_friends_count(ptr::null()), 0);
            assert_eq!(ill_friends_contains(ptr::null(), ptr::null()), 0);
            assert_eq!(ill_friends_add(ptr::null_mut(), ptr::null()), 0);
            ill_friends_free(ptr::null_mut());
            assert_eq!(ill_waypoints_count(ptr::null()), 0);
            assert_eq!(ill_waypoints_coordinate(ptr::null(), 0, 0), 0.0);
            assert_eq!(ill_waypoints_add(ptr::null_mut(), ptr::null(), 0.0, 0.0, 0.0), 0);
            ill_waypoints_free(ptr::null_mut());
        }
    }

    #[test]
    fn friends_add_save_load_through_the_abi() {
        let dir = std::env::temp_dir().join("illuminati_core_friends_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("friends.ini");
        let path_c = CString::new(path.to_str().unwrap()).unwrap();
        let name = CString::new("Jens").unwrap();

        unsafe {
            let friends = ill_friends_new();
            assert_eq!(ill_friends_add(friends, name.as_ptr()), 1);
            assert_eq!(ill_friends_add(friends, name.as_ptr()), 0); // already there
            assert_eq!(ill_friends_count(friends), 1);
            assert_eq!(ill_friends_save(friends, path_c.as_ptr()), 0);
            ill_friends_free(friends);

            let loaded = ill_friends_load(path_c.as_ptr());
            let lower = CString::new("jens").unwrap();
            assert_eq!(ill_friends_contains(loaded, lower.as_ptr()), 1);
            let mut out = [0i8; 16];
            assert_eq!(ill_friends_name_at(loaded, 0, out.as_mut_ptr(), 16), 4);
            assert_eq!(CStr::from_ptr(out.as_ptr()).to_str(), Ok("Jens"));
            assert_eq!(ill_friends_remove(loaded, lower.as_ptr()), 1);
            assert_eq!(ill_friends_count(loaded), 0);
            ill_friends_free(loaded);
        }
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn missing_friends_file_is_an_empty_list_not_null() {
        let path = CString::new("Z:/definitely/not/here/friends.ini").unwrap();
        unsafe {
            let friends = ill_friends_load(path.as_ptr());
            assert!(!friends.is_null());
            assert_eq!(ill_friends_count(friends), 0);
            ill_friends_free(friends);
        }
    }

    #[test]
    fn waypoints_save_load_and_coordinates_through_the_abi() {
        let dir = std::env::temp_dir().join("illuminati_core_waypoints_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("waypoints.ini");
        let path_c = CString::new(path.to_str().unwrap()).unwrap();
        let name = CString::new("Spawn").unwrap();

        unsafe {
            let waypoints = ill_waypoints_new();
            assert_eq!(ill_waypoints_add(waypoints, name.as_ptr(), 10.5, -20.25, 30.0), 1);
            assert_eq!(ill_waypoints_add(waypoints, name.as_ptr(), f64::NAN, 0.0, 0.0), 0);
            assert_eq!(ill_waypoints_save(waypoints, path_c.as_ptr()), 0);
            ill_waypoints_free(waypoints);

            let loaded = ill_waypoints_load(path_c.as_ptr());
            assert_eq!(ill_waypoints_count(loaded), 1);
            assert_eq!(ill_waypoints_coordinate(loaded, 0, 0), 10.5);
            assert_eq!(ill_waypoints_coordinate(loaded, 0, 1), -20.25);
            assert_eq!(ill_waypoints_coordinate(loaded, 0, 2), 30.0);
            assert_eq!(ill_waypoints_remove(loaded, 0), 1);
            assert_eq!(ill_waypoints_remove(loaded, 0), 0);
            ill_waypoints_free(loaded);
        }
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn key_name_copies_into_the_buffer() {
        let mut out = [0i8; 16];
        unsafe {
            let written = ill_keys_name(0x22, out.as_mut_ptr(), 16);
            assert_eq!(written, 8);
            assert_eq!(CStr::from_ptr(out.as_ptr()).to_str(), Ok("PAGEDOWN"));
            let mut small = [0i8; 4];
            assert_eq!(ill_keys_name(0x22, small.as_mut_ptr(), 4), -1);
        }
    }

    #[test]
    fn missing_file_returns_null() {
        let path = CString::new("Z:/definitely/not/here.ini").unwrap();
        unsafe {
            assert!(ill_ini_load(path.as_ptr()).is_null());
        }
    }

    #[test]
    fn save_then_load_preserves_pairs() {
        let dir = std::env::temp_dir().join("illuminati_core_ffi_test");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("round_trip.ini");
        let path_c = CString::new(path.to_str().unwrap()).unwrap();

        unsafe {
            let document = ill_ini_new();
            let header = CString::new("roblox-external settings").unwrap();
            ill_ini_set_header(document, header.as_ptr());
            for (key, value) in [("a", "1"), ("b", "2.5"), ("c", "text")] {
                let key = CString::new(key).unwrap();
                let value = CString::new(value).unwrap();
                assert_eq!(ill_ini_set(document, key.as_ptr(), value.as_ptr()), 0);
            }
            assert_eq!(ill_ini_save(document, path_c.as_ptr()), 0);
            ill_ini_free(document);

            let loaded = ill_ini_load(path_c.as_ptr());
            assert!(!loaded.is_null());
            assert_eq!(ill_ini_count(loaded), 3);
            let key = CString::new("b").unwrap();
            let mut out = [0i8; 32];
            assert_eq!(ill_ini_get(loaded, key.as_ptr(), out.as_mut_ptr(), 32), 3);
            assert_eq!(CStr::from_ptr(out.as_ptr()).to_str(), Ok("2.5"));
            ill_ini_free(loaded);
        }
        let _ = std::fs::remove_file(&path);
    }
}
