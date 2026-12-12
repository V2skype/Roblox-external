#pragma once

// C ABI for illuminati_core (Rust, staticlib). The overlay links this directly, so there is no
// separate process, IPC or DLL to keep in sync with the exe.
//
// Conventions:
//   * Handles are opaque; every *_new / *_load must be paired with the matching *_free.
//   * Functions taking a handle accept null and do nothing / return a failure value, so a caller
//     that failed to create one does not need a second code path.
//   * String results copy into the caller's buffer, NUL-terminate, and return the byte count.
//     A buffer too small for the value returns -1 and writes nothing rather than truncating a
//     setting into something that would load differently next time.
//   * Paths are UTF-8.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IllIni IllIni;
typedef struct IllTelemetry IllTelemetry;
typedef struct IllKeys IllKeys;
typedef struct IllFriends IllFriends;
typedef struct IllWaypoints IllWaypoints;

// Version of the Rust crate, e.g. "0.1.0". Process-lifetime storage; do not free.
const char* ill_core_version(void);

// ---- configuration document ---------------------------------------------------------------

IllIni* ill_ini_new(void);
// Null when the file is missing or unreadable, which the caller treats as "no settings yet".
IllIni* ill_ini_load(const char* path);
void ill_ini_free(IllIni* document);

int ill_ini_set_header(IllIni* document, const char* header);
int ill_ini_set(IllIni* document, const char* key, const char* value);
int ill_ini_remove(IllIni* document, const char* key);
int ill_ini_count(const IllIni* document);
int ill_ini_key_at(const IllIni* document, int index, char* out, int capacity);
int ill_ini_value_at(const IllIni* document, int index, char* out, int capacity);
int ill_ini_get(const IllIni* document, const char* key, char* out, int capacity);
// 0 on success, -1 on any failure (null path, unreadable, invalid UTF-8).
int ill_ini_save(const IllIni* document, const char* path);

// ---- telemetry -----------------------------------------------------------------------------

IllTelemetry* ill_telemetry_new(void);
void ill_telemetry_free(IllTelemetry* telemetry);
// One frame. Deltas that are non-finite, zero or negative are ignored; very long ones are clamped
// to 10 s so a breakpoint cannot poison the average.
void ill_telemetry_frame(IllTelemetry* telemetry, double delta_seconds);
double ill_telemetry_fps(const IllTelemetry* telemetry);
double ill_telemetry_frame_ms_p95(const IllTelemetry* telemetry);
double ill_telemetry_frame_ms_average(const IllTelemetry* telemetry);
// Mean of the slowest 1 % of the window: the "1 % low" frame time the panel shows.
double ill_telemetry_frame_ms_low1(const IllTelemetry* telemetry);
double ill_telemetry_session_seconds(const IllTelemetry* telemetry);
uint64_t ill_telemetry_frames(const IllTelemetry* telemetry);

// ---- hotkeys -------------------------------------------------------------------------------

// One keyboard snapshot, sampled once per frame. Queries read the snapshot, not the keyboard.
IllKeys* ill_keys_new(void);
void ill_keys_free(IllKeys* keys);
void ill_keys_poll(IllKeys* keys);
// Focus loss: forget the sampled state so the next poll cannot report a press it never saw start.
void ill_keys_reset(IllKeys* keys);
int ill_keys_down(const IllKeys* keys, int vk);
// Press / release edges. The first caller in a frame consumes the edge, so two features bound to
// the same key do not both react to one press.
int ill_keys_pressed(IllKeys* keys, int vk);
int ill_keys_released(IllKeys* keys, int vk);
// "PAGEDOWN", "MOUSE5", "NONE" for 0, "UNKNOWN" for a code with no name. Byte count, or -1 when
// the buffer cannot hold the name.
int ill_keys_name(int vk, char* out, int capacity);

// ---- theme tokens --------------------------------------------------------------------------
// Eight tokens in a fixed order: background, panel, field, border, border_strong, accent, text,
// muted. Values are 0xRRGGBB. The overlay asks for resolved colours and never hardcodes them.

