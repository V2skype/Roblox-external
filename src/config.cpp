#include "config.hpp"

#include "illuminati_core.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

namespace {

std::string Trim(std::string text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    return text;
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool ParseBool(const std::string& value) {
    const std::string lowered = Lower(value);
    return !(value == "0" || lowered == "false" || lowered == "off" || lowered == "no");
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

// The core takes UTF-8 paths; the overlay builds filesystem::path from wide strings.
std::string Utf8Path(const std::filesystem::path& path) { return Narrow(path.wstring()); }

}  // namespace

std::filesystem::path Config::DefaultPath() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::filesystem::path exe(buffer, buffer + length);
    return exe.parent_path() / L"roblox_external.ini";
}

void Config::Load(const std::filesystem::path& path) {
    // The document, and therefore the file format, is owned by the Rust core. What stays here is
    // the typed parsing and the per-key clamps, which are range policy rather than syntax.
    IllIni* document = ill_ini_load(Utf8Path(path).c_str());
    if (document == nullptr) return;

    const int pairCount = ill_ini_count(document);
    std::string key;
    std::string value;
    for (int index = 0; index < pairCount; ++index) {
        char keyBuffer[128]{};
        char valueBuffer[8192]{};
        if (ill_ini_key_at(document, index, keyBuffer, static_cast<int>(sizeof(keyBuffer))) < 0) continue;
        if (ill_ini_value_at(document, index, valueBuffer, static_cast<int>(sizeof(valueBuffer))) < 0) continue;
        key.assign(keyBuffer);
        value.assign(valueBuffer);

        if (key == "menu_key") {
            try {
                const int vk = std::stoi(value, nullptr, 0);
                if (vk > 0 && vk < 256) menuKey = vk;
            } catch (...) {
            }
        } else if (key == "click_through") {
            clickThroughWhenClosed = ParseBool(value);
        } else if (key == "ui_scale") {
            try {
                uiScale = std::clamp(std::stof(value), 0.5f, 3.0f);
            } catch (...) {
            }
        } else if (key == "overlay_fps") {
            try { overlayFps = std::clamp(std::stoi(value, nullptr, 0), 30, 360); } catch (...) {}
        } else if (key == "process") {
            processName = Widen(value);
            if (processName.empty()) processName = L"RobloxPlayerBeta.exe";
        } else if (key == "speed_enabled") {
            speedEnabled = ParseBool(value);
        } else if (key == "speed_value") {
            try { speedValue = std::clamp(std::stof(value), 1.0f, 1000.0f); } catch (...) {}
        } else if (key == "speed_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) speedKey = vk; } catch (...) {}
        } else if (key == "speed_method") {
            try { speedMethod = std::clamp(std::stoi(value, nullptr, 0), 0, 2); } catch (...) {}
        } else if (key == "sync_walkspeed_check") {
            syncWalkSpeedCheck = ParseBool(value);
        } else if (key == "fly_enabled") {
            flyEnabled = ParseBool(value);
        } else if (key == "fly_speed") {
            try { flySpeed = std::clamp(std::stof(value), 1.0f, 1000.0f); } catch (...) {}
        } else if (key == "hide_self") {
            hideSelfEnabled = ParseBool(value);
        } else if (key == "hide_self_with_fly") {
            hideSelfWithFly = ParseBool(value);
        } else if (key == "fly_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) flyKey = vk; } catch (...) {}
        } else if (key == "fly_method") {
            try { flyMethod = std::clamp(std::stoi(value, nullptr, 0), 0, 1); } catch (...) {}
        } else if (key == "esp_enabled") {
            espEnabled = ParseBool(value);
        } else if (key == "esp_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) espKey = vk; } catch (...) {}
        } else if (key == "esp_boxes") {
            espBoxes = ParseBool(value);
        } else if (key == "esp_names") {
            espNames = ParseBool(value);
        } else if (key == "esp_health") {
            espHealth = ParseBool(value);
        } else if (key == "esp_distance") {
            espDistance = ParseBool(value);
        } else if (key == "esp_skeleton") {
            espSkeleton = ParseBool(value);
        } else if (key == "esp_team_check") {
            espTeamCheck = ParseBool(value);
        } else if (key == "esp_tracers") {
            espTracers = ParseBool(value);
        } else if (key == "esp_box_fill") {
            espBoxFill = ParseBool(value);
        } else if (key == "esp_head_dot") {
            espHeadDot = ParseBool(value);
        } else if (key == "esp_max_distance") {
            try { espMaxDistance = std::clamp(std::stof(value), 10.0f, 10000.0f); } catch (...) {}
        } else if (key == "aim_enabled") {
            aimEnabled = ParseBool(value);
        } else if (key == "aim_mode") {
            try { aimMode = std::clamp(std::stoi(value, nullptr, 0), 0, 2); } catch (...) {}
        } else if (key == "aim_hit_chance") {
            try { aimHitChance = std::clamp(std::stoi(value, nullptr, 0), 1, 100); } catch (...) {}
        } else if (key == "silent_method") {
            try {
                silentMethod =
                    std::clamp(std::stoi(value, nullptr, 0), 0, kSilentMethodCount - 1);
            } catch (...) {}
        } else if (key == "silent_require_key") {
            silentRequireKey = ParseBool(value);
        } else if (key == "aim_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) aimKey = vk; } catch (...) {}
        } else if (key == "aim_fov") {
            try { aimFov = std::clamp(std::stof(value), 10.0f, 1200.0f); } catch (...) {}
        } else if (key == "aim_smooth") {
            try { aimSmooth = std::clamp(std::stof(value), 1.0f, 20.0f); } catch (...) {}
        } else if (key == "aim_max_distance") {
            try { aimMaxDistance = std::clamp(std::stof(value), 10.0f, 10000.0f); } catch (...) {}
        } else if (key == "aim_fov_circle") {
            aimFovCircle = ParseBool(value);
        } else if (key == "aim_target_part") {
            try { aimTargetPart = std::clamp(std::stoi(value, nullptr, 0), 0, 8); } catch (...) {}
        } else if (key == "aim_ease_style") {
            try { aimEaseStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 10); } catch (...) {}
        } else if (key == "aim_prediction") {
            try { aimPrediction = std::clamp(std::stof(value), 0.0f, 200.0f); } catch (...) {}
        } else if (key == "aim_sticky") {
            aimSticky = ParseBool(value);
        } else if (key == "aim_team_check") {
            aimTeamCheck = ParseBool(value);
        } else if (key == "aim_health_check") {
            aimHealthCheck = ParseBool(value);
        } else if (key == "aim_min_health") {
            try { aimMinHealth = std::clamp(std::stof(value), 0.0f, 10000.0f); } catch (...) {}
        } else if (key == "aim_humanize") {
            try { aimHumanize = std::clamp(std::stof(value), 0.0f, 50.0f); } catch (...) {}
        } else if (key == "aim_humanizer") {
            aimHumanizer = ParseBool(value);
        }
        if (key == "aim_hmn_style") {
            try { aimHmnStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 3); } catch (...) {}
        } else if (key == "aim_hmn_curve") {
            try { aimHmnCurve = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "aim_hmn_tremor") {
            try { aimHmnTremor = std::clamp(std::stof(value), 0.0f, 12.0f); } catch (...) {}
        } else if (key == "aim_hmn_overshoot") {
            try { aimHmnOvershoot = std::clamp(std::stof(value), 0.0f, 80.0f); } catch (...) {}
        } else if (key == "aim_hmn_reaction") {
            try { aimHmnReaction = std::clamp(std::stof(value), 0.0f, 500.0f); } catch (...) {}
        } else if (key == "aim_hmn_variance") {
            try { aimHmnVariance = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "aim_hmn_max_speed") {
            try { aimHmnMaxSpeed = std::clamp(std::stof(value), 100.0f, 8000.0f); } catch (...) {}
        } else if (key == "aim_hmn_duration") {
            try { aimHmnDuration = std::clamp(std::stof(value), 0.25f, 3.0f); } catch (...) {}
        } else if (key == "ui_accent") {
            try { uiAccent = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_opacity") {
            try { uiOpacity = std::clamp(std::stof(value), 0.35f, 1.0f); } catch (...) {}
        } else if (key == "ui_rounding") {
            try { uiRounding = std::clamp(std::stof(value), 0.0f, 16.0f); } catch (...) {}
        } else if (key == "ui_highlight") {
            uiHighlight = ParseBool(value);
        } else if (key == "hud_enabled") {
            hudEnabled = ParseBool(value);
        } else if (key == "hud_show_binds") {
            hudShowBinds = ParseBool(value);
        } else if (key == "hud_show_dock") {
            hudShowDock = ParseBool(value);
        } else if (key == "aim_instant") {
            aimInstant = ParseBool(value);
        } else if (key == "aim_edge_relayout") {
            aimEdgeRelayout = ParseBool(value);
        } else if (key == "noclip_enabled") {
            noclipEnabled = ParseBool(value);
        } else if (key == "hitbox_enabled") {
            hitboxEnabled = ParseBool(value);
        } else if (key == "hitbox_scale") {
            try { hitboxScale = std::clamp(std::stof(value), 1.0f, 5.0f); } catch (...) {}
        } else if (key == "hitbox_mode") {
            try { hitboxMode = std::clamp(std::stoi(value, nullptr, 0), 0, 2); } catch (...) {}
        } else if (key == "wallbang_enabled") {
            wallbangEnabled = ParseBool(value);
        } else if (key == "world_fog_enabled") {
            worldFogEnabled = ParseBool(value);
        } else if (key == "world_fog_start") {
            try { worldFogStart = std::clamp(std::stof(value), 0.0f, 100000.0f); } catch (...) {}
        } else if (key == "world_fog_end") {
            try { worldFogEnd = std::clamp(std::stof(value), 1.0f, 100000.0f); } catch (...) {}
        } else if (key == "world_fog_color") {
            try { worldFogColor = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "world_ambient_enabled") {
            worldAmbientEnabled = ParseBool(value);
        } else if (key == "world_ambient_color") {
            try { worldAmbientColor = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "world_brightness_enabled") {
            worldBrightnessEnabled = ParseBool(value);
        } else if (key == "world_brightness") {
            try { worldBrightness = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "world_clock_enabled") {
            worldClockEnabled = ParseBool(value);
        } else if (key == "world_clock_time") {
            try { worldClockTime = std::clamp(std::stof(value), 0.0f, 24.0f); } catch (...) {}
        } else if (key == "world_exposure_enabled") {
            worldExposureEnabled = ParseBool(value);
        } else if (key == "world_exposure") {
            try { worldExposure = std::clamp(std::stof(value), 0.0f, 5.0f); } catch (...) {}
        } else if (key == "world_fov_enabled") {
            worldFovEnabled = ParseBool(value);
        } else if (key == "world_fov") {
            try { worldFov = std::clamp(std::stof(value), 20.0f, 120.0f); } catch (...) {}
        } else if (key == "hover_enabled") {
            hoverEnabled = ParseBool(value);
        } else if (key == "hover_circle") {
            hoverCircle = ParseBool(value);
        } else if (key == "hover_method") {
            try { hoverMethod = std::clamp(std::stoi(value, nullptr, 0), 0, 0); } catch (...) {}
        } else if (key == "hover_radius") {
            try { hoverRadius = std::clamp(std::stof(value), 2.0f, 400.0f); } catch (...) {}
        } else if (key == "hover_speed") {
            try { hoverSpeed = std::clamp(std::stof(value), 0.5f, 40.0f); } catch (...) {}
        } else if (key == "jump_enabled") {
            jumpEnabled = ParseBool(value);
        } else if (key == "jump_power") {
            try { jumpPower = std::clamp(std::stof(value), 1.0f, 500.0f); } catch (...) {}
        } else if (key == "jump_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) jumpKey = vk; } catch (...) {}
        } else if (key == "esp_health_text") {
            espHealthText = ParseBool(value);
        } else if (key == "esp_team_colors") {
            espTeamColors = ParseBool(value);
        } else if (key == "esp_offscreen_arrows") {
            espOffscreenArrows = ParseBool(value);
        } else if (key == "esp_color_box") {
            try { espColorBox = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_color_fill") {
            try { espColorFill = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_color_skeleton") {
            try { espColorSkeleton = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_color_name") {
            try { espColorName = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_color_health") {
            try { espColorHealth = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        }
        if (key == "esp_color_tracer") {
            try { espColorTracer = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_vis_check") {
            espVisCheck = ParseBool(value);
        } else if (key == "esp_color_visible") {
            try { espColorVisible = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_color_hidden") {
            try { espColorHidden = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_chams") {
            espChams = ParseBool(value);
        } else if (key == "esp_color_chams") {
            try { espColorChams = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_chams_opacity") {
            try { espChamsOpacity = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "esp_chams_style") {
            try { espChamsStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 1); } catch (...) {}
        } else if (key == "esp_box_style") {
            try { espBoxStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 2); } catch (...) {}
        } else if (key == "esp_fill_opacity") {
            try { espFillOpacity = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "esp_outline") {
            espOutline = ParseBool(value);
        } else if (key == "esp_glow") {
            espGlow = ParseBool(value);
        } else if (key == "esp_text_background") {
            espTextBackground = ParseBool(value);
        } else if (key == "esp_text_gradient") {
            espTextGradient = ParseBool(value);
        } else if (key == "esp_color_name2") {
            try { espColorName2 = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        } else if (key == "esp_self") {
            espSelf = ParseBool(value);
        } else if (key == "esp_health_based") {
            espHealthBased = ParseBool(value);
        } else if (key == "esp_head_dot_glow") {
            espHeadDotGlow = ParseBool(value);
        } else if (key == "esp_health_text_pos") {
            try { espHealthTextPos = std::clamp(std::stoi(value, nullptr, 0), 0, 2); } catch (...) {}
        } else if (key == "radar_enabled") {
            radarEnabled = ParseBool(value);
        } else if (key == "radar_range") {
            try { radarRange = std::clamp(std::stof(value), 20.0f, 5000.0f); } catch (...) {}
        } else if (key == "radar_size") {
            try { radarSize = std::clamp(std::stof(value), 80.0f, 600.0f); } catch (...) {}
        } else if (key == "radar_rotate") {
            radarRotate = ParseBool(value);
        } else if (key == "trigger_enabled") {
            triggerEnabled = ParseBool(value);
        } else if (key == "trigger_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) triggerKey = vk; } catch (...) {}
        } else if (key == "trigger_fov_px") {
            try { triggerFovPx = std::clamp(std::stof(value), 1.0f, 200.0f); } catch (...) {}
        } else if (key == "trigger_delay_ms") {
            try { triggerDelayMs = std::clamp(std::stoi(value, nullptr, 0), 0, 1000); } catch (...) {}
        } else if (key == "trigger_cooldown_ms") {
            try { triggerCooldownMs = std::clamp(std::stoi(value, nullptr, 0), 0, 2000); } catch (...) {}
        } else if (key == "trigger_knock_check") {
            triggerKnockCheck = ParseBool(value);
        } else if (key == "trigger_team_check") {
            triggerTeamCheck = ParseBool(value);
        } else if (key == "trigger_range") {
            try { triggerRange = std::clamp(std::stof(value), 10.0f, 10000.0f); } catch (...) {}
        } else if (key == "trigger_target_part") {
            try { triggerTargetPart = std::clamp(std::stoi(value, nullptr, 0), 0, 8); } catch (...) {}
        } else if (key == "hitsound_enabled") {
            hitsoundEnabled = ParseBool(value);
        } else if (key == "hitsound_volume") {
            try { hitsoundVolume = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "hitsound_path") {
            hitsoundPath = Widen(value);
        } else if (key == "killsound_enabled") {
            killsoundEnabled = ParseBool(value);
        } else if (key == "killsound_path") {
            killsoundPath = Widen(value);
        } else if (key == "killsound_volume") {
            try { killsoundVolume = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "hitmarker_enabled") {
            hitmarkerEnabled = ParseBool(value);
        } else if (key == "hitmarker_scale") {
            try { hitmarkerScale = std::clamp(std::stof(value), 0.25f, 5.0f); } catch (...) {}
        }
        if (key == "notifications_enabled") {
            notificationsEnabled = ParseBool(value);
        } else if (key == "notifications_duration") {
            try { notificationsDuration = std::clamp(std::stof(value), 0.5f, 20.0f); } catch (...) {}
        } else if (key == "performance_overlay") {
            performanceOverlay = ParseBool(value);
        } else if (key == "allow_other_build") {
            allowOtherBuild = ParseBool(value);
        } else if (key == "crosshair_enabled") {
            crosshairEnabled = ParseBool(value);
        } else if (key == "crosshair_gap") {
            try { crosshairGap = std::clamp(std::stof(value), 0.0f, 40.0f); } catch (...) {}
        } else if (key == "crosshair_size") {
            try { crosshairSize = std::clamp(std::stof(value), 1.0f, 60.0f); } catch (...) {}
        } else if (key == "crosshair_color") {
            try { crosshairColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "autoclicker_enabled") {
            autoclickerEnabled = ParseBool(value);
        } else if (key == "autoclicker_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) autoclickerKey = vk; } catch (...) {}
        } else if (key == "autoclicker_cps") {
            try { autoclickerCps = std::clamp(std::stoi(value, nullptr, 0), 1, 25); } catch (...) {}
        } else if (key == "watermark_enabled") {
            watermarkEnabled = ParseBool(value);
        } else if (key == "ui_col_background") {
            try { uiColorBackground = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_panel") {
            try { uiColorPanel = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_field") {
            try { uiColorField = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_border") {
            try { uiColorBorder = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_border_strong") {
            try { uiColorBorderStrong = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_text") {
            try { uiColorText = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_col_muted") {
            try { uiColorMuted = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "ui_theme_preset") {
            // -1 means "the tokens were edited by hand", so it has to survive a round trip.
            try { uiThemePreset = std::clamp(std::stoi(value, nullptr, 0), -1, 64); } catch (...) {}
        }
        // Separate chain on purpose: MSVC rejects a single chain much past this depth (C1061).
        if (key == "figure_enabled") {
            figureEnabled = ParseBool(value);
        } else if (key == "figure_menu_only") {
            figureMenuOnly = ParseBool(value);
        } else if (key == "figure_height") {
            try { figureHeight = std::clamp(std::stof(value), 0.05f, 1.0f); } catch (...) {}
        } else if (key == "figure_offset_x") {
            try { figureOffsetX = std::clamp(std::stof(value), -2000.0f, 2000.0f); } catch (...) {}
        } else if (key == "figure_offset_y") {
            try { figureOffsetY = std::clamp(std::stof(value), -2000.0f, 2000.0f); } catch (...) {}
        } else if (key == "figure_flip") {
            figureFlip = ParseBool(value);
        } else if (key == "figure_opacity") {
            try { figureOpacity = std::clamp(std::stof(value), 0.0f, 1.0f); } catch (...) {}
        } else if (key == "figure_key_white") {
            figureKeyWhite = ParseBool(value);
        } else if (key == "figure_shadow") {
            figureShadow = ParseBool(value);
        } else if (key == "figure_path") {
            figurePath = Widen(value);
        }
    }

    ill_ini_free(document);
}

void Config::Save(const std::filesystem::path& path) const {
    IllIni* document = ill_ini_new();
    if (document == nullptr) return;

    // Formatting is unchanged from the old ofstream: default ostringstream settings give the same
    // 6-significant-digit floats the file has always contained.
    const auto Put = [document](const char* key, const auto& value) {
        std::ostringstream text;
        text << value;
        ill_ini_set(document, key, text.str().c_str());
    };

    std::string process;
    const int needed = WideCharToMultiByte(CP_UTF8, 0, processName.c_str(), static_cast<int>(processName.size()),
                                           nullptr, 0, nullptr, nullptr);
    process.resize(static_cast<size_t>(needed));
    WideCharToMultiByte(CP_UTF8, 0, processName.c_str(), static_cast<int>(processName.size()),
                        process.data(), needed, nullptr, nullptr);

    ill_ini_set_header(document, "roblox-external settings");
    Put("process", process);
    Put("menu_key", menuKey);
    Put("click_through", (clickThroughWhenClosed ? 1 : 0));
    Put("ui_scale", uiScale);
    Put("overlay_fps", overlayFps);
    Put("speed_enabled", (speedEnabled ? 1 : 0));
    Put("speed_value", speedValue);
    Put("speed_key", speedKey);
    Put("speed_method", speedMethod);
    Put("sync_walkspeed_check", (syncWalkSpeedCheck ? 1 : 0));
    Put("fly_enabled", (flyEnabled ? 1 : 0));
    Put("fly_speed", flySpeed);
    Put("fly_key", flyKey);
    Put("fly_method", flyMethod);
    Put("hide_self", (hideSelfEnabled ? 1 : 0));
    Put("hide_self_with_fly", (hideSelfWithFly ? 1 : 0));
    Put("esp_enabled", (espEnabled ? 1 : 0));
    Put("esp_key", espKey);
    Put("esp_boxes", (espBoxes ? 1 : 0));
    Put("esp_names", (espNames ? 1 : 0));
    Put("esp_health", (espHealth ? 1 : 0));
    Put("esp_distance", (espDistance ? 1 : 0));
    Put("esp_skeleton", (espSkeleton ? 1 : 0));
    Put("esp_team_check", (espTeamCheck ? 1 : 0));
    Put("esp_tracers", (espTracers ? 1 : 0));
    Put("esp_box_fill", (espBoxFill ? 1 : 0));
    Put("esp_head_dot", (espHeadDot ? 1 : 0));
    Put("esp_max_distance", espMaxDistance);
    Put("aim_enabled", (aimEnabled ? 1 : 0));
    Put("aim_mode", aimMode);
    Put("aim_hit_chance", aimHitChance);
    Put("silent_method", silentMethod);
    Put("silent_require_key", (silentRequireKey ? 1 : 0));
    Put("aim_key", aimKey);
    Put("aim_fov", aimFov);
    Put("aim_smooth", aimSmooth);
    Put("aim_max_distance", aimMaxDistance);
    Put("aim_fov_circle", (aimFovCircle ? 1 : 0));
    Put("aim_target_part", aimTargetPart);
    Put("aim_ease_style", aimEaseStyle);
    Put("aim_prediction", aimPrediction);
    Put("aim_sticky", (aimSticky ? 1 : 0));
    Put("aim_team_check", (aimTeamCheck ? 1 : 0));
    Put("aim_health_check", (aimHealthCheck ? 1 : 0));
    Put("aim_min_health", aimMinHealth);
    Put("aim_humanize", aimHumanize);
    Put("aim_humanizer", (aimHumanizer ? 1 : 0));
    Put("aim_hmn_style", aimHmnStyle);
    Put("aim_hmn_curve", aimHmnCurve);
    Put("aim_hmn_tremor", aimHmnTremor);
    Put("aim_hmn_overshoot", aimHmnOvershoot);
    Put("aim_hmn_reaction", aimHmnReaction);
    Put("aim_hmn_variance", aimHmnVariance);
    Put("aim_hmn_max_speed", aimHmnMaxSpeed);
    Put("aim_hmn_duration", aimHmnDuration);
    Put("ui_accent", uiAccent);
    Put("ui_opacity", uiOpacity);
    Put("ui_rounding", uiRounding);
    Put("ui_highlight", (uiHighlight ? 1 : 0));
    Put("ui_col_background", uiColorBackground);
    Put("ui_col_panel", uiColorPanel);
    Put("ui_col_field", uiColorField);
    Put("ui_col_border", uiColorBorder);
    Put("ui_col_border_strong", uiColorBorderStrong);
    Put("ui_col_text", uiColorText);
    Put("ui_col_muted", uiColorMuted);
    Put("ui_theme_preset", uiThemePreset);
    Put("hud_enabled", (hudEnabled ? 1 : 0));
    Put("hud_show_binds", (hudShowBinds ? 1 : 0));
    Put("hud_show_dock", (hudShowDock ? 1 : 0));
    Put("figure_enabled", (figureEnabled ? 1 : 0));
    Put("figure_menu_only", (figureMenuOnly ? 1 : 0));
    Put("figure_height", figureHeight);
    Put("figure_offset_x", figureOffsetX);
    Put("figure_offset_y", figureOffsetY);
    Put("figure_flip", (figureFlip ? 1 : 0));
    Put("figure_opacity", figureOpacity);
    Put("figure_key_white", (figureKeyWhite ? 1 : 0));
    Put("figure_shadow", (figureShadow ? 1 : 0));
    Put("figure_path", Narrow(figurePath));
    Put("aim_instant", (aimInstant ? 1 : 0));
    Put("aim_edge_relayout", (aimEdgeRelayout ? 1 : 0));
    Put("noclip_enabled", (noclipEnabled ? 1 : 0));
    Put("hitbox_enabled", (hitboxEnabled ? 1 : 0));
    Put("hitbox_scale", hitboxScale);
    Put("hitbox_mode", hitboxMode);
    Put("wallbang_enabled", (wallbangEnabled ? 1 : 0));
    Put("world_fog_enabled", (worldFogEnabled ? 1 : 0));
    Put("world_fog_start", worldFogStart);
    Put("world_fog_end", worldFogEnd);
    Put("world_fog_color", worldFogColor);
    Put("world_ambient_enabled", (worldAmbientEnabled ? 1 : 0));
    Put("world_ambient_color", worldAmbientColor);
    Put("world_brightness_enabled", (worldBrightnessEnabled ? 1 : 0));
    Put("world_brightness", worldBrightness);
    Put("world_clock_enabled", (worldClockEnabled ? 1 : 0));
    Put("world_clock_time", worldClockTime);
    Put("world_exposure_enabled", (worldExposureEnabled ? 1 : 0));
    Put("world_exposure", worldExposure);
    Put("world_fov_enabled", (worldFovEnabled ? 1 : 0));
    Put("world_fov", worldFov);
    Put("hover_enabled", (hoverEnabled ? 1 : 0));
    Put("hover_circle", (hoverCircle ? 1 : 0));
    Put("hover_method", hoverMethod);
    Put("hover_radius", hoverRadius);
    Put("hover_speed", hoverSpeed);
    Put("jump_enabled", (jumpEnabled ? 1 : 0));
    Put("jump_power", jumpPower);
    Put("jump_key", jumpKey);
    Put("esp_health_text", (espHealthText ? 1 : 0));
    Put("esp_team_colors", (espTeamColors ? 1 : 0));
    Put("esp_offscreen_arrows", (espOffscreenArrows ? 1 : 0));
    Put("esp_box_style", espBoxStyle);
    Put("esp_fill_opacity", espFillOpacity);
    Put("esp_outline", (espOutline ? 1 : 0));
    Put("esp_glow", (espGlow ? 1 : 0));
    Put("esp_text_background", (espTextBackground ? 1 : 0));
    Put("esp_text_gradient", (espTextGradient ? 1 : 0));
    Put("esp_color_name2", espColorName2);
    Put("esp_self", (espSelf ? 1 : 0));
    Put("esp_health_based", (espHealthBased ? 1 : 0));
    Put("esp_head_dot_glow", (espHeadDotGlow ? 1 : 0));
    Put("esp_health_text_pos", espHealthTextPos);
    Put("esp_color_box", espColorBox);
    Put("esp_color_fill", espColorFill);
    Put("esp_color_skeleton", espColorSkeleton);
    Put("esp_color_name", espColorName);
    Put("esp_color_health", espColorHealth);
    Put("esp_color_tracer", espColorTracer);
    Put("esp_vis_check", (espVisCheck ? 1 : 0));
    Put("esp_color_visible", espColorVisible);
    Put("esp_color_hidden", espColorHidden);
    Put("esp_chams", (espChams ? 1 : 0));
    Put("esp_color_chams", espColorChams);
    Put("esp_chams_opacity", espChamsOpacity);
    Put("esp_chams_style", espChamsStyle);
    Put("radar_enabled", (radarEnabled ? 1 : 0));
    Put("radar_range", radarRange);
    Put("radar_size", radarSize);
    Put("radar_rotate", (radarRotate ? 1 : 0));
    Put("trigger_enabled", (triggerEnabled ? 1 : 0));
    Put("trigger_key", triggerKey);
    Put("trigger_fov_px", triggerFovPx);
    Put("trigger_delay_ms", triggerDelayMs);
    Put("trigger_cooldown_ms", triggerCooldownMs);
    Put("trigger_knock_check", (triggerKnockCheck ? 1 : 0));
    Put("trigger_team_check", (triggerTeamCheck ? 1 : 0));
    Put("trigger_range", triggerRange);
    Put("trigger_target_part", triggerTargetPart);
    Put("hitsound_enabled", (hitsoundEnabled ? 1 : 0));
    Put("hitsound_volume", hitsoundVolume);
    Put("hitsound_path", Narrow(hitsoundPath));
    Put("killsound_enabled", (killsoundEnabled ? 1 : 0));
    Put("killsound_path", Narrow(killsoundPath));
    Put("killsound_volume", killsoundVolume);
    Put("hitmarker_enabled", (hitmarkerEnabled ? 1 : 0));
    Put("hitmarker_scale", hitmarkerScale);
    Put("notifications_enabled", (notificationsEnabled ? 1 : 0));
    Put("notifications_duration", notificationsDuration);
    Put("performance_overlay", (performanceOverlay ? 1 : 0));
    Put("allow_other_build", (allowOtherBuild ? 1 : 0));
    Put("crosshair_enabled", (crosshairEnabled ? 1 : 0));
    Put("crosshair_gap", crosshairGap);
    Put("crosshair_size", crosshairSize);
    Put("crosshair_color", crosshairColor);
    Put("autoclicker_enabled", (autoclickerEnabled ? 1 : 0));
    Put("autoclicker_key", autoclickerKey);
    Put("autoclicker_cps", autoclickerCps);
    Put("watermark_enabled", (watermarkEnabled ? 1 : 0));

    ill_ini_save(document, Utf8Path(path).c_str());
    ill_ini_free(document);
}
