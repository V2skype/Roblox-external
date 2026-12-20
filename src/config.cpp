#include "config.hpp"

#include "mocha_core.h"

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
    const std::filesystem::path directory = exe.parent_path();
    // mocha.ini is the current config. A tree that already has the pre-rename roblox_external.ini
    // keeps using it until mocha.ini exists, so existing settings are not lost on upgrade.
    const std::filesystem::path current = directory / L"mocha.ini";
    const std::filesystem::path legacy = directory / L"roblox_external.ini";
    std::error_code error;
    if (!std::filesystem::exists(current, error) && std::filesystem::exists(legacy, error)) {
        return legacy;
    }
    return current;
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
            // Old ini files only carried the boolean; hold when it was on, always when it was off.
            silentKeyMode = silentRequireKey ? 1 : 2;
        } else if (key == "silent_key_mode") {
            try { silentKeyMode = std::clamp(std::stoi(value, nullptr, 0), 0, 3); } catch (...) {}
        } else if (key == "silent_skip_projectiles") {
            silentSkipProjectiles = ParseBool(value);
        } else if (key == "silent_basis_part") {
            // Retired: the Rotation method's target is resolved from the live camera's "Part"
            // child (Game::CameraBasisPrimitive), not from a stored selector. Ignored so an old
            // ini still loads.
        } else if (key == "silent_basis_c14") {
            // Retired: the value the image zeroes turned out not to be a scale of a rotation basis.
            // Ignored so an old ini still loads.
        } else if (key == "silent_basis_restore") {
            silentBasisRestore = ParseBool(value);
        } else if (key == "direct_syscalls") {
            directSyscalls = ParseBool(value);
        } else if (key == "aim_key") {
            try { const int vk = std::stoi(value, nullptr, 0); if (vk > 0 && vk < 256) aimKey = vk; } catch (...) {}
        } else if (key == "aim_fov") {
            try { aimFov = std::clamp(std::stof(value), 10.0f, 1200.0f); } catch (...) {}
        } else if (key == "aim_smooth") {
            try {
                aimSmooth = std::clamp(std::stof(value), 1.0f, 20.0f);
                aimSmoothY = aimSmooth;
            } catch (...) {}
        } else if (key == "aim_smooth_y") {
            try { aimSmoothY = std::clamp(std::stof(value), 1.0f, 20.0f); } catch (...) {}
        } else if (key == "aim_max_distance") {
            try { aimMaxDistance = std::clamp(std::stof(value), 10.0f, 10000.0f); } catch (...) {}
        } else if (key == "aim_fov_circle") {
            aimFovCircle = ParseBool(value);
        } else if (key == "aim_target_part") {
            try { aimTargetPart = std::clamp(std::stoi(value, nullptr, 0), 0, 9); } catch (...) {}
        } else if (key == "aim_ease_style") {
            try { aimEaseStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 10); } catch (...) {}
        } else if (key == "aim_prediction") {
            try {
                aimPrediction = std::clamp(std::stof(value), 0.0f, 200.0f);
                aimPredictX = aimPrediction;
                aimPredictY = aimPrediction;
            } catch (...) {}
        } else if (key == "aim_predict_on") {
            aimPredictOn = ParseBool(value);
        } else if (key == "aim_predict_x") {
            try { aimPredictX = std::clamp(std::stof(value), 0.0f, 200.0f); } catch (...) {}
        } else if (key == "aim_predict_y") {
            try { aimPredictY = std::clamp(std::stof(value), 0.0f, 200.0f); } catch (...) {}
        } else if (key == "silent_predict_on") {
            silentPredictOn = ParseBool(value);
        } else if (key == "aim_predict_horizon") {
            try { aimPredictHorizon = std::clamp(std::stof(value), 0.02f, 2.0f); } catch (...) {}
        } else if (key == "aim_predict_accel") {
            aimPredictAccel = ParseBool(value);
        } else if (key == "silent_predict_x") {
            try { silentPredictX = std::clamp(std::stof(value), 0.0f, 200.0f); } catch (...) {}
        } else if (key == "silent_predict_y") {
            try { silentPredictY = std::clamp(std::stof(value), 0.0f, 200.0f); } catch (...) {}
        } else if (key == "silent_part_head") {
            try { silentPartChance[0] = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "silent_part_body") {
            try { silentPartChance[1] = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "silent_part_legs") {
            try { silentPartChance[2] = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "silent_part_arms") {
            try { silentPartChance[3] = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "silent_hit_chance_on") {
            silentHitChanceOn = ParseBool(value);
        } else if (key == "silent_hit_chance") {
            try { silentHitChance = std::clamp(std::stof(value), 0.0f, 100.0f); } catch (...) {}
        } else if (key == "silent_spread_min") {
            try { silentSpreadMin = std::clamp(std::stof(value), 0.0f, 10.0f); } catch (...) {}
        } else if (key == "silent_spread_max") {
            try { silentSpreadMax = std::clamp(std::stof(value), 0.0f, 20.0f); } catch (...) {}
        } else if (key == "silent_tracers") {
            silentTracers = ParseBool(value);
        } else if (key == "silent_tracer_color") {
            try { silentTracerColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "silent_tracer_thickness") {
            try { silentTracerThickness = std::clamp(std::stof(value), 1.0f, 6.0f); } catch (...) {}
        } else if (key == "silent_fov") {
            try { silentFov = std::clamp(std::stof(value), 20.0f, 1000.0f); } catch (...) {}
        } else if (key == "silent_fov_on") {
            silentFovOn = ParseBool(value);
        } else if (key == "silent_fov_glow") {
            silentFovGlow = ParseBool(value);
        } else if (key == "silent_fov_color") {
            try { silentFovColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "aim_fov_filled") {
            aimFovFilled = ParseBool(value);
        } else if (key == "aim_fov_glow") {
            aimFovGlow = ParseBool(value);
        } else if (key == "aim_fov_color") {
            try { aimFovColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "aim_sticky") {
            aimSticky = ParseBool(value);
        } else if (key == "aim_team_check") {
            aimTeamCheck = ParseBool(value);
        } else if (key == "aim_health_check") {
            aimHealthCheck = ParseBool(value);
        } else if (key == "aim_vis_check") {
            aimVisCheck = ParseBool(value);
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
            try { worldExposure = std::clamp(std::stof(value), -5.0f, 5.0f); } catch (...) {}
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
        } else if (key == "trigger_hitbox_mul") {
            try { triggerHitboxMul = std::clamp(std::stof(value), 0.25f, 8.0f); } catch (...) {}
        } else if (key == "trigger_release_ms") {
            try { triggerReleaseMs = std::clamp(std::stoi(value, nullptr, 0), 0, 2000); } catch (...) {}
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
            try { crosshairSize = std::clamp(std::stof(value), 1.0f, 100.0f); } catch (...) {}
        } else if (key == "crosshair_color") {
            try { crosshairColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "crosshair_style") {
            try { crosshairStyle = std::clamp(std::stoi(value, nullptr, 0), 0, 3); } catch (...) {}
        } else if (key == "crosshair_segments") {
            try { crosshairSegments = std::clamp(std::stoi(value, nullptr, 0), 3, 24); } catch (...) {}
        } else if (key == "crosshair_rotation") {
            try { crosshairRotationSpeed = std::clamp(std::stof(value), -720.0f, 720.0f); } catch (...) {}
        } else if (key == "crosshair_dot") {
            crosshairDot = ParseBool(value);
        } else if (key == "crosshair_dot_color") {
            try { crosshairDotColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "crosshair_dot_radius") {
            try { crosshairDotRadius = std::clamp(std::stof(value), 0.5f, 12.0f); } catch (...) {}
        } else if (key == "crosshair_outline_color") {
            try { crosshairOutlineColor = std::clamp(std::stoi(value, nullptr, 0), 0, 0xFFFFFF); } catch (...) {}
        } else if (key == "crosshair_outline_thickness") {
            try { crosshairOutlineThickness = std::clamp(std::stof(value), 0.0f, 8.0f); } catch (...) {}
        } else if (key == "crosshair_follow") {
            crosshairFollowTarget = ParseBool(value);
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

        // Matcha UI parity fields (reference video 2026-12-19). Independent ifs with a table-style
        // lambda keep this out of the long else-if chain (MSVC C1061 limit).
        const auto loadBool = [&](const char* name, bool& field) {
            if (key == name) field = ParseBool(value);
        };
        const auto loadInt = [&](const char* name, int& field, int lo, int hi) {
            if (key != name) return;
            try { field = std::clamp(std::stoi(value, nullptr, 0), lo, hi); } catch (...) {}
        };
        const auto loadFloat = [&](const char* name, float& field, float lo, float hi) {
            if (key != name) return;
            try { field = std::clamp(std::stof(value), lo, hi); } catch (...) {}
        };
        const auto loadColor = [&](const char* name, int& field) {
            if (key != name) return;
            try { field = std::stoi(value, nullptr, 0) & 0xFFFFFF; } catch (...) {}
        };
        loadFloat("aim_sensitivity", aimSensitivity, 0.01f, 5.0f);
        loadBool("aim_resolver", aimResolver);
        loadBool("aim_predict_resolver", aimPredictResolver);
        loadBool("aim_smooth_on", aimSmoothOn);
        loadBool("aim_smooth_resolver", aimSmoothResolver);
        loadBool("aim_fov_resolver", aimFovResolver);
        loadInt("aim_fov_style", aimFovStyle, 0, 8);
        loadColor("aim_fov_color2", aimFovColor2);
        loadInt("silent_fov_style", silentFovStyle, 0, 8);
        loadBool("rage_method", rageMethod);
        loadInt("rage_type", rageType, 0, 1);
        loadBool("silent_team_check", silentTeamCheck);
        loadBool("silent_vis_check", silentVisCheck);
        loadBool("silent_health_check", silentHealthCheck);
        loadBool("silent_sticky", silentSticky);
        loadFloat("silent_distance", silentDistance, 10.0f, 10000.0f);
        loadBool("silent_fov_filled", silentFovFilled);
        loadBool("trigger_vis_check", triggerVisCheck);
        loadInt("esp_name_type", espNameType, 0, 8);
        loadBool("esp_flag_box", espFlagBox);
        loadBool("esp_flag_name", espFlagName);
        loadColor("esp_color_health_text", espColorHealthText);
        loadInt("esp_chams_mode", espChamsMode, 0, 8);
        loadInt("esp_chams_effect", espChamsEffect, 0, 8);
        loadInt("esp_chams_color_name", espChamsColorName, 0, 16);
        loadFloat("esp_box_thickness", espBoxThickness, 0.5f, 4.0f);
        loadFloat("esp_corner_length", espCornerLength, 0.05f, 0.5f);
        loadFloat("esp_skeleton_thickness", espSkeletonThickness, 0.5f, 4.0f);
        loadInt("esp_skeleton_style", espSkeletonStyle, 0, 2);
        loadBool("esp_skeleton_head", espSkeletonHead);
        loadFloat("esp_tracer_thickness", espTracerThickness, 0.5f, 4.0f);
        loadFloat("esp_head_dot_size", espHeadDotSize, 1.0f, 8.0f);
        loadInt("esp_distance_unit", espDistanceUnit, 0, 1);
        loadInt("esp_tracer_origin", espTracerOrigin, 0, 3);
        loadBool("esp_equipped_item", espEquippedItem);
        loadBool("esp_profile_picture", espProfilePicture);
        loadColor("esp_color_distance", espColorDistance);
        loadColor("esp_color_equipped_item", espColorEquippedItem);
        loadColor("esp_color_head_dot", espColorHeadDot);
        loadColor("esp_color_head_dot_glow", espColorHeadDotGlow);
        loadColor("esp_color_profile_picture", espColorProfilePicture);
        loadFloat("esp_oof_radius", espOofRadius, 10.0f, 2000.0f);
        loadFloat("esp_oof_size", espOofSize, 1.0f, 60.0f);
        loadInt("radar_type", radarType, 0, 8);
        loadFloat("crosshair_thickness", crosshairThickness, 0.1f, 6.0f);
        loadBool("crosshair_outline_on", crosshairOutlineOn);
        loadBool("world_glow", worldGlowEnabled);
        loadFloat("world_fog_distance", worldFogDistance, 0.0f, 10000.0f);
        loadBool("freecam_enabled", freecamEnabled);
        loadInt("freecam_key", freecamKey, 1, 255);
        loadBool("freecam_teleport_click", freecamTeleportClick);
        loadInt("freecam_teleport_key", freecamTeleportKey, 1, 255);
        loadBool("freecam_lock_character", freecamLockCharacter);
        loadFloat("freecam_speed", freecamSpeed, 0.1f, 20.0f);
        loadBool("waypoint_tween", waypointTween);
        loadFloat("waypoint_tween_speed", waypointTweenSpeed, 1.0f, 5000.0f);
        loadBool("waypoint_visualize", waypointVisualize);
        loadInt("hitbox_key", hitboxKey, 1, 255);
        loadBool("hitbox_visualize", hitboxVisualize);
        loadBool("hitbox_team_check", hitboxTeamCheck);
        loadBool("hitbox_health_check", hitboxHealthCheck);
        loadFloat("hitbox_size", hitboxSize, 0.0f, 400.0f);
        loadInt("hitbox_type", hitboxType, 0, 1);
        loadInt("hover_key", hoverKey, 1, 255);
        loadColor("hover_circle_color", hoverCircleColor);
        loadBool("desync_enabled", desyncEnabled);
        loadInt("desync_key", desyncKey, 1, 255);
        loadBool("desync_no_walk_anim", desyncNoWalkAnim);
        loadBool("desync_show_server", desyncShowServer);
        loadBool("desync_reset_on_off", desyncResetOnOff);
        loadBool("desync_use_tick", desyncUseTick);
        loadInt("desync_interval", desyncInterval, 1, 100);
        loadInt("noclip_key", noclipKey, 1, 255);
        loadBool("inf_jump", infJump);
        loadInt("click_tp_key", clickTpKey, 1, 255);
        loadBool("jump_float", jumpFloat);
        loadFloat("jump_height", jumpHeight, 0.0f, 200.0f);
        loadColor("jump_color", jumpColor);
        loadBool("explode_enabled", explodeEnabled);
        loadInt("explode_key", explodeKey, 1, 255);
        loadInt("explode_method", explodeMethod, 0, 8);
        loadFloat("explode_multiply", explodeMultiply, 0.01f, 100.0f);
        loadBool("opt_streamproof", optStreamproof);
        loadBool("opt_vsync", optVSync);
        loadBool("opt_auto_rescan", optAutoRescan);
        loadBool("opt_ingame_input", optIngameInput);
        loadBool("opt_set_roblox_fps", optSetRobloxFps);
        loadInt("opt_roblox_fps", optRobloxFps, 1, 1000);
        loadBool("opt_raycast", optRaycast);
        loadInt("opt_raycast_ms", optRaycastMs, 100, 10000);
        loadBool("opt_unsafe_luau", optUnsafeLuau);
        loadBool("opt_hybrid", optHybrid);
        loadInt("opt_usage", optUsage, 0, 2);
        loadInt("ui_style", uiStyle, 0, 3);
        loadBool("ui_dark_background", uiDarkBackground);
        loadBool("ui_snow", uiSnow);
        loadBool("ui_blur", uiBlur);
        loadBool("ui_glass", uiGlass);
        loadInt("eject_key", ejectKey, 1, 255);
        loadInt("watermark_style", watermarkStyle, 0, 1);
        loadBool("ui_view_explorer", uiViewExplorer);
        loadInt("explorer_update_ms", explorerUpdateMs, 50, 10000);
        loadBool("hud_keybind_list", hudKeybindList);
        loadBool("hud_notification_sound", hudNotificationSound);
        loadBool("hud_music_overlay", hudMusicOverlay);
        loadBool("hud_keystroke", hudKeystroke);
        loadBool("hud_lag_notifier", hudLagNotifier);
        loadBool("hud_array_list", hudArrayList);
        loadBool("npc_use_enabled", npcUseEnabled);
        loadBool("npc_auto", npcAuto);
        loadBool("teams_custom", teamsCustom);
        loadBool("teams_auto_allied", teamsAutoAllied);
        loadBool("config_tooltip", configTooltip);
        if (key == "user_display_name") userDisplayName = Widen(value);
        if (key == "presence_url") presenceUrl = value;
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
    // Written after the boolean so a load lets the mode win over the legacy translation.
    Put("silent_key_mode", silentKeyMode);
    Put("silent_skip_projectiles", (silentSkipProjectiles ? 1 : 0));
    Put("silent_basis_restore", (silentBasisRestore ? 1 : 0));
    Put("direct_syscalls", (directSyscalls ? 1 : 0));
    Put("aim_key", aimKey);
    Put("aim_fov", aimFov);
    Put("aim_smooth", aimSmooth);
    Put("aim_max_distance", aimMaxDistance);
    Put("aim_fov_circle", (aimFovCircle ? 1 : 0));
    Put("aim_target_part", aimTargetPart);
    Put("aim_ease_style", aimEaseStyle);
    Put("aim_prediction", aimPrediction);
    Put("aim_predict_on", (aimPredictOn ? 1 : 0));
    Put("aim_predict_x", aimPredictX);
    Put("aim_predict_y", aimPredictY);
    Put("aim_smooth_y", aimSmoothY);
    Put("silent_predict_on", (silentPredictOn ? 1 : 0));
    Put("aim_predict_horizon", aimPredictHorizon);
    Put("aim_predict_accel", (aimPredictAccel ? 1 : 0));
    Put("silent_predict_x", silentPredictX);
    Put("silent_predict_y", silentPredictY);
    Put("silent_part_head", silentPartChance[0]);
    Put("silent_part_body", silentPartChance[1]);
    Put("silent_part_legs", silentPartChance[2]);
    Put("silent_part_arms", silentPartChance[3]);
    Put("silent_hit_chance_on", (silentHitChanceOn ? 1 : 0));
    Put("silent_hit_chance", silentHitChance);
    Put("silent_spread_min", silentSpreadMin);
    Put("silent_spread_max", silentSpreadMax);
    Put("silent_tracers", (silentTracers ? 1 : 0));
    Put("silent_tracer_color", silentTracerColor);
    Put("silent_tracer_thickness", silentTracerThickness);
    Put("silent_fov", silentFov);
    Put("silent_fov_on", (silentFovOn ? 1 : 0));
    Put("silent_fov_glow", (silentFovGlow ? 1 : 0));
    Put("silent_fov_color", silentFovColor);
    Put("aim_fov_filled", (aimFovFilled ? 1 : 0));
    Put("aim_fov_glow", (aimFovGlow ? 1 : 0));
    Put("aim_fov_color", aimFovColor);
    Put("aim_sticky", (aimSticky ? 1 : 0));
    Put("aim_team_check", (aimTeamCheck ? 1 : 0));
    Put("aim_health_check", (aimHealthCheck ? 1 : 0));
    Put("aim_vis_check", (aimVisCheck ? 1 : 0));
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
    Put("trigger_hitbox_mul", triggerHitboxMul);
    Put("trigger_release_ms", triggerReleaseMs);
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
    Put("crosshair_style", crosshairStyle);
    Put("crosshair_segments", crosshairSegments);
    Put("crosshair_rotation", crosshairRotationSpeed);
    Put("crosshair_dot", (crosshairDot ? 1 : 0));
    Put("crosshair_dot_color", crosshairDotColor);
    Put("crosshair_dot_radius", crosshairDotRadius);
    Put("crosshair_outline_color", crosshairOutlineColor);
    Put("crosshair_outline_thickness", crosshairOutlineThickness);
    Put("crosshair_follow", (crosshairFollowTarget ? 1 : 0));
    Put("autoclicker_enabled", (autoclickerEnabled ? 1 : 0));
    Put("autoclicker_key", autoclickerKey);
    Put("autoclicker_cps", autoclickerCps);
    Put("watermark_enabled", (watermarkEnabled ? 1 : 0));

    // Matcha UI parity fields (reference video 2026-12-19).
    Put("aim_sensitivity", aimSensitivity);
    Put("aim_resolver", (aimResolver ? 1 : 0));
    Put("aim_predict_resolver", (aimPredictResolver ? 1 : 0));
    Put("aim_smooth_on", (aimSmoothOn ? 1 : 0));
    Put("aim_smooth_resolver", (aimSmoothResolver ? 1 : 0));
    Put("aim_fov_resolver", (aimFovResolver ? 1 : 0));
    Put("aim_fov_style", aimFovStyle);
    Put("aim_fov_color2", aimFovColor2);
    Put("silent_fov_style", silentFovStyle);
    Put("rage_method", (rageMethod ? 1 : 0));
    Put("rage_type", rageType);
    Put("silent_team_check", (silentTeamCheck ? 1 : 0));
    Put("silent_vis_check", (silentVisCheck ? 1 : 0));
    Put("silent_health_check", (silentHealthCheck ? 1 : 0));
    Put("silent_sticky", (silentSticky ? 1 : 0));
    Put("silent_distance", silentDistance);
    Put("silent_fov_filled", (silentFovFilled ? 1 : 0));
    Put("trigger_vis_check", (triggerVisCheck ? 1 : 0));
    Put("esp_name_type", espNameType);
    Put("esp_flag_box", (espFlagBox ? 1 : 0));
    Put("esp_flag_name", (espFlagName ? 1 : 0));
    Put("esp_color_health_text", espColorHealthText);
    Put("esp_chams_mode", espChamsMode);
    Put("esp_chams_effect", espChamsEffect);
    Put("esp_chams_color_name", espChamsColorName);
    Put("esp_tracer_origin", espTracerOrigin);
    Put("esp_equipped_item", (espEquippedItem ? 1 : 0));
    Put("esp_profile_picture", (espProfilePicture ? 1 : 0));
    Put("esp_color_distance", espColorDistance);
    Put("esp_color_equipped_item", espColorEquippedItem);
    Put("esp_color_head_dot", espColorHeadDot);
    Put("esp_color_head_dot_glow", espColorHeadDotGlow);
    Put("esp_color_profile_picture", espColorProfilePicture);
    Put("esp_oof_radius", espOofRadius);
    Put("esp_oof_size", espOofSize);
    Put("radar_type", radarType);
    Put("crosshair_thickness", crosshairThickness);
    Put("crosshair_outline_on", (crosshairOutlineOn ? 1 : 0));
    Put("world_glow", (worldGlowEnabled ? 1 : 0));
    Put("world_fog_distance", worldFogDistance);
    Put("freecam_enabled", (freecamEnabled ? 1 : 0));
    Put("freecam_key", freecamKey);
    Put("freecam_teleport_click", (freecamTeleportClick ? 1 : 0));
    Put("freecam_teleport_key", freecamTeleportKey);
    Put("freecam_lock_character", (freecamLockCharacter ? 1 : 0));
    Put("freecam_speed", freecamSpeed);
    Put("waypoint_tween", (waypointTween ? 1 : 0));
    Put("waypoint_tween_speed", waypointTweenSpeed);
    Put("waypoint_visualize", (waypointVisualize ? 1 : 0));
    Put("hitbox_key", hitboxKey);
    Put("hitbox_visualize", (hitboxVisualize ? 1 : 0));
    Put("hitbox_team_check", (hitboxTeamCheck ? 1 : 0));
    Put("hitbox_health_check", (hitboxHealthCheck ? 1 : 0));
    Put("hitbox_size", hitboxSize);
    Put("hitbox_type", hitboxType);
    Put("hover_key", hoverKey);
    Put("hover_circle_color", hoverCircleColor);
    Put("desync_enabled", (desyncEnabled ? 1 : 0));
    Put("desync_key", desyncKey);
    Put("desync_no_walk_anim", (desyncNoWalkAnim ? 1 : 0));
    Put("desync_show_server", (desyncShowServer ? 1 : 0));
    Put("desync_reset_on_off", (desyncResetOnOff ? 1 : 0));
    Put("desync_use_tick", (desyncUseTick ? 1 : 0));
    Put("desync_interval", desyncInterval);
    Put("noclip_key", noclipKey);
    Put("inf_jump", (infJump ? 1 : 0));
    Put("click_tp_key", clickTpKey);
    Put("jump_float", (jumpFloat ? 1 : 0));
    Put("jump_height", jumpHeight);
    Put("jump_color", jumpColor);
    Put("explode_enabled", (explodeEnabled ? 1 : 0));
    Put("explode_key", explodeKey);
    Put("explode_method", explodeMethod);
    Put("explode_multiply", explodeMultiply);
    Put("opt_streamproof", (optStreamproof ? 1 : 0));
    Put("opt_vsync", (optVSync ? 1 : 0));
    Put("opt_auto_rescan", (optAutoRescan ? 1 : 0));
    Put("opt_ingame_input", (optIngameInput ? 1 : 0));
    Put("opt_set_roblox_fps", (optSetRobloxFps ? 1 : 0));
    Put("opt_roblox_fps", optRobloxFps);
    Put("opt_raycast", (optRaycast ? 1 : 0));
    Put("opt_raycast_ms", optRaycastMs);
    Put("opt_unsafe_luau", (optUnsafeLuau ? 1 : 0));
    Put("opt_hybrid", (optHybrid ? 1 : 0));
    Put("opt_usage", optUsage);
    Put("ui_style", uiStyle);
    Put("ui_dark_background", (uiDarkBackground ? 1 : 0));
    Put("ui_snow", (uiSnow ? 1 : 0));
    Put("ui_blur", (uiBlur ? 1 : 0));
    Put("ui_glass", (uiGlass ? 1 : 0));
    Put("eject_key", ejectKey);
    Put("watermark_style", watermarkStyle);
    Put("ui_view_explorer", (uiViewExplorer ? 1 : 0));
    Put("explorer_update_ms", explorerUpdateMs);
    Put("hud_keybind_list", (hudKeybindList ? 1 : 0));
    Put("hud_notification_sound", (hudNotificationSound ? 1 : 0));
    Put("hud_music_overlay", (hudMusicOverlay ? 1 : 0));
    Put("hud_keystroke", (hudKeystroke ? 1 : 0));
    Put("hud_lag_notifier", (hudLagNotifier ? 1 : 0));
    Put("hud_array_list", (hudArrayList ? 1 : 0));
    Put("npc_use_enabled", (npcUseEnabled ? 1 : 0));
    Put("npc_auto", (npcAuto ? 1 : 0));
    Put("teams_custom", (teamsCustom ? 1 : 0));
    Put("teams_auto_allied", (teamsAutoAllied ? 1 : 0));
    Put("config_tooltip", (configTooltip ? 1 : 0));
    Put("user_display_name", Narrow(userDisplayName));
    Put("esp_box_thickness", espBoxThickness);
    Put("esp_corner_length", espCornerLength);
    Put("esp_skeleton_thickness", espSkeletonThickness);
    Put("esp_skeleton_style", espSkeletonStyle);
    Put("esp_skeleton_head", (espSkeletonHead ? 1 : 0));
    Put("esp_tracer_thickness", espTracerThickness);
    Put("esp_head_dot_size", espHeadDotSize);
    Put("esp_distance_unit", espDistanceUnit);
    Put("presence_url", presenceUrl);

    ill_ini_save(document, Utf8Path(path).c_str());
    ill_ini_free(document);
}