typedef struct IllTheme IllTheme;

IllTheme* ill_theme_new(void);
// Built-in preset, or null for an index past ill_theme_preset_count().
IllTheme* ill_theme_from_preset(int index);
void ill_theme_free(IllTheme* theme);
// Constant for the crate: token and preset counts do not change at runtime.
int ill_theme_token_count(void);
int ill_theme_preset_count(void);
int ill_theme_token_name(int index, char* out, int capacity);
int ill_theme_preset_name(int index, char* out, int capacity);
// 0xRRGGBB, or -1 for a null handle or an index past the token count.
int ill_theme_get(const IllTheme* theme, int index);
// Masked to 24 bits. 0 on success, -1 on a bad handle or index.
int ill_theme_set(IllTheme* theme, int index, int rgb);
int ill_theme_apply_preset(IllTheme* theme, int index);
int ill_theme_accent_bright(const IllTheme* theme);
int ill_theme_accent_soft(const IllTheme* theme);
// Value-only colour helpers (no document needed): blend two 0xRRGGBB values by `amount` 0..1, and
// lift one uniformly. Keeping the arithmetic here means the C++ side derives tints from the
// tokens instead of repeating channel maths next to hardcoded offsets.
int ill_theme_mix_rgb(int from, int to, float amount);
int ill_theme_lighten_rgb(int rgb, float amount);
// Preset files: "# illuminati theme v1" then one `key=0xRRGGBB` per token. Save creates the file
// and its directory; load keeps the current value of any token the file does not mention.
int ill_theme_save(const IllTheme* theme, const char* path);
// Tokens read, or -1 when the file is missing, unreadable or carries no usable token.
int ill_theme_load(IllTheme* theme, const char* path);

// ---- friends -------------------------------------------------------------------------------
// One display name per line. Comparison is case-insensitive; the list is capped at 512 entries.

IllFriends* ill_friends_new(void);
// Never null for a usable path: a missing file yields an empty list, which is what "no friends
// configured" means. The caller must not treat load failure as a reason to stop saving.
IllFriends* ill_friends_load(const char* path);
void ill_friends_free(IllFriends* friends);
// 0 on success, -1 on a null handle/path or an unwritable file.
int ill_friends_save(const IllFriends* friends, const char* path);
int ill_friends_count(const IllFriends* friends);
int ill_friends_name_at(const IllFriends* friends, int index, char* out, int capacity);
int ill_friends_contains(const IllFriends* friends, const char* name);
// 1 when the name was added, 0 when blank, already present, or the list is full.
int ill_friends_add(IllFriends* friends, const char* name);
int ill_friends_remove(IllFriends* friends, const char* name);

// ---- waypoints -----------------------------------------------------------------------------
// `name|x|y|z` per line, `|` escaped as \p and `\\` inside a name. Labels are capped at 48 bytes
// and the list at 200 entries; non-finite coordinates are refused at every entry point.

IllWaypoints* ill_waypoints_new(void);
IllWaypoints* ill_waypoints_load(const char* path);
void ill_waypoints_free(IllWaypoints* waypoints);
int ill_waypoints_save(const IllWaypoints* waypoints, const char* path);
int ill_waypoints_count(const IllWaypoints* waypoints);
int ill_waypoints_name_at(const IllWaypoints* waypoints, int index, char* out, int capacity);
// axis 0 = x, 1 = y, 2 = z. 0.0 for a bad handle, index or axis; pair with a successful
// name_at to know the index exists.
double ill_waypoints_coordinate(const IllWaypoints* waypoints, int index, int axis);
// 1 when added, 0 when the list is full or a coordinate is not finite.
int ill_waypoints_add(IllWaypoints* waypoints, const char* name, double x, double y, double z);
int ill_waypoints_remove(IllWaypoints* waypoints, int index);
void ill_waypoints_clear(IllWaypoints* waypoints);

#ifdef __cplusplus
}
#endif
