#include "app.hpp"

#include "crashlog.hpp"
#include "crosshair.hpp"
#include "esp.hpp"
#include "illuminati_core.h"
#include "imgui.h"
#include "keybind.hpp"
#include "offsets_roblox.hpp"
#include "radar.hpp"
#include "theme.hpp"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

// ---- palette measured off the reference menu (screens 12/10 + the 12-10 screen recording) ----
// Window band #18171D, panels #212025, fields #1C1B22, borders #2D2C31/#37363C,
// muted text #8A898F, and the saturated magenta accent #B607AE used on every active control.
// Every colour below is written by ApplyAppearance() from the eight tokens the Rust core owns
// (core/src/theme.rs) plus the layer opacity. Nothing here is a literal the user cannot change:
// a preset file or a colour picker rewrites the whole palette on the next rebuild. The values
// initialised here are the measured defaults, so a failed core still paints the reference look.
ImVec4 kTitleBg(0x17 / 255.0f, 0x16 / 255.0f, 0x1C / 255.0f, 1.0f);
ImVec4 kWindowBg(0x18 / 255.0f, 0x17 / 255.0f, 0x1D / 255.0f, 0.99f);
ImVec4 kPanelBg(0x21 / 255.0f, 0x20 / 255.0f, 0x25 / 255.0f, 1.0f);
ImVec4 kFieldBg(0x1C / 255.0f, 0x1B / 255.0f, 0x22 / 255.0f, 1.0f);
ImVec4 kBorder(0x2D / 255.0f, 0x2C / 255.0f, 0x31 / 255.0f, 1.0f);
ImVec4 kBorderStrong(0x37 / 255.0f, 0x36 / 255.0f, 0x3C / 255.0f, 1.0f);
ImVec4 kAccent(0xB6 / 255.0f, 0x07 / 255.0f, 0xAE / 255.0f, 1.0f);
ImVec4 kAccentBright(0xD2 / 255.0f, 0x1B / 255.0f, 0xCA / 255.0f, 1.0f);
ImVec4 kAccentSoft(0x39 / 255.0f, 0x1A / 255.0f, 0x36 / 255.0f, 1.0f);
// The custom controls draw through ImDrawList, which takes packed ImU32 rather than ImVec4, so the
// same three accent values are kept in that form. They were literals (the magenta shown on every
// toggle and slider regardless of the theme) until they moved here and into ApplyAppearance.
ImU32 kAccentU32 = IM_COL32(0xB6, 0x07, 0xAE, 255);
ImU32 kAccentBrightU32 = IM_COL32(0xD2, 0x1B, 0xCA, 255);
ImU32 kAccentTrackU32 = IM_COL32(0x8A, 0x06, 0x84, 255);
ImVec4 kTextBright(0xE6 / 255.0f, 0xE5 / 255.0f, 0xEA / 255.0f, 1.0f);
ImVec4 kTextPrimary(0xD4 / 255.0f, 0xD3 / 255.0f, 0xDA / 255.0f, 1.0f);
ImVec4 kTextSecondary(0x8A / 255.0f, 0x89 / 255.0f, 0x8F / 255.0f, 1.0f);
ImVec4 kTextMuted(0x6E / 255.0f, 0x6D / 255.0f, 0x76 / 255.0f, 1.0f);
ImVec4 kTextFaint(0x55 / 255.0f, 0x54 / 255.0f, 0x5E / 255.0f, 1.0f);

// The document the palette was resolved from, and the config it was resolved with. Both point at
// process-lifetime objects owned elsewhere; ApplyAppearance refreshes them and nothing else writes
// them, so a stale pointer cannot outlive the menu.
CoreTheme* g_activeTheme = nullptr;
const Config* g_themedConfig = nullptr;

namespace {

// ---- client crash attribution ------------------------------------------------
// The write journal says which of our writes came last. The client's own log says why it died
// (RBXCRASH, an assert, an access violation). Neither is conclusive alone; written next to each
// other they name the cause instead of leaving it to guesswork. Read on exit only.
std::string NewestClientLogTail(std::size_t maxLines) {
    wchar_t buffer[MAX_PATH * 2]{};
    const DWORD length =
        GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return "(LOCALAPPDATA unavailable)";
    const std::filesystem::path base(std::wstring(buffer, length));
    const std::filesystem::path directories[] = {
        base / "Roblox" / "logs",
        base / "Bloxstrap" / "Logs",
        base / "Bloxstrap" / "logs",
    };

    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    for (const std::filesystem::path& directory : directories) {
        std::error_code ec;
        if (!std::filesystem::is_directory(directory, ec)) continue;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end;
             it.increment(ec)) {
            std::error_code entryEc;
            if (!it->is_regular_file(entryEc) || entryEc) continue;
            const auto time = it->last_write_time(entryEc);
            if (entryEc) continue;
            if (newest.empty() || time > newestTime) {
                newest = it->path();
                newestTime = time;
            }
        }
    }
    if (newest.empty()) return "(no client log found)";

    std::ifstream file(newest, std::ios::binary);
    if (!file) return "(client log unreadable)";
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size <= 0) return "(client log empty)";
    const std::streamoff window = 32768;
    file.seekg(size > window ? size - window : 0);
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    std::size_t lines = 0;
    std::size_t cut = text.size();
    for (std::size_t index = text.size(); index > 0; --index) {
        if (text[index - 1] == '\n') {
            if (++lines > maxLines) {
                cut = index;
                break;
            }
        }
    }
    std::ostringstream out;
    out << "client log: " << newest.string() << "\n";
    out << text.substr(cut);
    return out.str();
}

}  // namespace

const ImVec4 kSuccess(0x22 / 255.0f, 0xC5 / 255.0f, 0x5E / 255.0f, 1.0f);
const ImVec4 kDanger(0xEF / 255.0f, 0x44 / 255.0f, 0x44 / 255.0f, 1.0f);
const ImVec4 kModified(0xE2 / 255.0f, 0xAD / 255.0f, 0x09 / 255.0f, 1.0f);

const ImVec4 kGood = kSuccess;
const ImVec4 kBad = kDanger;
const ImVec4 kWarn = kModified;

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring FormatWin32Error(DWORD code) {
    if (code == 0) return L"no error";
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = (length != 0 && buffer != nullptr) ? std::wstring(buffer, length) : L"unknown error";
    if (buffer != nullptr) LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    return text;
}

std::string Fmt(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (written <= 0) return {};
    const int length = written < static_cast<int>(sizeof(buffer)) ? written : static_cast<int>(sizeof(buffer)) - 1;
    return std::string(buffer, static_cast<size_t>(length));
}

RECT ClientRectOnScreen(HWND window) {
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client)) return RECT{};
    POINT topLeft{client.left, client.top};
    POINT bottomRight{client.right, client.bottom};
    ClientToScreen(window, &topLeft);
    ClientToScreen(window, &bottomRight);
    return RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
}

// The overlay normally covers the game's client area. With no client (preview mode) it used to
// shrink to a small box around the menu, which hid the HUD and the character figure and made the
// preview useless for judging placement. Preview now spans the primary monitor instead, so what
// is drawn there is laid out exactly as it is over the game.
RECT FallbackRect(bool preview) {
    if (preview) {
        // The primary monitor, not the whole virtual desktop: a second screen would push the
        // bottom-right anchored figure onto the other monitor and out of view.
        const POINT origin{0, 0};
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &info)) {
            const RECT& area = info.rcMonitor;
            if (area.right - area.left > 100 && area.bottom - area.top > 100) return area;
        }
    }
    return RECT{60, 60, 60 + 760, 60 + 620};
}

bool KeyDown(int vk) {
    // Routed through the core's per-frame keyboard snapshot: the menu key, the feature toggles and
    // the movement keys all read the same sample, so one frame cannot see two different keyboard
    // states and 30 callers cost one pass of GetAsyncKeyState, not 30.
    return keys::Down(vk);
}

struct KeyOption {
    int vk;
    const char* name;
};

const char* const kAimParts[] = {"Head", "Torso", "Root part", "Left arm", "Right arm", "Left leg",
                                 "Right leg", "Head or torso", "Head (bone only)"};

const KeyOption kMenuKeys[] = {
    {VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"}, {VK_END, "End"},    {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"}, {VK_PAUSE, "Pause"}, {VK_OEM_3, "Tilde"},
    {VK_F1, "F1"}, {VK_F2, "F2"}, {VK_F3, "F3"}, {VK_F4, "F4"}, {VK_F5, "F5"}, {VK_F6, "F6"},
    {VK_F7, "F7"}, {VK_F8, "F8"}, {VK_F9, "F9"}, {VK_F10, "F10"}, {VK_F11, "F11"}, {VK_F12, "F12"},
    {VK_RBUTTON, "Right Mouse"}, {VK_MBUTTON, "Middle Mouse"}, {VK_XBUTTON1, "Mouse 4"},
    {VK_XBUTTON2, "Mouse 5"}, {VK_SHIFT, "Shift"}, {VK_LMENU, "Left Alt"},
};

const char* KeyName(int vk) {
    for (const auto& key : kMenuKeys) {
        if (key.vk == vk) return key.name;
    }
    return "custom";
}

// Short label used by the HUD bind list and the dock: mouse buttons and letter keys are what the
// ini actually stores, so they are shown as such instead of the menu combo's names.
std::string KeyLabel(int vk) {
    switch (vk) {
        case VK_LBUTTON: return "MB1";
        case VK_RBUTTON: return "MB2";
        case VK_MBUTTON: return "MB3";
        case VK_XBUTTON1: return "MB4";
        case VK_XBUTTON2: return "MB5";
        case VK_SPACE: return "SPACE";
        case VK_CONTROL: return "CTRL";
        case VK_SHIFT: return "SHIFT";
        case VK_MENU: return "ALT";
        case VK_PRIOR: return "PGUP";
        case VK_NEXT: return "PGDN";
        case VK_INSERT: return "INS";
        case VK_DELETE: return "DEL";
        case VK_HOME: return "HOME";
        case VK_END: return "END";
        case VK_OEM_3: return "TILDE";
        case VK_PAUSE: return "PAUSE";
        default: break;
    }
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) {
        char buffer[8]{};
        std::snprintf(buffer, sizeof(buffer), "F%d", vk - VK_F1 + 1);
        return buffer;
    }
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "0x%02X", vk & 0xFF);
    return buffer;
}

// ILLUMINATI mark: Eye of Providence as line art, so it scales with the UI and needs no bitmap
// asset. Triangle, almond eye, pupil. Drawn at whatever radius the caller asks for.
void DrawSealEmblem(ImDrawList* draw, ImVec2 center, float radius, ImU32 line, ImU32 fill) {
    const float r = std::max(radius, 3.0f);
    const ImVec2 apex(center.x, center.y - r);
    const ImVec2 left(center.x - r * 0.94f, center.y + r * 0.68f);
    const ImVec2 right(center.x + r * 0.94f, center.y + r * 0.68f);
    draw->AddTriangle(apex, left, right, line, 1.3f);

    const ImVec2 eyeLeft(center.x - r * 0.50f, center.y + r * 0.10f);
    const ImVec2 eyeRight(center.x + r * 0.50f, center.y + r * 0.10f);
    draw->PathClear();
    draw->PathLineTo(eyeLeft);
    draw->PathBezierCubicCurveTo(ImVec2(center.x - r * 0.20f, center.y - r * 0.28f),
                                 ImVec2(center.x + r * 0.20f, center.y - r * 0.28f), eyeRight, 0);
    draw->PathStroke(line, 0, 1.2f);
    draw->PathClear();
    draw->PathLineTo(eyeLeft);
    draw->PathBezierCubicCurveTo(ImVec2(center.x - r * 0.20f, center.y + r * 0.46f),
                                 ImVec2(center.x + r * 0.20f, center.y + r * 0.46f), eyeRight, 0);
    draw->PathStroke(line, 0, 1.2f);
    draw->AddCircleFilled(ImVec2(center.x, center.y + r * 0.08f), r * 0.16f, fill);
}

// Branding mark. The shipped engraved seal is used when its texture is ready; the vector eye above
// is the fallback, so a missing asset never leaves a blank space where the logo belongs.
void DrawBrandMark(ImDrawList* draw, ImVec2 center, float size, ImU32 tint, ImTextureID seal,
                   int sealWidth, int sealHeight) {
    if (seal != 0 && sealWidth > 0 && sealHeight > 0) {
        const float aspect = static_cast<float>(sealWidth) / static_cast<float>(sealHeight);
        float w = size;
        float h = size;
        if (aspect >= 1.0f) {
            h = size / aspect;
        } else {
            w = size * aspect;
        }
        draw->AddImage(seal, ImVec2(center.x - w * 0.5f, center.y - h * 0.5f),
                       ImVec2(center.x + w * 0.5f, center.y + h * 0.5f), ImVec2(0.0f, 0.0f),
                       ImVec2(1.0f, 1.0f), tint);
        return;
    }
    DrawSealEmblem(draw, center, size * 0.5f, tint, tint);
}

void Row(const char* label, const ImVec4& color, const char* value) {
    ImGui::TextColored(color, "%s", label);
    ImGui::SameLine(150.0f);
    ImGui::TextUnformatted(value);
}

// ---- Volt frame ----------------------------------------------------------
// Near-black purple-tinted layers, 1 px borders, 5-6 px radii, pill toggles and thin sliders.
// The layout (left rail + inset panels) is the shape the project already had; the colours and
// the magenta active state follow the reference menu.
void ApplyVoltTheme(float rounding = 6.0f) {
    const float r = std::clamp(rounding, 0.0f, 12.0f);
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);
    style.WindowRounding = 0.0f;
    style.ChildRounding = r;
    style.FrameRounding = std::max(r - 1.0f, 0.0f);
    style.GrabRounding = std::max(r * 0.5f, 0.0f);
    style.PopupRounding = r;
    style.ScrollbarRounding = 2.0f;
    style.ScrollbarSize = 8.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = kTextPrimary;
    colors[ImGuiCol_TextDisabled] = kTextFaint;
    colors[ImGuiCol_WindowBg] = kWindowBg;
    colors[ImGuiCol_ChildBg] = kPanelBg;
    colors[ImGuiCol_PopupBg] = kWindowBg;
    colors[ImGuiCol_Border] = kBorder;
    colors[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_FrameBg] = kFieldBg;
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0x25 / 255.0f, 0x24 / 255.0f, 0x2C / 255.0f, 1.0f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0x2C / 255.0f, 0x27 / 255.0f, 0x31 / 255.0f, 1.0f);
    colors[ImGuiCol_TitleBg] = kTitleBg;
    colors[ImGuiCol_TitleBgActive] = kTitleBg;
    colors[ImGuiCol_MenuBarBg] = kWindowBg;
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0x31 / 255.0f, 0x31 / 255.0f, 0x31 / 255.0f, 1.0f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0x3A / 255.0f, 0x3A / 255.0f, 0x3A / 255.0f, 1.0f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0x4A / 255.0f, 0x4A / 255.0f, 0x4A / 255.0f, 1.0f);
    colors[ImGuiCol_CheckMark] = kAccentBright;
    colors[ImGuiCol_SliderGrab] = kAccent;
    colors[ImGuiCol_SliderGrabActive] = kAccentBright;
    colors[ImGuiCol_Button] = ImVec4(0x2A / 255.0f, 0x29 / 255.0f, 0x30 / 255.0f, 1.0f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0x34 / 255.0f, 0x30 / 255.0f, 0x3A / 255.0f, 1.0f);
    colors[ImGuiCol_ButtonActive] = kAccentSoft;
    colors[ImGuiCol_Header] = ImVec4(0x2A / 255.0f, 0x29 / 255.0f, 0x30 / 255.0f, 1.0f);
    colors[ImGuiCol_HeaderHovered] = kAccentSoft;
    colors[ImGuiCol_HeaderActive] = kAccentSoft;
    colors[ImGuiCol_Separator] = kBorder;
    colors[ImGuiCol_SeparatorHovered] = kBorderStrong;
    colors[ImGuiCol_SeparatorActive] = kTextMuted;
    colors[ImGuiCol_ResizeGrip] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ResizeGripHovered] = kBorderStrong;
    colors[ImGuiCol_ResizeGripActive] = kTextFaint;
    colors[ImGuiCol_NavCursor] = kTextMuted;
}

// Rebuilds the live palette from the appearance settings. The window is a layered window drawn
// with UpdateLayeredWindow, so an alpha below 1 here is real transparency over the game, not a
// darker rectangle. Called only when a setting changes; the UI scale is reapplied afterwards
// because ApplyVoltTheme replaces the style the overlay had scaled.
// 0xRRGGBB -> ImVec4 with the given alpha. Pure, so the palette rebuild has no hidden state.
ImVec4 FromRgb(uint32_t rgb, float alpha) {
    return ImVec4(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
                  static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                  static_cast<float>(rgb & 0xFF) / 255.0f, alpha);
}

// The single theme document for the process. One owner, so the palette, the preset combo and the
// preset files can never operate on different token sets.
CoreTheme& ThemeDocument() {
    static CoreTheme theme;
    return theme;
}

// Config field that persists one token, or null for an index this build does not know.
int* TokenField(Config& config, int index) {
    switch (index) {
        case ThemeToken::Background: return &config.uiColorBackground;
        case ThemeToken::Panel: return &config.uiColorPanel;
        case ThemeToken::Field: return &config.uiColorField;
        case ThemeToken::Border: return &config.uiColorBorder;
        case ThemeToken::BorderStrong: return &config.uiColorBorderStrong;
        case ThemeToken::Accent: return &config.uiAccent;
        case ThemeToken::Text: return &config.uiColorText;
        case ThemeToken::Muted: return &config.uiColorMuted;
        default: return nullptr;
    }
}

// Config -> document. Called immediately before resolving colours so the two cannot disagree.
void ApplyConfigToTokens(CoreTheme& theme, const Config& config) {
    Config& mutableConfig = const_cast<Config&>(config);
    for (int index = 0; index < ThemeToken::Count; ++index) {
        int* field = TokenField(mutableConfig, index);
        if (field != nullptr) theme.Set(index, static_cast<uint32_t>(*field));
    }
}

// Document -> config. Used when a preset or a preset file supplies the tokens.
void ApplyTokensToConfig(const CoreTheme& theme, Config& config) {
    for (int index = 0; index < ThemeToken::Count; ++index) {
        int* field = TokenField(config, index);
        if (field == nullptr) continue;
        const uint32_t value = theme.Rgb(index, static_cast<uint32_t>(*field));
        *field = static_cast<int>(value & 0xFFFFFFu);
    }
}

// The core owns the token document; this writes the persisted values into it before resolving them.
// Returns false when the core refused a document, in which case the defaults above stay in place.
bool SyncThemeTokens() {
    CoreTheme& theme = ThemeDocument();
    if (!theme.Valid() || g_themedConfig == nullptr) return false;
    ApplyConfigToTokens(theme, *g_themedConfig);
    g_activeTheme = &theme;
    return true;
}

void ApplyAppearance(const Config& config, float uiScale) {
    g_themedConfig = &config;
    SyncThemeTokens();

    const float alpha = std::clamp(config.uiOpacity, 0.35f, 1.0f);
    const uint32_t background = static_cast<uint32_t>(config.uiColorBackground) & 0xFFFFFFu;
    const uint32_t panel = static_cast<uint32_t>(config.uiColorPanel) & 0xFFFFFFu;
    const uint32_t field = static_cast<uint32_t>(config.uiColorField) & 0xFFFFFFu;
    const uint32_t border = static_cast<uint32_t>(config.uiColorBorder) & 0xFFFFFFu;
    const uint32_t borderStrong = static_cast<uint32_t>(config.uiColorBorderStrong) & 0xFFFFFFu;
    const uint32_t accent = static_cast<uint32_t>(config.uiAccent) & 0xFFFFFFu;
    const uint32_t text = static_cast<uint32_t>(config.uiColorText) & 0xFFFFFFu;
    const uint32_t muted = static_cast<uint32_t>(config.uiColorMuted) & 0xFFFFFFu;

    // The title band is one step darker than the window, as in the reference menu.
    kTitleBg = FromRgb(ThemeDarken(background, 0.05f), alpha);
    kWindowBg = FromRgb(background, std::min(alpha, 0.99f));
    // Panels stay a touch denser than the window so text keeps its contrast on thin glass.
    kPanelBg = FromRgb(panel, std::min(1.0f, alpha + 0.05f));
    kFieldBg = FromRgb(field, std::min(1.0f, alpha + 0.02f));
    kBorder = FromRgb(border, 1.0f);
    kBorderStrong = FromRgb(borderStrong, 1.0f);
    kAccent = FromRgb(accent, 1.0f);
    // Derived colours come from the core too, so a preset cannot drift from its own accent.
    const uint32_t accentBright = g_activeTheme != nullptr ? g_activeTheme->AccentBright() : accent;
    const uint32_t accentSoft = g_activeTheme != nullptr ? g_activeTheme->AccentSoft() : accent;
    kAccentBright = FromRgb(accentBright, 1.0f);
    kAccentSoft = FromRgb(accentSoft, 1.0f);
    // Packed form for the custom toggle and slider drawing, and a recessed track tone so the pill
    // reads as a fill rather than an outline at any accent brightness.
    const uint32_t accentTrack = ThemeMix(accent, background, 0.62f);
    const auto packed = [](uint32_t rgb) {
        return IM_COL32(static_cast<int>((rgb >> 16) & 0xFF), static_cast<int>((rgb >> 8) & 0xFF),
                        static_cast<int>(rgb & 0xFF), 255);
    };
    kAccentU32 = packed(accent);
    kAccentBrightU32 = packed(accentBright);
    kAccentTrackU32 = packed(accentTrack);
    kTextPrimary = FromRgb(text, 1.0f);
    kTextSecondary = FromRgb(muted, 1.0f);
    kTextMuted = FromRgb(ThemeMix(muted, background, 0.28f), 1.0f);
    kTextFaint = FromRgb(ThemeMix(muted, background, 0.45f), 1.0f);
    kTextBright = FromRgb(ThemeLighten(text, 0.07f), 1.0f);

    ApplyVoltTheme(config.uiRounding);
    if (uiScale > 0.01f) ImGui::GetStyle().ScaleAllSizes(uiScale);
}

void BeginPanel(const char* id, const char* title) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanelBg);
    ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
    ImGui::PopStyleColor();
    ImGui::TextColored(kTextSecondary, "%s", title);
    ImGui::Separator();
    ImGui::Spacing();
}

void EndPanel() {
    ImGui::Spacing();
    ImGui::EndChild();
    ImGui::Spacing();
}

// Read-only keybind chip: the binds live in the ini, this just shows them.
void KeyChip(const char* name) {
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x2C / 255.0f, 0x2C / 255.0f, 0x2C / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x2C / 255.0f, 0x2C / 255.0f, 0x2C / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0x24 / 255.0f, 0x24 / 255.0f, 0x24 / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, kTextBright);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x5A / 255.0f, 0x5A / 255.0f, 0x5A / 255.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::SmallButton(name);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
}

// Volt's ToggleSwitch (App.xaml): 36x20 track, 14 px thumb, neutral greys. Replaces the
// square ImGui checkbox everywhere in the menu.
bool VoltToggle(const char* label, bool* value) {
    ImGui::PushID(label);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = 26.0f;
    const bool pressed = ImGui::InvisibleButton("##row", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    if (pressed) *value = !*value;

    if (hovered) {
        draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height),
                            IM_COL32(0x22, 0x22, 0x22, 140), 5.0f);
    }

    draw->AddText(ImVec2(pos.x, pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f),
                  ImGui::GetColorU32(*value ? kTextPrimary : kTextSecondary), label);

    const float trackWidth = 36.0f;
    const float trackHeight = 20.0f;
    const ImVec2 track(pos.x + width - trackWidth, pos.y + (height - trackHeight) * 0.5f);
    const ImU32 trackColor = *value ? kAccentTrackU32 : IM_COL32(0x2A, 0x29, 0x30, 255);
    const ImU32 trackEdge = *value ? kAccentU32 : IM_COL32(0x3A, 0x39, 0x40, 255);
    const ImU32 thumbColor = *value ? IM_COL32(0xF2, 0xF2, 0xF2, 255) : IM_COL32(0xCC, 0xCC, 0xCC, 255);
    draw->AddRectFilled(track, ImVec2(track.x + trackWidth, track.y + trackHeight), trackColor,
                        trackHeight * 0.5f);
    draw->AddRect(track, ImVec2(track.x + trackWidth, track.y + trackHeight), trackEdge,
                  trackHeight * 0.5f);
    const float thumbX = *value ? track.x + trackWidth - 2.0f - 7.0f : track.x + 2.0f + 7.0f;
    draw->AddCircleFilled(ImVec2(thumbX, track.y + trackHeight * 0.5f), 7.0f, thumbColor);

    ImGui::PopID();
    return pressed;
}

bool VoltSliderFloat(const char* label, float* value, float low, float high, const char* fmt);

// Integer row: the same track drives a float copy, and the stored value is the rounded result.
bool VoltSliderInt(const char* label, int* value, int low, int high, const char* fmt) {
    float temp = static_cast<float>(*value);
    const bool changed =
        VoltSliderFloat(label, &temp, static_cast<float>(low), static_cast<float>(high), fmt);
    if (changed) {
        temp = std::clamp(std::round(temp), static_cast<float>(low), static_cast<float>(high));
        *value = static_cast<int>(temp);
    }
    return changed;
}

// Volt numeric row: name left, value right, thin 4 px track underneath (their sliders are
// minimal; scrollbars are 4 px too). Clicking or dragging anywhere on the row sets the value.
bool VoltSliderFloat(const char* label, float* value, float low, float high, const char* fmt) {
    ImGui::PushID(label);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float rowHeight = 32.0f;

    const bool pressed = ImGui::InvisibleButton("##slider", ImVec2(width, rowHeight));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    if ((pressed || active) && width > 1.0f) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - pos.x) / width, 0.0f, 1.0f);
        const float next = low + t * (high - low);
        if (next != *value) {
            *value = next;
            changed = true;
        }
    }

    char text[64];
    std::snprintf(text, sizeof(text), fmt, *value);
    const ImVec2 valueSize = ImGui::CalcTextSize(text);
    draw->AddText(pos, ImGui::GetColorU32(kTextSecondary), label);
    draw->AddText(ImVec2(pos.x + width - valueSize.x, pos.y), ImGui::GetColorU32(kTextPrimary),
                  text);

    const float trackY = pos.y + 22.0f;
    const float trackHeight = 4.0f;
    float t = high > low ? (*value - low) / (high - low) : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float handleX = pos.x + width * t;
    draw->AddRectFilled(ImVec2(pos.x, trackY), ImVec2(pos.x + width, trackY + trackHeight),
                        IM_COL32(0x2D, 0x2C, 0x33, 255), trackHeight * 0.5f);
    const ImU32 fillColor = (hovered || active) ? kAccentBrightU32 : kAccentU32;
    draw->AddRectFilled(ImVec2(pos.x, trackY), ImVec2(handleX, trackY + trackHeight), fillColor,
                        trackHeight * 0.5f);
    draw->AddRectFilled(ImVec2(handleX - 2.0f, trackY - 5.0f),
                        ImVec2(handleX + 2.0f, trackY + trackHeight + 5.0f),
                        IM_COL32(0xF2, 0xF0, 0xF5, 255), 2.0f);

    ImGui::PopID();
    return changed;
}

// Config colours are stored as 0xRRGGBB with no alpha; ColorEdit3 works in floats. The round trip
// keeps every channel exactly, so the ini value survives a pass through the picker unchanged.
bool ColorRow(const char* label, int* value) {
    float rgb[3] = {
        static_cast<float>((*value >> 16) & 0xFF) / 255.0f,
        static_cast<float>((*value >> 8) & 0xFF) / 255.0f,
        static_cast<float>(*value & 0xFF) / 255.0f,
    };
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - 62.0f, 0.0f));
    ImGui::SetNextItemWidth(62.0f);
    ImGui::PushID(label);
    const bool changed = ImGui::ColorEdit3(
        "##swatch", rgb,
        ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_PickerHueBar);
    ImGui::PopID();
    if (changed) {
        const auto channel = [](float v) {
            return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        };
        *value = (channel(rgb[0]) << 16) | (channel(rgb[1]) << 8) | channel(rgb[2]);
    }
    return changed;
}

ImU32 Rgb(int value, int alpha = 255) {
    const ImU32 v = static_cast<ImU32>(value & 0xFFFFFF);
    return IM_COL32((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF, alpha);
}

// Thin underline tabs, the shape the reference menu uses under its top bar. The active page and
// the hovered page get a text colour change; only the active page draws the magenta rule.
void SubTabBar(const char* const* labels, int count, int* value) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(18.0f, 0.0f));
    for (int index = 0; index < count; ++index) {
        if (index > 0) ImGui::SameLine();
        const ImVec2 text = ImGui::CalcTextSize(labels[index]);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const bool active = *value == index;
        if (ImGui::InvisibleButton(labels[index], ImVec2(text.x, text.y + 12.0f))) *value = index;
        const bool hovered = ImGui::IsItemHovered();
        draw->AddText(ImVec2(pos.x, pos.y + 1.0f),
                      ImGui::GetColorU32(active ? kTextBright
                                                : (hovered ? kTextSecondary : kTextMuted)),
                      labels[index]);
        if (active) {
            draw->AddRectFilled(ImVec2(pos.x, pos.y + text.y + 6.0f),
                                ImVec2(pos.x + text.x, pos.y + text.y + 8.0f),
                                ImGui::GetColorU32(kAccent));
        }
    }
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
}

// Small vector glyphs for the top tab bar: crosshair, eye, person, globe, people, gear, pulse.
// Drawn rather than icon-font glyphs so the overlay ships without a second font atlas.
void TabIcon(ImDrawList* draw, const ImVec2& centre, int kind, ImU32 color) {
    const float r = 6.0f;
    switch (kind) {
        case 0:  // crosshair
            draw->AddCircle(centre, r - 1.0f, color, 16, 1.4f);
            draw->AddCircleFilled(centre, 1.2f, color);
            draw->AddLine(ImVec2(centre.x - r - 2.0f, centre.y), ImVec2(centre.x - r + 2.0f, centre.y), color, 1.4f);
            draw->AddLine(ImVec2(centre.x + r - 2.0f, centre.y), ImVec2(centre.x + r + 2.0f, centre.y), color, 1.4f);
            draw->AddLine(ImVec2(centre.x, centre.y - r - 2.0f), ImVec2(centre.x, centre.y - r + 2.0f), color, 1.4f);
            draw->AddLine(ImVec2(centre.x, centre.y + r - 2.0f), ImVec2(centre.x, centre.y + r + 2.0f), color, 1.4f);
            break;
        case 1:  // eye
            draw->AddEllipse(centre, ImVec2(r + 2.0f, r - 2.5f), color, 0.0f, 20, 1.4f);
            draw->AddCircleFilled(centre, 2.0f, color);
            break;
        case 2:  // person
            draw->AddCircleFilled(ImVec2(centre.x, centre.y - 3.5f), 2.8f, color);
            draw->AddRectFilled(ImVec2(centre.x - 4.5f, centre.y + 0.5f),
                                ImVec2(centre.x + 4.5f, centre.y + 5.5f), color, 2.5f);
            break;
        case 3:  // globe
            draw->AddCircle(centre, r, color, 20, 1.3f);
            draw->AddLine(ImVec2(centre.x - r, centre.y), ImVec2(centre.x + r, centre.y), color, 1.1f);
            draw->AddEllipse(centre, ImVec2(r * 0.45f, r), color, 0.0f, 16, 1.1f);
            break;
        case 4:  // people
            draw->AddCircleFilled(ImVec2(centre.x - 3.0f, centre.y - 3.0f), 2.4f, color);
            draw->AddCircleFilled(ImVec2(centre.x + 3.5f, centre.y - 1.5f), 2.0f, color);
            draw->AddRectFilled(ImVec2(centre.x - 6.0f, centre.y + 0.5f),
                                ImVec2(centre.x + 0.5f, centre.y + 5.0f), color, 2.0f);
            draw->AddRectFilled(ImVec2(centre.x + 0.5f, centre.y + 2.0f),
                                ImVec2(centre.x + 6.0f, centre.y + 5.5f), color, 2.0f);
            break;
        case 5: {  // gear
            draw->AddCircle(centre, r - 2.0f, color, 16, 1.3f);
            draw->AddCircleFilled(centre, 1.6f, color);
            for (int i = 0; i < 6; ++i) {
                const float angle = 3.14159265f * 2.0f * static_cast<float>(i) / 6.0f;
                draw->AddLine(ImVec2(centre.x + std::cos(angle) * (r - 1.0f),
                                     centre.y + std::sin(angle) * (r - 1.0f)),
                              ImVec2(centre.x + std::cos(angle) * (r + 1.5f),
                                     centre.y + std::sin(angle) * (r + 1.5f)),
                              color, 1.6f);
            }
            break;
        }
        default: {  // pulse
            const ImVec2 points[5] = {ImVec2(centre.x - 7.0f, centre.y),
                                      ImVec2(centre.x - 3.0f, centre.y),
                                      ImVec2(centre.x - 1.0f, centre.y - 5.0f),
                                      ImVec2(centre.x + 2.0f, centre.y + 5.0f),
                                      ImVec2(centre.x + 7.0f, centre.y)};
            draw->AddPolyline(points, 5, color, 0, 1.5f);
            break;
        }
    }
}

}  // namespace

bool App::InitCore() {
    if (m_kernelMode) {
        CrashLog::Note("init: kernel mode requested");
        if (!m_kernel.Open()) {
            m_error = L"Kernel mode was selected but the driver is not available: " +
                      m_kernel.Message() +
                      L"\n\nStart the loader in user mode, or load the driver and try again.";
            CrashLog::Notef("init: kernel mode unavailable, %s",
                            Narrow(m_kernel.Message()).c_str());
            return false;
        }
        m_game.SetKernel(&m_kernel);
        // Target needs it too: in kernel mode the module base comes from the driver, not from
        // EnumProcessModules, so the chain resolves with no handle at all.
        m_target.SetKernel(&m_kernel);
        CrashLog::Note("init: kernel transport open");
    }

    CrashLog::Note("init: config");
    m_config.Load(Config::DefaultPath());
    CrashLog::Notef("init: config loaded from %s", Config::DefaultPath().string().c_str());
    m_friends.Load();
    m_waypoints.Load();
    m_aimbot.SetFriends(&m_friends);
    m_target.SetProcessName(m_config.processName);
    m_game.Bind(&m_target);
    // Release check runs on its own thread; a slow or failing GitHub request never stalls a frame.
    m_updater.Start();
    return true;
}

bool App::Init(HINSTANCE instance) {
    if (!InitCore()) return false;

    CrashLog::Note("init: overlay window and device");
    if (!m_overlay.Init(instance)) {
        m_error = m_overlay.LastError();
        return false;
    }

    CrashLog::Note("init: first target/game refresh");
    m_target.Refresh();
    m_game.Refresh();
    m_lastFrame = std::chrono::steady_clock::now();
    CrashLog::Notef("init: done (build %s, table %s, source %s)",
                    m_game.Status().buildId.empty() ? "unknown" : m_game.Status().buildId.c_str(),
                    RbxOffsets::kActiveBuild.c_str(), m_game.Status().tableSource.c_str());
    return true;
}

int App::Run() {
    auto last = std::chrono::steady_clock::now();
    if (m_preview) m_menuOpen = true;

    while (true) {
        // Unload is a plain flag so the request can come from any panel; breaking here keeps the
        // ImGui frame balanced (the click is handled in the previous frame's DrawUi).
        if (m_quit) { CrashLog::Note("loop: unload requested"); break; }
        // An in-place update was staged: leave the frame loop so the swap script can replace the exe.
        if (m_updater.RestartScheduled()) { CrashLog::Note("loop: update staged, restarting"); break; }
        if (!m_overlay.BeginFrame()) {
            CrashLog::Notef("loop: overlay frame failed, %s", Narrow(m_overlay.LastError()).c_str());
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        const float delta = std::chrono::duration<float>(now - last).count();
        last = now;
        m_elapsed += delta;
        if (delta > 0.0f) {
            const float instant = 1.0f / delta;
            m_fps = m_fps <= 0.0f ? instant : m_fps * 0.9f + instant * 0.1f;
        }

        if (m_lastTargetRefresh < 0.0 || m_elapsed - m_lastTargetRefresh > 0.5) {
            m_target.Refresh();
            m_game.Refresh();
            m_lastTargetRefresh = m_elapsed;
        }
        if (m_game.Status().resolved) {
            m_game.RefreshCharacter();
            // Only the features that read entities ask for them. With the menu closed and ESP,
            // aim, trigger, radar, the hit markers and the character exploits all off, the world
            // walk is skipped instead of running 180 times a second for nobody. m_menuOpen is
            // last frame's value: it is flipped further down, one frame of delay here is
            // harmless because the demand only grows.
            const bool wantsEntities =
                m_menuOpen || m_config.espEnabled || m_config.espChams || m_config.radarEnabled ||
                m_config.aimEnabled || m_config.triggerEnabled || m_config.hitmarkerEnabled ||
                m_config.hitsoundEnabled || m_config.killsoundEnabled || m_config.noclipEnabled ||
                m_config.hideSelfEnabled || m_config.hitboxEnabled;
            // Bone positions are one read per bone per entity at 60 Hz. Only the skeleton, the head
            // dot and the aim/trigger points consume them; a box-and-name ESP does not.
            const bool wantsBones =
                (m_config.espEnabled && (m_config.espSkeleton || m_config.espHeadDot)) ||
                m_config.aimEnabled || m_config.triggerEnabled;
            // The occluder cache is a full walk of every world part, rebuilt every 4 s. It is only
            // worth that when a line-of-sight colour or the wall bang actually reads it.
            const bool wantsVisibility =
                m_config.wallbangEnabled ||
                (m_config.espVisCheck && (m_config.espEnabled || m_config.espChams));
            m_game.SetScanDemand(wantsEntities, wantsBones, wantsVisibility);
            // Chunked world scan: a bounded slice per frame, so a large map never stalls the loop.
            m_game.TickEntities(1500, m_elapsed);
        }

        const TargetStatus& target = m_target.Status();
        const GameStatus& game = m_game.Status();

        // Every 5 s: the last writes, on disk. A client that hard-closes between two frames of this
        // process used to leave nothing behind, because the journal was only written when the
        // disappearance was observed from here.
        if (target.processFound &&
            (m_lastJournalSnapshot < 0.0 || m_elapsed - m_lastJournalSnapshot > 5.0)) {
            m_lastJournalSnapshot = m_elapsed;
            SnapshotWriteJournal();
        }

        // Leave with Roblox instead of hanging over the desktop. A cold start has never seen the
        // process, so the startup wait is untouched; only a client we did track can time out.
        if (target.processFound) {
            m_targetSeen = true;
            m_targetLastSeen = now;
        } else if (!m_preview && m_targetSeen &&
                   std::chrono::duration<float>(now - m_targetLastSeen).count() > 2.0f) {
            CrashLog::Note("loop: client process disappeared");
            // The client is gone. Its last words are in its own log; what it cannot tell us is
            // which of our writes preceded the death, so the journal is written here. If it was a
            // crash (RBXCRASH in the client log) this file names the last feature that wrote.
            DumpWriteJournalOnExit();
            break;
        }

        const bool buildOk = game.buildMatches || m_config.allowOtherBuild;
        const bool canUse = target.CanWrite() && buildOk && game.resolved;
        const bool canRead = target.CanRead() && buildOk && game.resolved;

        // Cursor in client space, shared by the FOV ring, the crosshair, the hit markers and the
        // damage attribution (the crosshair has to be on a character for a drop to count as ours).
        const bool gameForeground = target.window != nullptr && GetForegroundWindow() == target.window;
        float cursorX = -1.0f;
        float cursorY = -1.0f;
        bool cursorInClient = false;
        if (gameForeground && target.window != nullptr) {
            POINT cursor{};
            if (GetCursorPos(&cursor) && ScreenToClient(target.window, &cursor)) {
                cursorX = static_cast<float>(cursor.x);
                cursorY = static_cast<float>(cursor.y);
                cursorInClient = true;
            }
        }

        const bool capturing = keys::Capturing();
        const bool menuDown = !capturing && KeyDown(m_config.menuKey);
        if (menuDown && !m_menuKeyDown) m_menuOpen = !m_menuOpen;
        m_menuKeyDown = menuDown;

        const bool speedDown = !capturing && KeyDown(m_config.speedKey);
        if (speedDown && !m_speedKeyDown && canUse) m_config.speedEnabled = !m_config.speedEnabled;
        m_speedKeyDown = speedDown;

        const bool flyDown = !capturing && KeyDown(m_config.flyKey);
        if (flyDown && !m_flyKeyDown && canUse) m_config.flyEnabled = !m_config.flyEnabled;
        m_flyKeyDown = flyDown;

        const bool jumpDown = !capturing && KeyDown(m_config.jumpKey);
        if (jumpDown && !m_jumpKeyDown && canUse) m_config.jumpEnabled = !m_config.jumpEnabled;
        m_jumpKeyDown = jumpDown;

        const bool espDown = !capturing && KeyDown(m_config.espKey);
        if (espDown && !m_espKeyDown && canRead) m_config.espEnabled = !m_config.espEnabled;
        m_espKeyDown = espDown;

        MoveKeys keys;
        keys.forward = KeyDown('W');
        keys.back = KeyDown('S');
        keys.left = KeyDown('A');
        keys.right = KeyDown('D');
        keys.up = KeyDown(VK_SPACE);
        keys.down = KeyDown(VK_CONTROL);
        m_movement.Tick(m_game, m_config, keys, m_elapsed, canUse);
        m_jump.Tick(m_game, m_config, m_elapsed, canUse);
        // Noclip / hitbox expander / wall bang / lighting. The slider-driven passes pause while
        // the menu is open so a value being dragged is not fought by the re-assert loop; noclip
        // and hide-self keep running because they have no draggable value.
        m_exploits.Tick(m_game, m_config, m_elapsed, canUse, !m_menuOpen);
        m_aimbot.Tick(m_game, m_config, target.window, canUse && !m_menuOpen);
        // Target hovering: a soft cursor pull that yields to the aimbot while its key is held.
        m_hover.Tick(m_game, m_config, target.window, canRead && !m_menuOpen, m_menuOpen);
        m_trigger.Tick(m_game, m_config, target.window, canRead && !m_menuOpen, m_elapsed, m_friends);
        RECT clientRectangle{};
        if (target.window != nullptr && !IsIconic(target.window)) {
            clientRectangle = ClientRectOnScreen(target.window);
        }
        if (clientRectangle.right - clientRectangle.left < 100) {
            clientRectangle = FallbackRect(m_preview);
        }
        const float clientW = static_cast<float>(clientRectangle.right - clientRectangle.left);
        const float clientH = static_cast<float>(clientRectangle.bottom - clientRectangle.top);

        m_hitsound.Tick(m_game, m_config, m_elapsed, cursorX, cursorY, clientW, clientH,
                        cursorInClient);
        m_clicker.Tick(m_config, target.window, m_elapsed);

        // Each damage event drives one hit marker; the top-right toast feed is gone, so nothing
        // else consumes it.
        HitEvent event;
        while (m_hitsound.PopEvent(event)) m_hitmarker.Push(event);
        m_hitmarker.Tick(m_elapsed);
        m_performance.Tick(m_elapsed, m_game);
        m_watermark.Tick(m_elapsed, delta * 1000.0f, m_game);

        RECT rectangle{};
        if (target.window != nullptr && !IsIconic(target.window)) {
            rectangle = ClientRectOnScreen(target.window);
        }
        if (rectangle.right - rectangle.left < 100) {
            rectangle = FallbackRect(m_preview);
        }

        // Is the cursor over the last frame's dock? If so the overlay stops being click-through
        // even with the menu closed, so the dock can be clicked from the game. Layered windows
        // hit-test by pixel alpha, so every transparent pixel still passes the click through.
        {
            POINT hudCursor{};
            m_dockHover = false;
            if (m_dockMax.x > m_dockMin.x && GetCursorPos(&hudCursor)) {
                const float sx = static_cast<float>(hudCursor.x - rectangle.left);
                const float sy = static_cast<float>(hudCursor.y - rectangle.top);
                m_dockHover = sx >= m_dockMin.x - 2.0f && sx <= m_dockMax.x + 2.0f &&
                              sy >= m_dockMin.y - 2.0f && sy <= m_dockMax.y + 2.0f;
            }
        }
        m_overlay.ResizeTarget(rectangle);

        const float dpiScale = static_cast<float>(GetDpiForWindow(m_overlay.Window())) / 96.0f;
        m_overlay.SetUiScale(dpiScale * m_config.uiScale);

        m_overlay.SetVisible(m_preview || m_menuOpen || gameForeground);

        ApplyClickThrough();
        // FOV ring: same client-space cursor the aimbot measures from (GetCursorPos +
        // ScreenToClient), so the ring is the real gate, not an approximation. It is only
        // meaningful over the game, so it follows the game-foreground rule.
        const float clientWidth = static_cast<float>(rectangle.right - rectangle.left);
        const float clientHeight = static_cast<float>(rectangle.bottom - rectangle.top);
        ImDrawList* background = ImGui::GetBackgroundDrawList();

        // Cursor in client space, shared by the FOV ring, the crosshair and the hit markers.
        if (m_config.aimFovCircle && cursorInClient) {
            background->AddCircle(ImVec2(cursorX, cursorY), m_config.aimFov, IM_COL32(232, 232, 238, 90), 0,
                                  1.2f);
        }

        if (m_config.hoverEnabled && m_config.hoverCircle) {
            float hoverX = 0.0f;
            float hoverY = 0.0f;
            if (m_hover.TargetScreenPoint(hoverX, hoverY)) {
                background->AddCircle(ImVec2(hoverX, hoverY), 16.0f, IM_COL32(232, 232, 238, 120), 0,
                                      1.2f);
            }
        }

        DrawEsp(background, m_game, m_config, clientWidth, clientHeight);
        DrawRadar(background, m_game, m_config, &m_friends, clientWidth, clientHeight);
        m_waypoints.Draw(background, m_game, clientWidth, clientHeight);
        if (cursorInClient) {
            DrawCrosshair(background, m_config, cursorX, cursorY, clientWidth, clientHeight);
        }
        m_hitmarker.Draw(background, m_game, m_config);
        m_performance.Draw(background, clientWidth, clientHeight, m_config);
        m_watermark.Draw(background, clientWidth, clientHeight, m_config);
        if (m_config.figureEnabled && (!m_config.figureMenuOnly || m_menuOpen)) {
            DrawFigure(background, clientWidth, clientHeight);
        }

        DrawHud();
        DrawUi();
        m_overlay.EndFrame();

        // Pace the loop instead of spinning as fast as the machine allows. Every iteration costs a
        // GPU copy, a CPU blit and a full character refresh, so an uncapped loop is CPU taken
        // straight out of the game's frame budget. Sleep(1) granularity is 1 ms here because
        // main() calls timeBeginPeriod(1).
        const double frameSeconds =
            1.0 / static_cast<double>(std::clamp(m_config.overlayFps, 30, 360));
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                  std::chrono::duration<double>(frameSeconds));
        for (;;) {
            const double remaining =
                std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0.0) break;
            if (remaining > 0.003) {
                Sleep(1);
            } else {
                SwitchToThread();
            }
        }
    }

    m_aimbot.Shutdown(m_game);
    m_exploits.Shutdown(m_game);
    m_movement.Shutdown(m_game);
    m_jump.Shutdown(m_game);
    m_hitsound.Shutdown();
    m_clicker.Shutdown();
    m_friends.Save();
    m_waypoints.Save();
    m_config.Save(Config::DefaultPath());
    m_overlay.Shutdown();
    CrashLog::Note("shutdown complete");
    return 0;
}

void App::SnapshotWriteJournal() {
    const unsigned cursor = m_game.WriteCount();
    if (cursor == m_lastJournalCursor) return;
    m_lastJournalCursor = cursor;

    const std::filesystem::path path =
        Config::DefaultPath().parent_path() / "write_journal.live.txt";
    std::ofstream file(path, std::ios::trunc);
    if (!file) return;
    file << "write journal, newest first (live snapshot, client still running)\n";
    file << "build: " << RbxOffsets::kActiveBuild << "\n\n";
    file << m_game.WriteJournal();
}

void App::DumpWriteJournalOnExit() {
    const std::filesystem::path path =
        Config::DefaultPath().parent_path() / "write_journal.txt";
    std::ofstream file(path, std::ios::trunc);
    if (!file) {
        CrashLog::Note("journal: could not open write_journal.txt");
        return;
    }
    file << "write journal, newest first (client process ended)\n";
    file << "build: " << RbxOffsets::kActiveBuild << "\n\n";
    file << m_game.WriteJournal();
    file << "\n---- client log tail ----\n";
    file << NewestClientLogTail(80) << "\n";
    CrashLog::Notef("journal: wrote %s", path.string().c_str());
}

void App::ApplyClickThrough() {
    m_overlay.SetClickThrough(!m_menuOpen && !m_dockHover && m_config.clickThroughWhenClosed);
}

void App::DrawUi() {
    if (!m_menuOpen) return;

    // Rebuild only when one of the appearance settings actually changed: the theme write is
    // cheap but it resets the overlay's UI scale, so doing it every frame would fight it. A hash
    // over every token means a colour picker, a preset and a manually edited value all trigger the
    // same rebuild, instead of one comparison per control that is easy to forget to extend.
    static std::size_t themedHash = 0;
    static bool themed = false;
    std::size_t themeHash = 0xCBF29CE484222325ull;
    auto hashIn = [&themeHash](unsigned value) {
        themeHash ^= value;
        themeHash *= 0x100000001B3ull;
    };
    hashIn(static_cast<unsigned>(m_config.uiAccent));
    hashIn(static_cast<unsigned>(m_config.uiColorBackground));
    hashIn(static_cast<unsigned>(m_config.uiColorPanel));
    hashIn(static_cast<unsigned>(m_config.uiColorField));
    hashIn(static_cast<unsigned>(m_config.uiColorBorder));
    hashIn(static_cast<unsigned>(m_config.uiColorBorderStrong));
    hashIn(static_cast<unsigned>(m_config.uiColorText));
    hashIn(static_cast<unsigned>(m_config.uiColorMuted));
    // Floats are compared through their bits: rounding is what the style cares about, and the
    // sliders only ever produce exact values.
    hashIn(std::bit_cast<unsigned>(m_config.uiOpacity));
    hashIn(std::bit_cast<unsigned>(m_config.uiRounding));
    if (!themed || themeHash != themedHash) {
        ApplyAppearance(m_config, m_overlay.UiScale());
        themedHash = themeHash;
        themed = true;
    }

    // Fit the menu to the game window's client area: the overlay is sized to the Roblox client,
    // so a fixed 820 px menu would draw its right edge (and the toggles on it) off-screen.
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    static ImVec2 fittedDisplay(0.0f, 0.0f);
    const ImGuiCond fitCond = (fittedDisplay.x != display.x || fittedDisplay.y != display.y)
                                  ? ImGuiCond_Always
                                  : ImGuiCond_FirstUseEver;
    fittedDisplay = display;
    const float menuWidth = std::clamp(display.x - 48.0f, 560.0f, 820.0f);
    const float menuHeight = std::clamp(display.y - 48.0f, 400.0f, 560.0f);

    ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), fitCond);
    ImGui::SetNextWindowSize(ImVec2(menuWidth, menuHeight), fitCond);
    ImGui::SetNextWindowSizeConstraints(ImVec2(560.0f, 400.0f), ImVec2(FLT_MAX, FLT_MAX));

    bool open = true;
    ImGui::Begin("##roblox_external", &open,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse);
    if (!open) {
        ImGui::End();
        m_menuOpen = false;
        return;
    }

    // Volt title band: solid #161616 strip, 1 px rule, centred muted title, mark on the left.
    ImDrawList* windowDraw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const float windowWidth = ImGui::GetWindowSize().x;
    const float titleHeight = 40.0f;
    windowDraw->AddRectFilled(origin, ImVec2(origin.x + windowWidth, origin.y + titleHeight),
                              ImGui::GetColorU32(kTitleBg));
    windowDraw->AddLine(ImVec2(origin.x, origin.y + titleHeight),
                        ImVec2(origin.x + windowWidth, origin.y + titleHeight),
                        ImGui::GetColorU32(kBorder), 1.0f);
    if (m_config.uiHighlight) {
        windowDraw->AddRectFilled(origin, ImVec2(origin.x + windowWidth, origin.y + 2.0f),
                                  ImGui::GetColorU32(kAccent));
    }

    DrawBrandMark(windowDraw, ImVec2(origin.x + 24.0f, origin.y + titleHeight * 0.5f), 22.0f,
                  ImGui::GetColorU32(kAccentBright), SealTexture(), m_seal.Width(),
                  m_seal.Height());

    const char* titleText = "ILLUMINATI";
    const ImVec2 titleSize = ImGui::CalcTextSize(titleText);
    windowDraw->AddText(ImVec2(origin.x + (windowWidth - titleSize.x) * 0.5f, origin.y + 13.0f),
                        ImGui::GetColorU32(kTextBright), titleText);

    // Only a close glyph sits here. The fps readout and the "hide" pill that used to share
    // this corner are gone; the menu key closes the window.
    ImGui::SetCursorScreenPos(ImVec2(origin.x + windowWidth - 42.0f, origin.y + 8.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(0x22 / 255.0f, 0x22 / 255.0f, 0x22 / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4(0x2C / 255.0f, 0x2C / 255.0f, 0x2C / 255.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, kTextSecondary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (ImGui::Button("x", ImVec2(26.0f, 24.0f))) m_menuOpen = false;
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);

    ImGui::SetCursorPos(ImVec2(ImGui::GetStyle().WindowPadding.x, titleHeight + 8.0f));

    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const ImVec2 area = ImGui::GetContentRegionAvail();

    auto railTab = [&](const char* label, int index) {
        const bool active = m_tab == index;
        const ImVec2 itemPos = ImGui::GetCursorScreenPos();
        const float itemWidth = ImGui::GetContentRegionAvail().x;
        const float itemHeight = 30.0f;
        if (ImGui::InvisibleButton(label, ImVec2(itemWidth, itemHeight))) m_tab = index;
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (active || hovered) {
            draw->AddRectFilled(
                itemPos, ImVec2(itemPos.x + itemWidth, itemPos.y + itemHeight),
                ImGui::GetColorU32(active ? ImVec4(0x24 / 255.0f, 0x24 / 255.0f, 0x24 / 255.0f, 1.0f)
                                          : ImVec4(0x22 / 255.0f, 0x22 / 255.0f, 0x22 / 255.0f, 1.0f)),
                5.0f);
        }
        draw->AddText(
            ImVec2(itemPos.x + 10.0f, itemPos.y + (itemHeight - ImGui::GetTextLineHeight()) * 0.5f),
            ImGui::GetColorU32(active ? kTextBright : kTextSecondary), label);
    };

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kWindowBg);
    ImGui::BeginChild("##rail", ImVec2(178.0f, area.y), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::TextColored(kTextFaint, "MENU");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    railTab("MOVEMENT", 0);
    railTab("CHARACTER", 1);
    railTab("WORLD", 2);
    railTab("ESP", 3);
    railTab("AIMBOT", 4);
    railTab("VISUALS", 5);
    railTab("PLAYERS", 6);
    railTab("STATUS", 7);
    railTab("SETTINGS", 8);

    const float footer = ImGui::GetContentRegionAvail().y - 76.0f;
    if (footer > 0.0f) ImGui::Dummy(ImVec2(0.0f, footer));
    ImGui::Separator();
    ImGui::TextColored(target.CanRead() ? kGood : kBad, "%s",
                       target.memoryViaKernel
                           ? "kernel: read"
                           : (target.CanRead() ? "handle: read" : "handle: denied"));
    ImGui::TextColored(target.CanWrite() ? kGood : kWarn, "%s",
                       target.CanWrite()
                           ? (target.memoryViaKernel ? "kernel: write" : "handle: write")
                           : "handle: read-only");
    ImGui::TextColored(game.resolved ? kGood : kWarn, "%s",
                       game.resolved ? "chain: resolved" : "chain: unresolved");
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kWindowBg);
    ImGui::BeginChild("##content", ImVec2(0.0f, area.y), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    switch (m_tab) {
        case 1: DrawCharacterPanel(); break;
        case 2: DrawWorldPanel(); break;
        case 3: DrawEspPanel(); break;
        case 4: DrawAimbotPanel(); break;
        case 5: DrawVisualsPanel(); break;
        case 6: DrawPlayersPanel(); break;
        case 7: DrawStatusPanel(); break;
        case 8: DrawSettingsPanel(); break;
        default: DrawMovementPanel(); break;
    }
    ImGui::EndChild();

    ImGui::End();
}

void App::DrawHud() {
    m_dockMin = ImVec2(0.0f, 0.0f);
    m_dockMax = ImVec2(0.0f, 0.0f);
    if (!m_config.hudEnabled) return;

    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const GameStatus& game = m_game.Status();
    const TargetStatus& target = m_target.Status();

    std::string localName;
    for (const Entity& entity : m_game.Entities()) {
        if (entity.isLocal && !entity.name.empty()) {
            localName = entity.name;
            break;
        }
    }
    if (localName.empty()) localName = "guest";

    const ImVec4 stateColor = !target.processFound ? kDanger
                              : !game.resolved   ? kModified
                              : !game.buildMatches ? kModified
                                                   : kSuccess;
    const char* const stateLabel = !target.processFound ? "OFFLINE"
                                   : !game.resolved      ? "NO CHAIN"
                                   : !game.buildMatches  ? "BUILD"
                                                         : "LIVE";

    const int seconds = static_cast<int>(m_elapsed);
    char fpsText[32];
    char frameText[32];
    char sessionText[32];
    std::snprintf(fpsText, sizeof(fpsText), "%d FPS", static_cast<int>(std::lround(m_fps)));
    std::snprintf(frameText, sizeof(frameText), "%.1f ms", m_fps > 1.0f ? 1000.0f / m_fps : 0.0f);
    std::snprintf(sessionText, sizeof(sessionText), "%02d:%02d:%02d", (seconds / 3600) % 100,
                  (seconds / 60) % 60, seconds % 60);

    const float margin = 16.0f;
    const float pillHeight = 34.0f;
    const float textHeight = ImGui::GetTextLineHeight();
    const float textY = margin + (pillHeight - textHeight) * 0.5f;
    const float padX = 12.0f;
    const float dividerGap = 9.0f;

    const ImVec2 titleSize = ImGui::CalcTextSize("ILLUMINATI");
    const ImVec2 fpsSize = ImGui::CalcTextSize(fpsText);
    const ImVec2 frameSize = ImGui::CalcTextSize(frameText);
    const ImVec2 sessionSize = ImGui::CalcTextSize(sessionText);
    const ImVec2 nameSize = ImGui::CalcTextSize(localName.c_str());
    const ImVec2 stateSize = ImGui::CalcTextSize(stateLabel);

    const float emblemWidth = 22.0f;
    float pillWidth = padX + emblemWidth + 8.0f + titleSize.x + dividerGap;
    pillWidth += stateSize.x + 10.0f + fpsSize.x + 10.0f + frameSize.x + 10.0f + sessionSize.x;
    pillWidth += 10.0f + nameSize.x + padX;

    const ImVec2 pillMin(margin, margin);
    const ImVec2 pillMax(margin + pillWidth, margin + pillHeight);
    draw->AddRectFilled(pillMin, pillMax, ImGui::GetColorU32(kPanelBg), 7.0f);
    draw->AddRect(pillMin, pillMax, ImGui::GetColorU32(kBorder), 7.0f, 0, 1.0f);

    DrawBrandMark(draw, ImVec2(margin + padX + emblemWidth * 0.5f, margin + pillHeight * 0.5f),
                  18.0f, ImGui::GetColorU32(kAccentBright), SealTexture(), m_seal.Width(),
                  m_seal.Height());

    float x = margin + padX + emblemWidth + 8.0f;
    draw->AddText(ImVec2(x, textY), ImGui::GetColorU32(kTextBright), "ILLUMINATI");
    x += titleSize.x + dividerGap;

    auto divider = [&](float at) {
        draw->AddLine(ImVec2(at, margin + 9.0f), ImVec2(at, margin + pillHeight - 9.0f),
                      ImGui::GetColorU32(kBorderStrong), 1.0f);
    };
    auto segment = [&](const char* text, ImVec2 size, ImU32 color) {
        draw->AddText(ImVec2(x, textY), color, text);
        x += size.x;
    };

    divider(x);
    x += dividerGap;
    // Live state dot, then the numbers. Frame time is what this process measures; there is no
    // verified ping source on this build, so nothing is labelled as latency.
    draw->AddCircleFilled(ImVec2(x + 3.0f, margin + pillHeight * 0.5f), 3.5f,
                          ImGui::GetColorU32(stateColor));
    x += 10.0f;
    segment(stateLabel, stateSize, ImGui::GetColorU32(kTextSecondary));
    x += 10.0f;
    divider(x);
    x += dividerGap;
    segment(fpsText, fpsSize, ImGui::GetColorU32(kTextBright));
    x += 10.0f;
    segment(frameText, frameSize, ImGui::GetColorU32(kTextSecondary));
    x += 10.0f;
    divider(x);
    x += dividerGap;
    segment(sessionText, sessionSize, ImGui::GetColorU32(kTextSecondary));
    x += 10.0f;
    divider(x);
    x += dividerGap;
    segment(localName.c_str(), nameSize, ImGui::GetColorU32(kTextPrimary));

    // ---- active bind list, under the pill ----
    if (m_config.hudShowBinds) {
        struct BindRow {
            const char* name;
            int vk;
            bool on;
        };
        const BindRow rows[] = {
            {"Silent aim", 0, m_config.aimEnabled && m_config.aimMode == 2},
            {"Aim assist", m_config.aimKey, m_config.aimEnabled && m_config.aimMode != 2},
            {"Triggerbot", m_config.triggerKey, m_config.triggerEnabled},
            {"ESP", m_config.espKey, m_config.espEnabled},
            {"Radar", 0, m_config.radarEnabled},
            {"Speed", m_config.speedKey, m_config.speedEnabled},
            {"Fly", m_config.flyKey, m_config.flyEnabled},
            {"Jump", m_config.jumpKey, m_config.jumpEnabled},
            {"Clicker", m_config.autoclickerKey, m_config.autoclickerEnabled},
        };

        int active = 0;
        for (const BindRow& row : rows) {
            if (row.on) ++active;
        }

        const float rowHeight = 19.0f;
        const float listWidth = 176.0f;
        const float headerHeight = 22.0f;
        const float listHeight =
            headerHeight + rowHeight * static_cast<float>(active > 0 ? active : 1) + 8.0f;
        const ImVec2 listMin(margin, pillMax.y + 8.0f);
        const ImVec2 listMax(listMin.x + listWidth, listMin.y + listHeight);
        draw->AddRectFilled(listMin, listMax, ImGui::GetColorU32(kPanelBg), 7.0f);
        draw->AddRect(listMin, listMax, ImGui::GetColorU32(kBorder), 7.0f, 0, 1.0f);

        draw->AddText(ImVec2(listMin.x + 10.0f, listMin.y + 6.0f),
                      ImGui::GetColorU32(kTextFaint), "ACTIVE");
        float rowY = listMin.y + headerHeight;
        if (active == 0) {
            draw->AddText(ImVec2(listMin.x + 10.0f, rowY), ImGui::GetColorU32(kTextMuted),
                          "nothing enabled");
        }
        for (const BindRow& row : rows) {
            if (!row.on) continue;
            draw->AddText(ImVec2(listMin.x + 10.0f, rowY), ImGui::GetColorU32(kTextPrimary),
                          row.name);
            if (row.vk != 0) {
                const std::string key = KeyLabel(row.vk);
                const ImVec2 keySize = ImGui::CalcTextSize(key.c_str());
                const ImVec2 chipMax(listMax.x - 8.0f, rowY + rowHeight - 4.0f);
                const ImVec2 chipMin(chipMax.x - keySize.x - 10.0f, rowY - 1.0f);
                draw->AddRectFilled(chipMin, chipMax, IM_COL32(0x2A, 0x29, 0x30, 235), 4.0f);
                draw->AddRect(chipMin, chipMax, ImGui::GetColorU32(kBorderStrong), 4.0f, 0, 1.0f);
                draw->AddText(ImVec2(chipMin.x + 5.0f, chipMin.y + 1.0f),
                              ImGui::GetColorU32(kAccentBright), key.c_str());
            } else {
                const ImVec2 chipSize = ImGui::CalcTextSize("ON");
                const ImVec2 chipMax(listMax.x - 8.0f, rowY + rowHeight - 4.0f);
                const ImVec2 chipMin(chipMax.x - chipSize.x - 10.0f, rowY - 1.0f);
                draw->AddRectFilled(chipMin, chipMax, IM_COL32(0x44, 0x14, 0x41, 235), 4.0f);
                draw->AddText(ImVec2(chipMin.x + 5.0f, chipMin.y + 1.0f),
                              ImGui::GetColorU32(kAccentBright), "ON");
            }
            rowY += rowHeight;
        }
    }

    // ---- quick-launch dock, centred at the top ----
    // Only drawn while the menu is open; with it closed the overlay must stay clean over the game
    // and the menu is reopened with its keybind.
    if (!m_config.hudShowDock || !m_menuOpen) return;

    struct DockItem {
        const char* label;
        int tab;  // -1 toggles the menu, otherwise opens that rail tab
    };
    const DockItem items[] = {{"MENU", -1},   {"ESP", 3},      {"AIM", 4},     {"VISUALS", 5},
                              {"CHAR", 1},   {"WORLD", 2},    {"PLAYERS", 6}, {"STATUS", 7},
                              {"CONFIG", 8}};

    const float dockHeight = 30.0f;
    const float itemPad = 11.0f;
    float dockWidth = 8.0f;
    for (const DockItem& item : items) dockWidth += ImGui::CalcTextSize(item.label).x + itemPad * 2.0f;

    const float dockX = std::clamp((ImGui::GetIO().DisplaySize.x - dockWidth) * 0.5f,
                                   pillMax.x + 12.0f, FLT_MAX);
    const ImVec2 dockMin(dockX, margin);
    const ImVec2 dockMax(dockX + dockWidth, margin + dockHeight);
    m_dockMin = dockMin;
    m_dockMax = dockMax;

    draw->AddRectFilled(dockMin, dockMax, ImGui::GetColorU32(kPanelBg), 8.0f);
    draw->AddRect(dockMin, dockMax, ImGui::GetColorU32(kBorder), 8.0f, 0, 1.0f);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool clickAllowed =
        (m_menuOpen || m_dockHover) && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    float itemX = dockMin.x + 4.0f;
    for (const DockItem& item : items) {
        const ImVec2 labelSize = ImGui::CalcTextSize(item.label);
        const float itemWidth = labelSize.x + itemPad * 2.0f;
        const ImVec2 itemMin(itemX, dockMin.y + 3.0f);
        const ImVec2 itemMax(itemMin.x + itemWidth, dockMax.y - 3.0f);
        const bool hot = mouse.x >= itemMin.x && mouse.x <= itemMax.x && mouse.y >= itemMin.y &&
                         mouse.y <= itemMax.y;
        const bool active = item.tab >= 0 && m_menuOpen && m_tab == item.tab;

        if (active) {
            draw->AddRectFilled(itemMin, itemMax, ImGui::GetColorU32(kAccent), 5.0f);
        } else if (hot) {
            draw->AddRectFilled(itemMin, itemMax, IM_COL32(0x2C, 0x27, 0x31, 235), 5.0f);
        }
        draw->AddText(ImVec2(itemMin.x + itemPad,
                             itemMin.y + (itemMax.y - itemMin.y - textHeight) * 0.5f),
                      ImGui::GetColorU32(active ? ImVec4(1, 1, 1, 1) : (hot ? kTextBright : kTextSecondary)),
                      item.label);

        if (clickAllowed && hot) {
            if (item.tab < 0) {
                m_menuOpen = !m_menuOpen;
            } else {
                m_tab = item.tab;
                m_menuOpen = true;
            }
        }
        itemX += itemWidth;
    }
}

void App::DrawStatusPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();

    BeginPanel("##target_panel", "CLIENT");

    if (!target.processFound) {
        ImGui::TextColored(kWarn, "Waiting for %s", Narrow(target.processName).c_str());
        ImGui::TextDisabled("Set process=... in the ini if your client binary is named differently.");
        EndPanel();
        return;
    }

    Row("Process", kGood, Fmt("%s  (pid %lu)", Narrow(target.processName).c_str(),
                              static_cast<unsigned long>(target.pid)).c_str());

    if (game.buildKnown) {
        Row("Build", game.buildMatches ? kGood : kBad, game.buildId.c_str());
        if (!game.tableSource.empty()) Row("Table", game.buildMatches ? kGood : kWarn,
                                           game.tableSource.c_str());
    } else {
        Row("Build", kWarn, "unknown (install path has no version folder)");
    }

    if (target.memoryViaKernel) {
        Row("Transport", kGood, "kernel driver (no target handle)");
    } else if (target.handleGranted) {
        Row("Transport", kGood, "process handle");
    } else {
        Row("Transport", kBad,
            Fmt("none: %s (%lu)", Narrow(FormatWin32Error(target.openError)).c_str(),
                static_cast<unsigned long>(target.openError)).c_str());
    }
    if (target.kernelOpen) {
        Row("Driver", target.memoryViaKernel ? kGood : kWarn,
            Narrow(target.kernelError.empty() ? L"open" : target.kernelError).c_str());
    }

    if (target.CanWrite()) {
        Row("Write", kGood, target.memoryViaKernel ? "kernel writes" : "write access granted");
    } else {
        Row("Write", kBad,
            Fmt("denied: %s (%lu)", Narrow(FormatWin32Error(target.writeError)).c_str(),
                static_cast<unsigned long>(target.writeError)).c_str());
    }

    EndPanel();

    BeginPanel("##chain_panel", "GAME CHAIN");
    if (game.resolved) {
        const bool homeScreen = game.dataModelName == "LuaApp";
        Row("DataModel", homeScreen ? kWarn : kGood,
            Fmt("0x%llX  %s", static_cast<unsigned long long>(game.dataModel),
                game.dataModelName.empty() ? "?" : game.dataModelName.c_str()).c_str());
        if (homeScreen) {
            ImGui::TextWrapped("Roblox app Home screen (LuaApp DataModel). Join a game for the "
                               "character/camera chain to appear.");
        }

        // Reflection rows come from the engine's ClassDescriptor, not from the RVA table, so a
        // stale offset table shows up here as a class mismatch instead of silent bad writes.
        if (game.reflectionOk) {
            Row("Reflection", kGood,
                Fmt("Workspace class [%s]", game.workspaceClass.c_str()).c_str());
            if (!game.cameraClass.empty()) {
                const bool cameraOk = game.cameraClass == "Camera";
                Row("Camera class", cameraOk ? kGood : kWarn, game.cameraClass.c_str());
            }
        } else {
            Row("Reflection", kWarn, "class descriptor unreadable (offset table drift)");
        }
    } else {
        Row("Chain", kBad, game.failReason.c_str());
    }
    EndPanel();

    BeginPanel("##char_panel", "CHARACTER");
    if (game.humanoidValid) {
        Row("Humanoid", kGood,
            Fmt("0x%llX  walkspeed %.1f  health %.0f",
                static_cast<unsigned long long>(game.humanoid),
                game.walkSpeed, game.health).c_str());
        if (!game.subjectClass.empty()) {
            Row("Subject class", game.subjectIsHumanoid ? kGood : kWarn, game.subjectClass.c_str());
        }
    } else if (!game.subjectRejected.empty()) {
        Row("Humanoid", kWarn,
            Fmt("CameraSubject is [%s], not a Humanoid - writes blocked",
                game.subjectRejected.c_str()).c_str());
    } else if (game.resolved) {
        Row("Humanoid", kWarn, "no local character (menu or loading)");
    }
    EndPanel();

    if (!target.CanRead()) {
        ImGui::TextWrapped("The client denies a process handle and no kernel driver is answering; "
                           "memory features stay disabled.");
    } else if (!game.buildMatches && game.buildKnown) {
        ImGui::TextWrapped(
            "This client build does not match the offset table (%s). Writes stay gated until "
            "a table for this build is present.", RbxOffsets::kActiveBuild.c_str());
        ImGui::TextDisabled(
            "Run rbxdump.exe with the game open: it finds the offsets again, verifies them "
            "against the live client and writes offsets.live.ini next to this exe. Restart "
            "this overlay afterwards. Without that table, allow_other_build=1 forces the "
            "current values through unchecked and can write to the wrong fields.");
    }
}

void App::DrawEspPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canRead =
        target.CanRead() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    // Two columns: the settings on the left, a live preview of the current look on the right.
    const float totalWidth = ImGui::GetContentRegionAvail().x;
    const float previewWidth = std::clamp(totalWidth * 0.34f, 170.0f, 280.0f);
    const float leftWidth = std::max(totalWidth - previewWidth - 10.0f, 180.0f);
    ImGui::BeginChild("##esp_left", ImVec2(leftWidth, 0.0f), ImGuiChildFlags_None);

    BeginPanel("##esp_panel", "ESP");
    // The toggle latches on its own: reads are just idle until the handle/build chain resolves,
    // and forcing it back off made it look like the switch was broken.
    bool esp = m_config.espEnabled;
    if (VoltToggle("Enable ESP", &esp)) m_config.espEnabled = esp;
    if (m_config.espEnabled && !canRead) {
        ImGui::TextColored(kWarn,
                           "ESP armed: reads stay idle until the game chain resolves "
                           "(process handle + build).");
    }
    keys::Capture("Key", m_config.espKey, 96.0f);
    VoltToggle("Boxes", &m_config.espBoxes);
    VoltToggle("Names", &m_config.espNames);
    VoltToggle("Health bar", &m_config.espHealth);
    VoltToggle("Distance", &m_config.espDistance);
    VoltToggle("Skeleton", &m_config.espSkeleton);
    VoltToggle("Team check", &m_config.espTeamCheck);
    VoltToggle("Tracers", &m_config.espTracers);
    VoltToggle("Box fill", &m_config.espBoxFill);
    VoltToggle("Head dot", &m_config.espHeadDot);
    VoltToggle("Health text", &m_config.espHealthText);
    VoltToggle("Team colours", &m_config.espTeamColors);
    VoltToggle("Offscreen arrows", &m_config.espOffscreenArrows);
    VoltSliderFloat("Max distance", &m_config.espMaxDistance, 20.0f, 3000.0f, "%.0f studs");
    EndPanel();

    BeginPanel("##esp_style_panel", "BOX STYLE");
    int style = m_config.espBoxStyle;
    bool brackets = style == 1;
    if (VoltToggle("Corner brackets", &brackets)) m_config.espBoxStyle = brackets ? 1 : 0;
    VoltSliderFloat("Fill opacity", &m_config.espFillOpacity, 0.0f, 1.0f, "%.2f");
    EndPanel();

    BeginPanel("##radar_panel", "RADAR");
    VoltToggle("Enable radar", &m_config.radarEnabled);
    VoltSliderFloat("Range", &m_config.radarRange, 50.0f, 2000.0f, "%.0f studs");
    VoltSliderFloat("Size", &m_config.radarSize, 100.0f, 400.0f, "%.0f px");
    VoltToggle("Rotate with camera", &m_config.radarRotate);
    EndPanel();

    BeginPanel("##esp_colors_panel", "COLOURS");
    ColorRow("Box", &m_config.espColorBox);
    ColorRow("Skeleton", &m_config.espColorSkeleton);
    ColorRow("Name", &m_config.espColorName);
    ColorRow("Health", &m_config.espColorHealth);
    ColorRow("Tracer", &m_config.espColorTracer);
    ColorRow("Box fill", &m_config.espColorFill);
    ColorRow("Chams", &m_config.espColorChams);
    if (m_config.espTeamColors) {
        ImGui::TextDisabled("Team colours override these while enabled.");
    }
    EndPanel();

    BeginPanel("##vis_panel", "VISIBILITY");
    VoltToggle("Line-of-sight check", &m_config.espVisCheck);
    if (m_config.espVisCheck) {
        ColorRow("Visible", &m_config.espColorVisible);
        ColorRow("Behind wall", &m_config.espColorHidden);
        const bool ready = game.occludersReady;
        Row("Occluders", ready ? kGood : kWarn,
            ready ? Fmt("%d parts cached", game.occluderCount).c_str()
                  : (game.occluderScanRunning ? "building" : game.occluderNote.c_str()));
        ImGui::TextDisabled("Ray test from the camera to head/centre/feet against the cached");
        ImGui::TextDisabled("world parts. Rebuilt every 4 s; glass is ignored.");
    }
    EndPanel();

    BeginPanel("##chams_panel", "CHAMS");
    VoltToggle("Enable chams", &m_config.espChams);
    VoltSliderFloat("Opacity", &m_config.espChamsOpacity, 0.0f, 1.0f, "%.2f");
    {
        static const char* const kChamsStyles[] = {"solid fill", "fill + rim"};
        int style = std::clamp(m_config.espChamsStyle, 0, 1);
        if (ImGui::BeginCombo("##chams_style", kChamsStyles[style])) {
            for (int index = 0; index < 2; ++index) {
                if (ImGui::Selectable(kChamsStyles[index], index == style)) {
                    m_config.espChamsStyle = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("style");
    }
    ImGui::TextDisabled("External: a body-sized fill through walls, not a depth-tested surface.");
    EndPanel();

    BeginPanel("##esp_scan_panel", "WORLD SCAN");
    if (!game.resolved) {
        Row("Scan", kWarn, "waiting for the game chain");
    } else {
        Row("Renderer", game.viewUsable ? kGood : kBad,
            game.viewUsable ? "view matrix readable" : "view matrix unreadable");
        Row("Primitives", game.primitiveCount > 0 ? kGood : kWarn,
            Fmt("%d in the world", game.primitiveCount).c_str());
        Row("Models", kGood, Fmt("%d with 4+ parts", game.candidateModels).c_str());
        Row("Characters", game.characterCount > 0 ? kGood : kWarn,
            Fmt("%d tracked", game.characterCount).c_str());
        Row("State", game.scanRunning ? kWarn : kGood,
            game.entityNote.empty() ? "-" : game.entityNote.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("Characters are found by grouping the world part list by parent model "
                           "and keeping the models that own a Humanoid.");
        ImGui::PopStyleColor();
    }
    EndPanel();

    ImGui::EndChild();  // ##esp_left
    ImGui::SameLine(0.0f, 10.0f);

    ImGui::BeginChild("##esp_preview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::TextColored(kTextSecondary, "PREVIEW");
    ImGui::Separator();
    ImGui::Spacing();
    {
        const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        const ImVec2 canvasSize = ImGui::GetContentRegionAvail();
        if (canvasSize.x > 2.0f && canvasSize.y > 2.0f) {
            ImGui::InvisibleButton("##esp_preview_canvas", canvasSize);
            DrawEspPreview(ImGui::GetWindowDrawList(), canvasPos.x, canvasPos.y, canvasSize.x,
                           canvasSize.y, m_config);
        }
        ImGui::SetCursorScreenPos(ImVec2(canvasPos.x, canvasPos.y + canvasSize.y - 16.0f));
        ImGui::TextDisabled("style preview");
    }
    ImGui::EndChild();
}

void App::DrawAimbotPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canRead =
        target.CanRead() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    BeginPanel("##aim_panel", "AIMBOT");
    // Same latching rule as ESP: enabling is a user intent, the chain gate only explains why
    // nothing moves yet.
    bool aim = m_config.aimEnabled;
    if (VoltToggle("Enable aimbot", &aim)) m_config.aimEnabled = aim;
    if (m_config.aimEnabled && !canRead) {
        ImGui::TextColored(kWarn,
                           "Aimbot armed: moves stay idle until the game chain resolves "
                           "(process handle + build).");
    }
    {
        static const char* const kAimModes[] = {"mouse cursor", "camera (memory)", "silent aim"};
        int mode = std::clamp(m_config.aimMode, 0, 2);
        if (ImGui::BeginCombo("##aim_mode", kAimModes[mode])) {
            for (int index = 0; index < 3; ++index) {
                if (ImGui::Selectable(kAimModes[index], index == mode)) {
                    m_config.aimMode = index;
                    mode = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("mode");
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    if (m_config.aimMode == 1) {
        ImGui::TextWrapped("Camera mode writes the Camera CFrame in process memory: the view turns "
                           "without moving the cursor. It sets CameraType to Scriptable and clears "
                           "CameraSubject while held, and writes all three back on release.");
    } else if (m_config.aimMode == 2) {
        ImGui::TextWrapped("Silent aim redirects the shot itself: the crosshair and the camera stay "
                           "exactly where you put them. Fire with the left mouse button - no aim key "
                           "is held. The default method pins MouseService.MousePosition, which is "
                           "the point the client turns into Mouse.Hit for a tool's shot.");
    }
    ImGui::PopStyleColor();
    // Silent-aim only: the chance is rolled once per click, not per target, so a percentage means
    // "this share of my shots gets aimed" and the mouse/camera modes are never affected.
    if (m_config.aimMode == 2) {
        // Method names as the reference client lists them. Rows 0-2 are wired to real write paths;
        // the fourth is selectable but reports that its target is not resolved on this build.
        static const char* const kSilentMethods[kSilentMethodCount] = {
            "Legacy", "Experimental", "Redirection", "Forced Magic-Bullet"};
        int method = std::clamp(m_config.silentMethod, 0, static_cast<int>(kSilentMethodCount) - 1);
        if (ImGui::BeginCombo("##silent_method", kSilentMethods[method])) {
            for (int index = 0; index < kSilentMethodCount; ++index) {
                if (ImGui::Selectable(kSilentMethods[index], index == method)) {
                    m_config.silentMethod = index;
                    method = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("method");
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        switch (method) {
            case kSilentLegacy:
                ImGui::TextWrapped("Legacy writes MouseService.MousePosition at the dumped offset "
                                   "only. If that field does not hold the cursor on this build it "
                                   "refuses rather than scanning.");
                break;
            case kSilentExperimental:
                ImGui::TextWrapped("Experimental pins the same field but locates it at runtime "
                                   "(dumped offset, then a scan for the pair that holds the "
                                   "cursor). This is the method to use when Legacy refuses.");
                break;
            case kSilentRedirection:
                ImGui::TextWrapped("Redirection writes the camera CFrame for 12 ms around the "
                                   "click. The shot is redirected, the view visibly turns, and "
                                   "MouseService is not needed.");
                break;
            default:
                ImGui::TextWrapped("Forced Magic-Bullet pins Camera+0x284, the packed pair the "
                                   "client builds the shot ray from (2 x viewport minus the "
                                   "target). Your view and cursor never move and MouseService is "
                                   "not needed. This is the method the published externals use "
                                   "and the only one verified on this build.");
                break;
        }
        ImGui::PopStyleColor();

        float chance = static_cast<float>(m_config.aimHitChance);
        if (VoltSliderFloat("Silent hit chance", &chance, 1.0f, 100.0f, "%.0f %%")) {
            m_config.aimHitChance = static_cast<int>(std::lround(std::clamp(chance, 1.0f, 100.0f)));
        }
        VoltToggle("Only while aiming (hold the aim key)", &m_config.silentRequireKey);
        Row("Silent windows", kGood, Fmt("%lu applied", m_aimbot.SilentWindows()).c_str());
        Row("Silent state", kGood, m_aimbot.SilentNote());
        if ((m_config.silentMethod == kSilentLegacy ||
             m_config.silentMethod == kSilentExperimental) &&
            m_game.MouseServiceAddress() == 0) {
            ImGui::TextColored(kWarn,
                               "MouseService is not resolved on this client yet; both mouse-position "
                               "methods write nothing until it is. Redirection and Forced Magic-Bullet "
                               "do not need it.");
        }
    }
    VoltToggle("FOV circle", &m_config.aimFovCircle);
    keys::Capture("Hold", m_config.aimKey, 96.0f);
    VoltToggle("Instant (no smoothing)", &m_config.aimInstant);
    if (m_config.aimMode == 0) {
        VoltToggle("Edge relayout (mouse)", &m_config.aimEdgeRelayout);
    }
    VoltSliderFloat("FOV radius", &m_config.aimFov, 20.0f, 1000.0f, "%.0f px");
    ImGui::BeginDisabled(m_config.aimInstant);
    VoltSliderFloat("Smoothing", &m_config.aimSmooth, 1.0f, 20.0f, "%.1f");
    ImGui::EndDisabled();
    VoltSliderFloat("Max distance", &m_config.aimMaxDistance, 20.0f, 3000.0f, "%.0f studs");

    int part = m_config.aimTargetPart;
    if (ImGui::BeginCombo("##aim_part", kAimParts[part])) {
        for (int index = 0; index < static_cast<int>(std::size(kAimParts)); ++index) {
            if (ImGui::Selectable(kAimParts[index], index == part)) m_config.aimTargetPart = index;
        }
        ImGui::EndCombo();
    }
    int ease = m_config.aimEaseStyle;
    if (ImGui::BeginCombo("##aim_ease", Aimbot::EaseName(ease))) {
        for (int index = 0; index <= 10; ++index) {
            if (ImGui::Selectable(Aimbot::EaseName(index), index == ease)) m_config.aimEaseStyle = index;
        }
        ImGui::EndCombo();
    }
    VoltSliderFloat("Prediction", &m_config.aimPrediction, 0.0f, 150.0f, "%.0f %%");
    VoltSliderFloat("Humanize", &m_config.aimHumanize, 0.0f, 20.0f, "%.1f px");
    VoltToggle("Sticky target", &m_config.aimSticky);
    VoltToggle("Ignore teammates", &m_config.aimTeamCheck);
    VoltToggle("Health filter", &m_config.aimHealthCheck);
    if (m_config.aimHealthCheck) {
        VoltSliderFloat("Minimum health", &m_config.aimMinHealth, 0.0f, 100.0f, "%.0f");
    }
    EndPanel();

    BeginPanel("##trigger_panel", "TRIGGERBOT");
    bool trigger = m_config.triggerEnabled;
    if (VoltToggle("Enable triggerbot", &trigger)) m_config.triggerEnabled = trigger;
    keys::Capture("Hold", m_config.triggerKey, 96.0f);
    Row("Status", kGood, m_trigger.StateName());
    VoltSliderFloat("Radius", &m_config.triggerFovPx, 1.0f, 60.0f, "%.0f px");
    {
        float delay = static_cast<float>(m_config.triggerDelayMs);
        if (VoltSliderFloat("Delay", &delay, 0.0f, 500.0f, "%.0f ms")) {
            m_config.triggerDelayMs = static_cast<int>(std::lround(delay));
        }
        float cooldown = static_cast<float>(m_config.triggerCooldownMs);
        if (VoltSliderFloat("Cooldown", &cooldown, 0.0f, 1000.0f, "%.0f ms")) {
            m_config.triggerCooldownMs = static_cast<int>(std::lround(cooldown));
        }
    }
    VoltSliderFloat("Range", &m_config.triggerRange, 10.0f, 3000.0f, "%.0f studs");
    VoltToggle("Ignore teammates", &m_config.triggerTeamCheck);
    VoltToggle("Skip knocked (PlatformStand)", &m_config.triggerKnockCheck);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Fires one left-click pair when a body part sits inside the radius. It clicks "
                       "whatever is under the cursor, including UI, so keep the hold key away from "
                       "your fire button.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##humanizer_panel", "HUMANIZER (MOUSE MODE)");
    VoltToggle("Enable humanizer", &m_config.aimHumanizer);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Shapes the whole cursor path instead of jittering one step. Ignored while "
                       "Instant is on and in camera/silent mode, which do not move the cursor.");
    ImGui::PopStyleColor();
    if (m_config.aimHumanizer) {
        int style = std::clamp(m_config.aimHmnStyle, 0, 3);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Style");
        const float comboWidth = 190.0f;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - comboWidth + ImGui::GetCursorPosX());
        ImGui::SetNextItemWidth(comboWidth);
        if (ImGui::BeginCombo("##hmn_style", Humanizer::StyleName(style))) {
            for (int index = 0; index <= 3; ++index) {
                if (ImGui::Selectable(Humanizer::StyleName(index), index == style)) {
                    m_config.aimHmnStyle = index;
                    style = index;
                }
            }
            ImGui::EndCombo();
        }
        VoltSliderFloat("Curve", &m_config.aimHmnCurve, 0.0f, 1.0f, "%.2f");
        VoltSliderFloat("Tremor", &m_config.aimHmnTremor, 0.0f, 12.0f, "%.1f px");
        if (style == 3) VoltSliderFloat("Overshoot", &m_config.aimHmnOvershoot, 0.0f, 80.0f, "%.0f px");
        VoltSliderFloat("Reaction", &m_config.aimHmnReaction, 0.0f, 500.0f, "%.0f ms");
        VoltSliderFloat("Variance", &m_config.aimHmnVariance, 0.0f, 1.0f, "%.2f");
        VoltSliderFloat("Max speed", &m_config.aimHmnMaxSpeed, 100.0f, 8000.0f, "%.0f px/s");
        VoltSliderFloat("Duration scale", &m_config.aimHmnDuration, 0.25f, 3.0f, "%.2fx");

        // Path preview. Preview() plans the same pull the aimbot would send for a 420 px jump,
        // with the live settings, without touching the cursor. Redrawn only when a setting
        // changes, because planning is 720 simulation steps.
        Humanizer::Settings settings;
        settings.enabled = true;
        settings.style = style;
        settings.curve = std::clamp(m_config.aimHmnCurve, 0.0f, 1.0f);
        settings.tremor = std::clamp(m_config.aimHmnTremor, 0.0f, 12.0f);
        settings.overshoot = std::clamp(m_config.aimHmnOvershoot, 0.0f, 80.0f);
        settings.reactionMs = std::clamp(m_config.aimHmnReaction, 0.0f, 500.0f);
        settings.variance = std::clamp(m_config.aimHmnVariance, 0.0f, 1.0f);
        settings.maxSpeed = std::clamp(m_config.aimHmnMaxSpeed, 100.0f, 8000.0f);
        settings.durationScale = std::clamp(m_config.aimHmnDuration, 0.25f, 3.0f);

        static std::vector<Humanizer::PathPoint> previewPath;
        static Humanizer::Settings previewKey{};
        static bool previewValid = false;
        const bool same = previewValid && previewKey.style == settings.style &&
                          previewKey.curve == settings.curve && previewKey.tremor == settings.tremor &&
                          previewKey.overshoot == settings.overshoot &&
                          previewKey.reactionMs == settings.reactionMs &&
                          previewKey.variance == settings.variance &&
                          previewKey.maxSpeed == settings.maxSpeed &&
                          previewKey.durationScale == settings.durationScale;
        if (!same) {
            previewPath = Humanizer::Preview(settings, 420.0f);
            previewKey = settings;
            previewValid = true;
        }

        const float canvasWidth = ImGui::GetContentRegionAvail().x;
        const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        const ImVec2 canvasEnd(canvasPos.x + canvasWidth, canvasPos.y + 84.0f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(canvasPos, canvasEnd, IM_COL32(0x16, 0x15, 0x1B, 255), 4.0f);
        draw->AddRect(canvasPos, canvasEnd, ImGui::GetColorU32(kBorder), 4.0f);
        if (!previewPath.empty()) {
            const float scale = (canvasWidth - 24.0f) / 420.0f;  // px of pull per canvas px
            const float originX = canvasPos.x + 12.0f;
            const float originY = (canvasPos.y + canvasEnd.y) * 0.5f;
            ImVec2 previous(originX, originY);
            for (const Humanizer::PathPoint& point : previewPath) {
                const ImVec2 current(originX + point.x * scale,
                                     std::clamp(originY + point.y * scale, canvasPos.y + 3.0f,
                                                canvasEnd.y - 3.0f));
                draw->AddLine(previous, current, ImGui::GetColorU32(kAccent), 1.2f);
                previous = current;
            }
            draw->AddCircleFilled(ImVec2(originX, originY), 2.5f, ImGui::GetColorU32(kTextBright));
            const ImVec2 goal(originX + 420.0f * scale, originY);
            draw->AddCircle(goal, 4.0f, ImGui::GetColorU32(kAccentBright), 12, 1.4f);
            draw->AddCircleFilled(goal, 1.2f, ImGui::GetColorU32(kAccentBright));
        }
        ImGui::Dummy(ImVec2(canvasWidth, 84.0f));

        const Humanizer::Stats stats = m_aimbot.PathPlanner().LastStats();
        if (stats.available) {
            Row("Response", kGood, Fmt("%.0f ms", stats.responseMs).c_str());
            Row("Accuracy", kGood,
                Fmt("%.1f px avg, %.0f %% on target", stats.avgErrorPx, stats.onTargetPct).c_str());
        } else {
            ImGui::TextDisabled("Response and accuracy appear after the first pull in game.");
        }
    }
    EndPanel();

    BeginPanel("##aimtest_panel", "QUICK AIM TEST");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Click the dots. These numbers are your hand, not a preset: reaction, settle "
                       "time, peak speed, sideways curve, tremor and overshoot are measured here "
                       "and copied into the humanizer with one button.");
    ImGui::PopStyleColor();

    const float testWidth = std::max(ImGui::GetContentRegionAvail().x, 120.0f);
    constexpr float kTestHeight = 190.0f;
    if (m_aimTest.Running()) {
        if (ImGui::Button("Cancel test", ImVec2(120.0f, 0.0f))) m_aimTest.Cancel();
    } else {
        if (ImGui::Button("Start test (12 targets)", ImVec2(180.0f, 0.0f))) {
            m_aimTest.Begin(testWidth, kTestHeight, ImGui::GetTime());
        }
    }

    const ImVec2 testPos = ImGui::GetCursorScreenPos();
    const ImVec2 testEnd(testPos.x + testWidth, testPos.y + kTestHeight);
    ImGui::InvisibleButton("##aimtest_canvas", ImVec2(testWidth, kTestHeight));
    const bool testHovered = ImGui::IsItemHovered();
    const ImVec2 testMouse = ImGui::GetIO().MousePos;
    const bool testClicked = testHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    ImDrawList* testDraw = ImGui::GetWindowDrawList();
    testDraw->AddRectFilled(testPos, testEnd, IM_COL32(0x16, 0x15, 0x1B, 255), 4.0f);
    testDraw->AddRect(testPos, testEnd, ImGui::GetColorU32(kBorder), 4.0f);

    if (m_aimTest.Running()) {
        m_aimTest.Tick(ImGui::GetTime(), testMouse.x - testPos.x, testMouse.y - testPos.y,
                       testClicked);

        const float progress = static_cast<float>(m_aimTest.TrialsDone()) /
                               static_cast<float>(AimTest::kTrials);
        testDraw->AddRectFilled(ImVec2(testPos.x, testEnd.y - 3.0f),
                                ImVec2(testPos.x + testWidth * progress, testEnd.y),
                                ImGui::GetColorU32(kAccent), 0.0f);

        const std::vector<AimTest::Sample>& samples = m_aimTest.Samples();
        for (std::size_t index = 1; index < samples.size(); ++index) {
            testDraw->AddLine(
                ImVec2(testPos.x + samples[index - 1].x, testPos.y + samples[index - 1].y),
                ImVec2(testPos.x + samples[index].x, testPos.y + samples[index].y),
                ImGui::GetColorU32(kTextMuted), 1.2f);
        }
        const ImVec2 dot(testPos.x + m_aimTest.TargetX(), testPos.y + m_aimTest.TargetY());
        testDraw->AddCircleFilled(dot, AimTest::kTargetRadius, ImGui::GetColorU32(kAccent));
        testDraw->AddCircle(dot, AimTest::kTargetRadius + 3.0f, ImGui::GetColorU32(kAccentBright),
                            24, 1.4f);
        testDraw->AddCircle(dot, AimTest::kSettleRadius, ImGui::GetColorU32(kTextBright), 20, 1.0f);
    } else {
        const char* caption = m_aimTest.LastProfile().valid
                                  ? "Run finished. The numbers below are medians over 12 pulls."
                                  : "Start a run to measure your own aim.";
        const ImVec2 captionSize = ImGui::CalcTextSize(caption);
        testDraw->AddText(ImVec2(testPos.x + (testWidth - captionSize.x) * 0.5f,
                                 testPos.y + (kTestHeight - captionSize.y) * 0.5f),
                          ImGui::GetColorU32(kTextMuted), caption);
    }

    Row("Progress", kGood,
        Fmt("%d / %d targets, %d landed", m_aimTest.TrialsDone(), AimTest::kTrials, m_aimTest.Hits())
            .c_str());

    const AimTest::Profile profile = m_aimTest.LastProfile();
    if (profile.valid) {
        Row("Accuracy", kGood,
            Fmt("%.0f %% (%d of %d)", profile.accuracy, profile.hits, profile.trials).c_str());
        Row("Reaction", kGood, Fmt("%.0f ms", profile.reactionMs).c_str());
        Row("Settle", kGood, Fmt("%.0f ms", profile.settleMs).c_str());
        Row("Peak speed", kGood, Fmt("%.0f px/s", profile.peakSpeed).c_str());
        Row("Curve", kGood, Fmt("%.2f of the pull", profile.curve).c_str());
        Row("Tremor", kGood, Fmt("%.1f px", profile.tremor).c_str());
        Row("Overshoot", kGood, Fmt("%.1f px", profile.overshootPx).c_str());
        Row("Consistency", kGood, Fmt("%.2f spread", profile.variance).c_str());

        if (ImGui::Button("Apply to humanizer", ImVec2(180.0f, 0.0f))) {
            const float travel = std::max(profile.travelPx, 1.0f);
            const float expected = Humanizer::FittsDurationMs(travel);
            // Settle time is measured from the dot appearing, so the reaction delay is not part of
            // the movement the duration scale is meant to reproduce.
            const float movementMs = std::max(profile.settleMs - profile.reactionMs, 40.0f);
            m_config.aimHmnStyle =
                profile.overshootPx >= 3.0f ? 3 : (profile.settleMs > 380.0f ? 2 : 1);
            m_config.aimHmnReaction = std::clamp(profile.reactionMs, 0.0f, 500.0f);
            // The humanizer's curve is a control-point offset at half the pull, so a measured max
            // sideways excursion of x % of the pull needs twice that fraction.
            m_config.aimHmnCurve = std::clamp(profile.curve * 2.0f, 0.0f, 1.0f);
            m_config.aimHmnTremor = std::clamp(profile.tremor, 0.0f, 12.0f);
            m_config.aimHmnOvershoot = std::clamp(profile.overshootPx, 0.0f, 80.0f);
            m_config.aimHmnVariance = std::clamp(profile.variance, 0.0f, 1.0f);
            m_config.aimHmnMaxSpeed = std::clamp(profile.peakSpeed, 100.0f, 8000.0f);
            m_config.aimHmnDuration =
                expected > 1.0f ? std::clamp(movementMs / expected, 0.25f, 3.0f) : 1.0f;
            m_config.aimHumanizer = true;
            m_toast = "Humanizer matched to your aim test.";
        }
        ImGui::SameLine();
        ImGui::TextDisabled("style %s, %.2fx duration", Humanizer::StyleName(m_config.aimHmnStyle),
                            m_config.aimHmnDuration);
    } else if (!m_aimTest.Running()) {
        ImGui::TextDisabled("No test run yet.");
    }
    EndPanel();

    BeginPanel("##aim_state_panel", "STATE");
    Row("Status", kGood, AimStateName());
    Row("Targets", kGood, Fmt("%d in range", game.characterCount).c_str());
    if (!game.viewUsable) {
        ImGui::TextColored(kWarn, "No projection: the aimbot cannot compute a target point.");
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Mouse mode sends relative mouse input; camera mode writes the Camera CFrame. "
                       "Both only run while the game window is foreground and the hold key is down, "
                       "and nothing is left held or detached on exit.");
    ImGui::PopStyleColor();
    EndPanel();
}

namespace {

// Native open dialog for the figure image, owned by the overlay window so it comes up in front of
// the game. Returns an empty string when the user cancels. The figure loader decodes PNG, JPEG and
// BMP through WIC, so the filter lists all three.
std::wstring BrowseForFigure(HWND owner) {
    wchar_t file[MAX_PATH * 4]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"Images (*.png;*.jpg;*.bmp)\0*.png;*.jpg;*.bmp\0All files\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = static_cast<DWORD>(std::size(file));
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog) == FALSE) return std::wstring();
    return std::wstring(file);
}

}  // namespace

// Engraved seal from assets, decoded once as a white-on-transparent stamp and tinted by the
// caller. Returns 0 when the asset is missing or the device is not ready yet.
ImTextureID App::SealTexture() {
    ID3D11Device* device = m_overlay.Device();
    if (device == nullptr) return 0;
    const std::wstring path = Figure::SealPath();
    if (path.empty()) return 0;
    m_seal.EnsureLoadedInk(device, path);
    return m_seal.Texture();
}

void App::DrawFigure(ImDrawList* draw, float width, float height) {
    if (draw == nullptr || width <= 1.0f || height <= 1.0f) return;
    ID3D11Device* device = m_overlay.Device();
    if (device == nullptr) return;
    m_figure.EnsureLoaded(device, m_config.figurePath, m_config.figureKeyWhite);
    const ImTextureID texture = m_figure.Texture();
    if (texture == 0) return;

    const float imageWidth = static_cast<float>(std::max(m_figure.Width(), 1));
    const float imageHeight = static_cast<float>(std::max(m_figure.Height(), 1));
    const float aspect = imageWidth / imageHeight;

    // Height is a fraction of the client, clamped so a tall client still fits it on screen.
    float figureHeight = std::clamp(m_config.figureHeight, 0.05f, 1.0f) * height;
    figureHeight = std::min(figureHeight, height - 2.0f);
    float figureWidth = figureHeight * aspect;
    if (figureWidth > width) {
        figureWidth = width;
        figureHeight = figureWidth / aspect;
    }

    // Anchored to the bottom-right corner: the sprite is cut at the image's own bottom edge, which
    // is where the reference figure is cut by the screen, so the cut is never visible.
    const float right = width - std::max(8.0f, width * 0.006f) + m_config.figureOffsetX;
    const float bottom = height + m_config.figureOffsetY;
    const ImVec2 min(right - figureWidth, bottom - figureHeight);
    const ImVec2 max(right, bottom);
    ImVec2 uv0(0.0f, 0.0f);
    ImVec2 uv1(1.0f, 1.0f);
    if (m_config.figureFlip) std::swap(uv0.x, uv1.x);

    const float alpha = std::clamp(m_config.figureOpacity, 0.0f, 1.0f);
    if (alpha <= 0.0f) return;

    // Soft shadow: the same texture a few times, tinted black, so the figure reads on a bright map
    // without a box behind her. It only darkens where the sprite already has alpha.
    if (m_config.figureShadow) {
        const float step = std::max(1.0f, figureHeight * 0.012f);
        const int shadowAlpha = static_cast<int>(alpha * 46.0f);
        for (int index = 1; index <= 3; ++index) {
            const float offset = step * static_cast<float>(index);
            draw->AddImage(texture, ImVec2(min.x + offset, min.y + offset * 0.5f),
                           ImVec2(max.x + offset, max.y + offset * 0.5f), uv0, uv1,
                           IM_COL32(0, 0, 0, shadowAlpha / index));
        }
    }

    draw->AddImage(texture, min, max, uv0, uv1,
                   IM_COL32(255, 255, 255, static_cast<int>(alpha * 255.0f)));
}

void App::DrawVisualsPanel() {
    BeginPanel("##figure_panel", "CHARACTER FIGURE");
    VoltToggle("Character figure", &m_config.figureEnabled);
    if (m_config.figureEnabled) {
        VoltToggle("Menu only", &m_config.figureMenuOnly);
        {
            float percent = m_config.figureHeight * 100.0f;
            if (VoltSliderFloat("Height", &percent, 5.0f, 90.0f, "%.0f%%")) {
                m_config.figureHeight = std::clamp(percent / 100.0f, 0.05f, 0.90f);
            }
        }
        VoltSliderFloat("Opacity", &m_config.figureOpacity, 0.1f, 1.0f, "%.2f");
        VoltSliderFloat("Offset X", &m_config.figureOffsetX, -600.0f, 600.0f, "%.0f px");
        VoltSliderFloat("Offset Y", &m_config.figureOffsetY, -600.0f, 300.0f, "%.0f px");
        VoltToggle("Mirror", &m_config.figureFlip);
        VoltToggle("Drop shadow", &m_config.figureShadow);
        VoltToggle("Cut white background", &m_config.figureKeyWhite);
        // Figure set shipped next to the exe: every PNG in assets\figures plus the default in
        // assets. Clicking one makes it the standard; the choice is saved as figure_path.
        {
            std::error_code ec;
            const std::filesystem::path exeDir =
                std::filesystem::path(Figure::DefaultPath()).parent_path().parent_path();
            std::vector<std::filesystem::path> found;
            const std::filesystem::path folder = exeDir / "assets" / "figures";
            for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == L".png") {
                    found.push_back(entry.path());
                }
            }
            std::sort(found.begin(), found.end());
            if (!found.empty()) {
                ImGui::TextDisabled("Figures");
                int index = 0;
                for (const auto& path : found) {
                    if (index > 0 && (index % 3) != 0) ImGui::SameLine();
                    const std::wstring stem = path.stem().wstring();
                    ImGui::PushID(index);
                    if (ImGui::SmallButton(Narrow(stem).c_str())) {
                        m_config.figurePath = path.wstring();
                        const bool ok = m_figure.Reload(m_overlay.Device(), m_config.figurePath,
                                                       m_config.figureKeyWhite);
                        m_toast = ok ? "Figure set to " + Narrow(stem)
                                     : "Figure load failed: " + m_figure.Error();
                    }
                    ImGui::PopID();
                    ++index;
                }
            }
        }
        if (ImGui::Button("Browse image")) {
            const std::wstring picked = BrowseForFigure(m_overlay.Window());
            if (!picked.empty()) {
                m_config.figurePath = picked;
                const bool ok = m_figure.Reload(m_overlay.Device(), picked, m_config.figureKeyWhite);
                m_toast = ok ? "Figure loaded" : "Figure load failed: " + m_figure.Error();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload")) {
            m_figure.Reload(m_overlay.Device(), m_config.figurePath, m_config.figureKeyWhite);
            m_toast = m_figure.Texture() != 0 ? "Figure reloaded" : "Figure load failed: " + m_figure.Error();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset position")) {
            m_config.figureOffsetX = 0.0f;
            m_config.figureOffsetY = 0.0f;
            m_config.figureHeight = 0.30f;
        }
        const std::wstring shown = m_figure.Texture() != 0
                                       ? std::filesystem::path(m_figure.Path()).filename().wstring()
                                       : std::wstring();
        if (m_figure.Texture() != 0) {
            Row("Image", kGood, Narrow(shown).c_str());
        } else {
            Row("Image", kBad,
                m_figure.Error().empty() ? "not loaded" : m_figure.Error().c_str());
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Backgroundless PNG/JPEG/BMP anchored to the bottom-right of the game "
                       "window, over the game and under the menu. \"Cut white background\" makes "
                       "border-connected white transparent, for artwork that ships on white.");
    ImGui::PopStyleColor();
    EndPanel();
    BeginPanel("##feedback_panel", "FEEDBACK");
    VoltToggle("Hit marker", &m_config.hitmarkerEnabled);
    VoltSliderFloat("Marker scale", &m_config.hitmarkerScale, 0.25f, 4.0f, "%.2fx");
    VoltToggle("Notifications", &m_config.notificationsEnabled);
    VoltSliderFloat("Toast duration", &m_config.notificationsDuration, 0.5f, 10.0f, "%.1f s");
    VoltToggle("Hit sound", &m_config.hitsoundEnabled);
    VoltSliderFloat("Hit volume", &m_config.hitsoundVolume, 0.0f, 1.0f, "%.2f");
    VoltToggle("Kill sound", &m_config.killsoundEnabled);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Empty paths play a built-in click. Set hitsound_path / killsound_path in the "
                       "ini to use a WAV file; the device volume is raised only while that file plays.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##overlay_dressing_panel", "OVERLAY DRESSING");
    VoltToggle("Watermark", &m_config.watermarkEnabled);
    VoltToggle("Performance panel", &m_config.performanceOverlay);
    VoltToggle("Custom crosshair", &m_config.crosshairEnabled);
    if (m_config.crosshairEnabled) {
        VoltSliderFloat("Crosshair gap", &m_config.crosshairGap, 0.0f, 30.0f, "%.0f px");
        VoltSliderFloat("Crosshair size", &m_config.crosshairSize, 1.0f, 40.0f, "%.0f px");
    }
    EndPanel();

    BeginPanel("##clicker_panel", "AUTOCLICKER");
    VoltToggle("Enable autoclicker", &m_config.autoclickerEnabled);
    keys::Capture("Key", m_config.autoclickerKey, 96.0f);
    {
        float cps = static_cast<float>(m_config.autoclickerCps);
        if (VoltSliderFloat("Clicks per second", &cps, 1.0f, 25.0f, "%.0f")) {
            m_config.autoclickerCps = static_cast<int>(std::lround(cps));
        }
    }
    Row("Sent", kGood, Fmt("%d clicks", m_clicker.ClicksSent()).c_str());
    ImGui::TextDisabled("Only while the Roblox window is foreground. Never leaves the button down.");
    EndPanel();

    BeginPanel("##waypoint_panel", "WAYPOINTS");
    bool changed = false;
    m_waypoints.DrawList(m_game, changed);
    if (changed) m_waypoints.Save();
    EndPanel();
}

void App::DrawPlayersPanel() {
    BeginPanel("##players_panel", "PLAYERS");
    m_players.DrawContent(m_game, m_friends);
    EndPanel();
}

void App::DrawSettingsPanel() {
    BeginPanel("##overlay_panel", "OVERLAY");

    int current = 0;
    for (int index = 0; index < static_cast<int>(std::size(kMenuKeys)); ++index) {
        if (kMenuKeys[index].vk == m_config.menuKey) current = index;
    }

    const float comboWidth = 170.0f;
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Menu key");
    ImGui::SameLine(rowWidth - comboWidth);
    ImGui::SetNextItemWidth(comboWidth);
    if (ImGui::BeginCombo("##menu_key", kMenuKeys[current].name)) {
        for (int index = 0; index < static_cast<int>(std::size(kMenuKeys)); ++index) {
            const bool selected = index == current;
            if (ImGui::Selectable(kMenuKeys[index].name, selected)) {
                m_config.menuKey = kMenuKeys[index].vk;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    VoltToggle("Click-through while menu is closed", &m_config.clickThroughWhenClosed);
    VoltSliderFloat("UI scale", &m_config.uiScale, 0.75f, 2.0f, "%.2fx");
    EndPanel();

    BeginPanel("##appearance_panel", "APPEARANCE");
    {
        // Preset list and preset files come from the Rust core, so adding a theme is one line in
        // core/src/theme.rs and the menu picks it up with no C++ change.
        CoreTheme& theme = ThemeDocument();
        const int presetCount = theme.PresetCount();
        std::string currentName = "Custom";
        if (m_config.uiThemePreset >= 0 && m_config.uiThemePreset < presetCount) {
            currentName = theme.PresetName(m_config.uiThemePreset);
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Theme");
        ImGui::SameLine(rowWidth - comboWidth);
        ImGui::SetNextItemWidth(comboWidth);
        if (ImGui::BeginCombo("##theme_preset", currentName.c_str())) {
            for (int index = 0; index < presetCount; ++index) {
                const bool selected = index == m_config.uiThemePreset;
                if (ImGui::Selectable(theme.PresetName(index).c_str(), selected)) {
                    if (theme.ApplyPreset(index)) {
                        ApplyTokensToConfig(theme, m_config);
                        m_config.uiThemePreset = index;
                    }
                }
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        for (int index = 0; index < theme.TokenCount(); ++index) {
            int* field = TokenField(m_config, index);
            if (field == nullptr) continue;
            ImGui::PushID(index);
            ImVec4 colour = FromRgb(static_cast<uint32_t>(*field) & 0xFFFFFFu, 1.0f);
            if (ImGui::ColorEdit3("##token", &colour.x,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
                const int red = static_cast<int>(std::lround(std::clamp(colour.x, 0.0f, 1.0f) * 255.0f));
                const int green = static_cast<int>(std::lround(std::clamp(colour.y, 0.0f, 1.0f) * 255.0f));
                const int blue = static_cast<int>(std::lround(std::clamp(colour.z, 0.0f, 1.0f) * 255.0f));
                *field = (red << 16) | (green << 8) | blue;
                // Any hand edit is no longer the preset it started from.
                m_config.uiThemePreset = -1;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(theme.TokenName(index).c_str());
            ImGui::PopID();
        }
    }
    {
        // Two files, both written and read by the core: one is the user's own theme, the other a
        // snapshot they can come back to. A failure is reported rather than silently ignored.
        const std::filesystem::path directory = Config::DefaultPath().parent_path() / "themes";
        if (ImGui::Button("Save custom theme")) {
            CoreTheme& theme = ThemeDocument();
            ApplyConfigToTokens(theme, m_config);
            const bool ok = theme.Save(directory / "custom.theme");
            m_toast = ok ? "Theme saved to themes/custom.theme" : "Theme save failed";
        }
        ImGui::SameLine();
        if (ImGui::Button("Load custom theme")) {
            CoreTheme& theme = ThemeDocument();
            const int applied = theme.Load(directory / "custom.theme");
            if (applied > 0) {
                ApplyTokensToConfig(theme, m_config);
                m_config.uiThemePreset = -1;
                m_toast = "Theme loaded (" + std::to_string(applied) + " tokens)";
            } else {
                m_toast = "No themes/custom.theme to load";
            }
        }
    }
    VoltSliderInt("Frame cap", &m_config.overlayFps, 30, 360, "%d fps");
    VoltSliderFloat("Glass opacity", &m_config.uiOpacity, 0.35f, 1.0f, "%.2f");
    VoltSliderFloat("Corner rounding", &m_config.uiRounding, 0.0f, 12.0f, "%.0f px");
    VoltToggle("Accent line on top", &m_config.uiHighlight);
    VoltToggle("ILLUMINATI HUD", &m_config.hudEnabled);
    if (m_config.hudEnabled) {
        VoltToggle("  info bar + bind list", &m_config.hudShowBinds);
        VoltToggle("  quick-launch dock", &m_config.hudShowDock);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("The menu is a layered window, so glass opacity is real see-through "
                       "over the game rather than a darker rectangle. Values are saved to the ini.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##binds_panel", "BINDS");
    Row("Menu", kGood, KeyName(m_config.menuKey));
    Row("Speed", kGood, KeyName(m_config.speedKey));
    Row("Fly", kGood, KeyName(m_config.flyKey));
    Row("ESP", kGood, KeyName(m_config.espKey));
    Row("Aim (hold)", kGood, KeyName(m_config.aimKey));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Edit menu_key / speed_key / fly_key / esp_key / aim_key in "
                       "roblox_external.ini (virtual-key codes).");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##update_panel", "UPDATE");
    {
        const Updater::Status update = m_updater.Snapshot();
        const char* stateName = "idle";
        switch (update.state) {
            case Updater::State::Idle: stateName = "idle"; break;
            case Updater::State::Checking: stateName = "checking"; break;
            case Updater::State::UpToDate: stateName = "up to date"; break;
            case Updater::State::Available: stateName = "update available"; break;
            case Updater::State::Downloading: stateName = "downloading"; break;
            case Updater::State::ReadyToRestart: stateName = "restarting"; break;
            case Updater::State::Failed: stateName = "failed"; break;
        }
        Row("Version", kGood, update.currentVersion.empty() ? "-" : update.currentVersion.c_str());
        Row("Latest", update.latestVersion.empty() ? kGood : kGood,
            update.latestVersion.empty() ? "-" : update.latestVersion.c_str());
        Row("State", update.state == Updater::State::Failed ? kBad : kGood, stateName);
        if (!update.message.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
            ImGui::TextWrapped("%s", update.message.c_str());
            ImGui::PopStyleColor();
        }
        if (update.state == Updater::State::Downloading) {
            ImGui::ProgressBar(update.progress, ImVec2(-1.0f, 0.0f));
        }
        if (ImGui::Button("Check for updates")) {
            m_updater.CheckNow();
            m_toast = "Checking GitHub releases...";
        }
        ImGui::SameLine();
        if (update.state == Updater::State::Available && update.hasAsset) {
            if (ImGui::Button("Download & install")) {
                m_updater.DownloadAndApply();
                m_toast = "Downloading update; the tool restarts to apply it.";
            }
        } else {
            ImGui::BeginDisabled();
            ImGui::Button("Download & install");
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button("Open releases")) Updater::OpenReleasesPage();
    }
    EndPanel();

    BeginPanel("##diag_panel", "DIAGNOSTICS");
    if (ImGui::Button("Write diagnostics file")) {
        CopyDiagnostics();
    }
    ImGui::SameLine();
    if (ImGui::Button("Hide menu")) {
        m_menuOpen = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Unload")) {
        m_quit = true;
    }
    if (!m_toast.empty()) {
        ImGui::TextWrapped("%s", m_toast.c_str());
    }
    EndPanel();
}

void App::DrawMovementPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();

    const bool canUse = target.CanWrite() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    BeginPanel("##speed_panel", "SPEED");
    bool speed = m_config.speedEnabled;
    if (VoltToggle("Enable speed", &speed)) {
        if (!speed || canUse) m_config.speedEnabled = speed;
    }
    keys::Capture("Key", m_config.speedKey, 96.0f);
    VoltSliderFloat("Speed amount", &m_config.speedValue, 16.0f, 500.0f, "%.0f studs/s");
    {
        // Method names as they appear in the reference tool: Velocity / Position / Slippery.
        static const char* const kSpeedMethods[] = {"Velocity", "Position", "Slippery"};
        int method = std::clamp(m_config.speedMethod, 0, 2);
        if (ImGui::BeginCombo("##speed_method", kSpeedMethods[method])) {
            for (int index = 0; index < 3; ++index) {
                if (ImGui::Selectable(kSpeedMethods[index], index == method)) {
                    m_config.speedMethod = index;
                    method = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("method");
    }
    if (m_config.speedMethod == 0) {
        VoltToggle("WalkspeedCheck in lockstep", &m_config.syncWalkSpeedCheck);
        if (!m_config.syncWalkSpeedCheck) {
            ImGui::TextColored(kWarn, "Leave this on: Walkspeed alone gets kicked on this build.");
        }
    } else if (m_config.speedMethod == 1) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("Position writes the root part's translation every tick instead of "
                           "touching Walkspeed. It moves at the slider value in studs per second.");
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("Slippery drives the assembly along your move direction and leaves "
                           "Walkspeed alone, so momentum is kept between ticks.");
        ImGui::PopStyleColor();
    }
    EndPanel();

    BeginPanel("##fly_panel", "FLY");
    bool fly = m_config.flyEnabled;
    if (VoltToggle("Enable fly", &fly)) {
        if (!fly || canUse) m_config.flyEnabled = fly;
    }
    keys::Capture("Key", m_config.flyKey, 96.0f);
    VoltSliderFloat("Fly amount", &m_config.flySpeed, 10.0f, 300.0f, "%.0f studs/s");
    {
        static const char* const kFlyMethods[] = {"Velocity", "Position"};
        int method = std::clamp(m_config.flyMethod, 0, 1);
        if (ImGui::BeginCombo("##fly_method", kFlyMethods[method])) {
            for (int index = 0; index < 2; ++index) {
                if (ImGui::Selectable(kFlyMethods[index], index == method)) {
                    m_config.flyMethod = index;
                    method = index;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("method");
    }
    ImGui::TextDisabled("WASD horizontal, Space / Ctrl vertical. PlatformStand is set while active.");
    if (game.humanoidValid) {
        const char* source = game.moveDirectionLive
                                 ? "Humanoid.MoveDirection (camera-relative)"
                                 : (game.cameraUsable ? "character facing (no move input yet)"
                                                      : "world axes (no basis)");
        Row("Steering", game.moveDirectionLive ? kGood : kWarn, source);
    }
    EndPanel();

    BeginPanel("##jump_panel", "JUMP");
    bool jump = m_config.jumpEnabled;
    if (VoltToggle("Enable jump power", &jump)) {
        if (!jump || canUse) m_config.jumpEnabled = jump;
    }
    keys::Capture("Key", m_config.jumpKey, 96.0f);
    VoltSliderFloat("Jump power", &m_config.jumpPower, 10.0f, 500.0f, "%.0f");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("No JumpPowerCheck field exists on this build (walkspeed has one at 0x39C), "
                       "so this write is unverified and may be kicked. It stays off by default.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##gate_panel", "GATES");
    if (m_config.flyEnabled && !game.flyReady) {
        ImGui::TextColored(kWarn, "Fly gated: root part / primitive not resolved.");
    }
    if (!target.CanWrite()) {
        ImGui::TextColored(kBad, "Movement disabled: no write access to the client.");
    } else if (!game.buildMatches && !m_config.allowOtherBuild) {
        ImGui::TextColored(kBad, game.buildKnown
                                     ? "Movement disabled: client build does not match the offset table."
                                     : "Movement disabled: build id unknown.");
        VoltToggle("Allow writes without a build match", &m_config.allowOtherBuild);
    } else if (game.resolved) {
        ImGui::TextColored(kGood, "Writes armed.");
    }
    EndPanel();
}

void App::DrawCharacterPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canUse =
        target.CanWrite() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    BeginPanel("##noclip_panel", "NOCLIP");
    bool noclip = m_config.noclipEnabled;
    if (VoltToggle("Enable noclip", &noclip)) {
        if (!noclip || canUse) m_config.noclipEnabled = noclip;
    }
    Row("Parts held", kGood, Fmt("%d", m_exploits.NoclipParts()).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Clears Primitive.Flags.CanCollide on your own parts, re-asserted five "
                       "times a second while it is on. Client-side: a server that re-simulates "
                       "collision still stops you at the wall.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##hideself_panel", "HIDE SELF");
    bool hideSelf = m_config.hideSelfEnabled;
    if (VoltToggle("Hide my character", &hideSelf)) m_config.hideSelfEnabled = hideSelf;
    VoltToggle("Also hide while flying / noclip", &m_config.hideSelfWithFly);
    ImGui::TextWrapped("Covers accessories too (hats, hair, wings, tool handles). Client-side; the "
                       "server still sees the character. Re-asserted 10x a second because the "
                       "engine rewrites part transparency on respawn.");
    Row("Parts hidden", kGood, Fmt("%d", m_exploits.HiddenParts()).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Writes BasePart.Transparency on your own parts so your avatar is out of "
                       "the shot while flying, then puts the original values back. Client-side "
                       "only; other players still see you, at the transparency you had before.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##hitbox_panel", "HITBOX EXPANDER");
    bool hitbox = m_config.hitboxEnabled;
    if (VoltToggle("Enable hitbox expander", &hitbox)) {
        if (!hitbox || canUse) m_config.hitboxEnabled = hitbox;
    }
    VoltSliderFloat("Scale", &m_config.hitboxScale, 1.0f, 5.0f, "%.2fx");

    static const char* const kHitboxModes[] = {"every part", "body (head, torso, root)",
                                               "head only"};
    int hitboxMode = std::clamp(m_config.hitboxMode, 0, 2);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Parts");
    const float comboWidth = 210.0f;
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - comboWidth + ImGui::GetCursorPosX());
    ImGui::SetNextItemWidth(comboWidth);
    if (ImGui::BeginCombo("##hitbox_mode", kHitboxModes[hitboxMode])) {
        for (int index = 0; index < 3; ++index) {
            if (ImGui::Selectable(kHitboxModes[index], index == hitboxMode)) {
                m_config.hitboxMode = index;
                hitboxMode = index;
            }
        }
        ImGui::EndCombo();
    }

    Row("Characters", kGood, Fmt("%d", m_exploits.HitboxCharacters()).c_str());
    Row("Parts held", kGood, Fmt("%d", m_exploits.HitboxParts()).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Multiplies Primitive.Size on other players' parts and re-applies at "
                       "10 Hz because the engine rewrites it. The ESP box and skeleton follow the "
                       "written size. Hit detection that runs on the server ignores this.");
    ImGui::PopStyleColor();
    if (m_config.hitboxEnabled && m_exploits.HitboxParts() == 0 && game.characterCount > 0) {
        ImGui::TextColored(kWarn, "No part took the write yet; check the primitive offsets in STATUS.");
    }
    EndPanel();

    BeginPanel("##hover_panel", "TARGET HOVERING");
    VoltToggle("Enable target hovering", &m_config.hoverEnabled);
    if (m_config.hoverEnabled) {
        VoltToggle("Display circle", &m_config.hoverCircle);
        static const char* const kHoverMethods[] = {"Closest To Mouse"};
        int method = std::clamp(m_config.hoverMethod, 0, 0);
        if (ImGui::BeginCombo("##hover_method", kHoverMethods[method])) {
            if (ImGui::Selectable(kHoverMethods[0], method == 0)) m_config.hoverMethod = 0;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("target method");
        VoltSliderFloat("Radius", &m_config.hoverRadius, 2.0f, 400.0f, "%.2f px");
        VoltSliderFloat("Speed", &m_config.hoverSpeed, 0.5f, 40.0f, "%.2f px/tick");
        Row("State", m_hover.StateName()[0] == 'h' ? kGood : kWarn, m_hover.StateName());
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("Walks the cursor toward the character nearest to it, a fixed number of "
                           "pixels per tick. Stops while the aimbot's key is held, while this menu "
                           "is open, and when the window loses focus. The radius is measured on "
                           "screen, in pixels, from the cursor.");
        ImGui::PopStyleColor();
    }
    EndPanel();

    BeginPanel("##wallbang_panel", "WALL BANG");
    bool wallbang = m_config.wallbangEnabled;
    if (VoltToggle("Enable wall bang", &wallbang)) {
        if (!wallbang || canUse) m_config.wallbangEnabled = wallbang;
    }
    Row("Parts cleared", kGood, Fmt("%d", m_exploits.WallbangParts()).c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Clears Primitive.Flags.CanQuery on the world parts the client's own "
                       "raycasts stop at. Only games whose hitscan runs on the client register it; "
                       "a server-side raycast still hits the wall.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##character_gate", "GATES");
    if (!target.CanWrite()) {
        ImGui::TextColored(kBad, "Disabled: no write access to the client.");
    } else if (!game.buildMatches && !m_config.allowOtherBuild) {
        ImGui::TextColored(kBad, game.buildKnown
                                     ? "Disabled: client build does not match the offset table."
                                     : "Disabled: build id unknown.");
    } else if (game.resolved) {
        ImGui::TextColored(kGood, "Writes armed. Edits pause while this menu is open and resume "
                                  "when it closes.");
    } else {
        ImGui::TextColored(kWarn, "Waiting for the game chain: %s", game.failReason.c_str());
    }
    EndPanel();
}

void App::DrawWorldPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canUse =
        target.CanWrite() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    BeginPanel("##camera_panel", "CAMERA MODIFICATION");
    bool fov = m_config.worldFovEnabled;
    if (VoltToggle("Camera field of view", &fov)) {
        if (!fov || canUse) m_config.worldFovEnabled = fov;
    }
    VoltSliderFloat("Amount", &m_config.worldFov, 20.0f, 120.0f, "%.0f deg");
    Row("State", m_exploits.CameraNote() == "applied" ? kGood : kWarn,
        m_exploits.CameraNote().c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Writes Camera.FieldOfView (Camera+0x%X) and re-asserts four times a "
                       "second, because the camera script writes it back on zoom. The original "
                       "value is saved and restored when the toggle goes off or the tool unloads.",
                       static_cast<unsigned>(RbxOffsets::CameraFieldOfView));
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##fog_panel", "FOG");
    bool fog = m_config.worldFogEnabled;
    if (VoltToggle("Enable fog override", &fog)) {
        if (!fog || canUse) m_config.worldFogEnabled = fog;
    }
    VoltSliderFloat("Start", &m_config.worldFogStart, 0.0f, 5000.0f, "%.0f studs");
    VoltSliderFloat("End", &m_config.worldFogEnd, 1.0f, 10000.0f, "%.0f studs");
    ImGui::BeginDisabled(m_config.worldFogEnd <= m_config.worldFogStart);
    if (m_config.worldFogEnd <= m_config.worldFogStart) {
        ImGui::TextColored(kWarn, "End must be larger than start; the write is skipped until it is.");
    }
    ImGui::EndDisabled();
    ColorRow("Colour", &m_config.worldFogColor);
    EndPanel();

    BeginPanel("##ambient_panel", "AMBIENT");
    bool ambient = m_config.worldAmbientEnabled;
    if (VoltToggle("Enable ambient override", &ambient)) {
        if (!ambient || canUse) m_config.worldAmbientEnabled = ambient;
    }
    ColorRow("Colour", &m_config.worldAmbientColor);
    EndPanel();

    BeginPanel("##lighting_panel", "LIGHTING");
    bool brightness = m_config.worldBrightnessEnabled;
    if (VoltToggle("Brightness", &brightness)) {
        if (!brightness || canUse) m_config.worldBrightnessEnabled = brightness;
    }
    VoltSliderFloat("Value", &m_config.worldBrightness, 0.0f, 8.0f, "%.2f");
    bool clock = m_config.worldClockEnabled;
    if (VoltToggle("Clock time", &clock)) {
        if (!clock || canUse) m_config.worldClockEnabled = clock;
    }
    VoltSliderFloat("Hour", &m_config.worldClockTime, 0.0f, 24.0f, "%.1f h");
    bool exposure = m_config.worldExposureEnabled;
    if (VoltToggle("Custom exposure", &exposure)) {
        if (!exposure || canUse) m_config.worldExposureEnabled = exposure;
    }
    VoltSliderFloat("Exposure", &m_config.worldExposure, 0.0f, 5.0f, "%.2f");
    Row("State", m_exploits.WorldNote() == "applied" ? kGood : kWarn,
        m_exploits.WorldNote().c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Writes Lighting.FogStart / FogEnd / FogColor, Ambient, Brightness and "
                       "ClockTime through the offsets in the dump, saving the original floats "
                       "first and putting them back when a toggle goes off or the tool unloads.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##world_gate", "GATES");
    if (!target.CanWrite()) {
        ImGui::TextColored(kBad, "Disabled: no write access to the client.");
    } else if (!game.buildMatches && !m_config.allowOtherBuild) {
        ImGui::TextColored(kBad, game.buildKnown
                                     ? "Disabled: client build does not match the offset table."
                                     : "Disabled: build id unknown.");
    } else if (game.resolved) {
        ImGui::TextColored(kGood, "Writes armed.");
    } else {
        ImGui::TextColored(kWarn, "Waiting for the Lighting service: %s", game.failReason.c_str());
    }
    EndPanel();
}

void App::CopyDiagnostics() {
    const std::string path =
        (Config::DefaultPath().parent_path() / "roblox_external_diagnostics.txt").string();
    const bool written = WriteDiagnostics(path);
    m_toast = written ? ("Written: " + path) : ("Could not write " + path);
}

std::string App::BuildDiagnostics() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();

    SYSTEMTIME time{};
    GetLocalTime(&time);

    std::ostringstream report;
    report << "roblox-external diagnostics\n";
    report << Fmt("%04u-%02u-%02u %02u:%02u:%02u\n\n",
                  time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
    report << "process name : " << Narrow(target.processName) << "\n";
    report << "process found: " << (target.processFound ? "yes" : "no") << "\n";
    if (target.processFound) {
        report << "pid          : " << target.pid << "\n";
        report << "image        : " << Narrow(target.imagePath) << "\n";
    }
    report << "memory mode  : " << (target.memoryViaKernel ? "kernel" : "usermode") << "\n";
    report << "transport    : " << (target.memoryViaKernel ? "driver" : (target.handleGranted ? "handle" : "none")) << "\n";
    report << "handle read  : " << (target.handleGranted ? "granted" : "denied") << "\n";
    report << "handle write : " << (target.writeGranted ? "granted" : "denied") << "\n";
    if (target.kernelOpen) {
        report << "kernel base  : 0x" << std::hex << target.kernelModuleBase << std::dec
               << " size 0x" << std::hex << target.kernelModuleSize << std::dec << "\n";
        if (!target.kernelError.empty()) {
            report << "kernel note  : " << Narrow(target.kernelError) << "\n";
        }
    }
    if (!target.writeGranted && !target.writeViaKernel) {
        report << "write error  : " << target.writeError << " ("
               << Narrow(FormatWin32Error(target.writeError)) << ")\n";
    }
    report << "client build : " << (game.buildKnown ? game.buildId : "unknown") << "\n";
    report << "offset table : " << RbxOffsets::kActiveBuild << " (" << (game.buildMatches ? "match" : "no match") << ")\n";
    report << "table source : " << game.tableSource << "\n";
    report << "chain        : " << (game.resolved ? "resolved" : game.failReason) << "\n";
    if (game.resolved) {
        report << "data model   : 0x" << std::hex << game.dataModel << std::dec
               << " (" << game.dataModelName << ")\n";
        report << "workspace    : 0x" << std::hex << game.workspace << std::dec
               << " (" << game.workspaceName << ")\n";
        report << "camera       : 0x" << std::hex << game.camera << std::dec
               << " (" << game.cameraName << ")\n";
        report << "humanoid     : 0x" << std::hex << game.humanoid << std::dec
               << " (" << game.subjectName << ")";
        if (!game.humanoidNote.empty()) report << "  rejected: " << game.humanoidNote;
        report << "\n";
        report << "reflection   : " << (game.reflectionOk ? "class descriptor readable" : "class descriptor unreadable")
               << "\n";
        report << "classes      : workspace=";
        report << (game.workspaceClass.empty() ? "?" : game.workspaceClass);
        report << " camera=";
        report << (game.cameraClass.empty() ? "?" : game.cameraClass);
        report << " subject=";
        report << (game.subjectClass.empty() ? "?" : game.subjectClass);
        report << "\n";
        if (!game.subjectRejected.empty()) {
            report << "subject gate : blocked, [" << game.subjectRejected << "] is not a Humanoid\n";
        }
        report << "walk speed   : " << Fmt("%.2f", game.walkSpeed) << "\n";
        if (game.humanoid != 0) {
            report << "humanoid live: " << (m_game.HumanoidIsLive(game.humanoid) ? "yes" : "no")
                   << " (gates fly, speed, jump, noclip)\n";
        }
        report << "health       : " << Fmt("%.2f", game.health) << "\n";
        if (game.flyReady) {
            report << "position     : " << Fmt("%.2f %.2f %.2f", game.position.x, game.position.y, game.position.z) << "\n";
            report << "camera basis : " << (game.cameraUsable ? "resolved" : "fallback world axes") << "\n";
        }
    }
    report << "speed        : " << (m_config.speedEnabled ? "on" : "off")
           << " value " << Fmt("%.1f", m_config.speedValue) << "\n";
    report << "fly          : " << (m_config.flyEnabled ? "on" : "off")
           << " value " << Fmt("%.1f", m_config.flySpeed) << "\n";
    report << "renderer     : " << (game.viewUsable ? "view matrix readable" : "view matrix unreadable")
           << "\n";
    if (game.viewUsable) {
        report << "camera pos   : " << Fmt("%.2f %.2f %.2f", game.cameraPosition.x,
                                           game.cameraPosition.y, game.cameraPosition.z)
               << "\n";
    }
    // Cross-check the render-matrix eye against the camera CFrame translation. They describe the
    // same point, so a large delta means one of the two offsets is wrong for this build: the eye
    // feeds every distance, the visibility rays and the silent-aim origin, and a wrong one moves
    // all of them silently.
    if (game.camera != 0) {
        Vec3 cframePosition;
        if (m_game.ReadVec3(game.camera + RbxOffsets::CameraPosition, cframePosition)) {
            const float dx = cframePosition.x - game.cameraPosition.x;
            const float dy = cframePosition.y - game.cameraPosition.y;
            const float dz = cframePosition.z - game.cameraPosition.z;
            report << "camera cframe: " << Fmt("%.2f %.2f %.2f", cframePosition.x,
                                               cframePosition.y, cframePosition.z)
                   << "  eye delta " << Fmt("%.2f", std::sqrt(dx * dx + dy * dy + dz * dz))
                   << " studs\n";
        }
    }
    // Silent-aim readiness: the pin target must resolve, hold a plausible Vector2 and be
    // writable, and the camera CFrame block (the flash fallback) must be readable.
    {
        const uintptr_t service = m_game.MouseServiceAddress();
        report << "mouse service: 0x" << std::hex << service << std::dec;
        if (service == 0) {
            report << " (not resolved in the DataModel child list)\n";
        } else {
            float position[2]{};
            if (m_game.ReadBytes(service + RbxOffsets::MouseServiceMousePosition, position,
                                 sizeof(position))) {
                report << Fmt(" position %.1f, %.1f", position[0], position[1]);
                const bool plausible = std::isfinite(position[0]) && std::isfinite(position[1]) &&
                                       position[0] > -4096.0f && position[1] > -4096.0f &&
                                       position[0] < 32768.0f && position[1] < 32768.0f;
                report << (plausible ? " (plausible)" : " (implausible: offset may have moved)");
            } else {
                report << " (MousePosition unreadable)";
            }
            report << "\n";
            // Field sweep for silent aim: every Vector2 candidate around the compiled offset, so a
            // moved MousePosition shows up as a viewport-sized pair instead of being found by guess.
            // The whole object is swept, not just the compiled neighbourhood: the write path is
            // only as good as the field it targets, and a field that reads 0,0 while the cursor
            // is over the client means the offset is wrong for this build, not that the feature
            // is broken. Entries are marked `screen` when the pair is viewport-sized.
            report << "mouse fields :";
            int swept = 0;
            for (uintptr_t offset = 0x00; offset <= 0x200; offset += 8) {
                float pair[2]{};
                if (!m_game.ReadBytes(service + offset, pair, sizeof(pair))) continue;
                if (!std::isfinite(pair[0]) || !std::isfinite(pair[1])) continue;
                if (pair[0] == 0.0f && pair[1] == 0.0f) continue;
                ++swept;
                if (swept > 24) break;
                const bool screenLike = pair[0] > 0.0f && pair[1] > 0.0f && pair[0] < 8192.0f &&
                                        pair[1] < 8192.0f;
                report << Fmt(" +0x%03X=%.1f,%.1f%s", static_cast<unsigned>(offset),
                              static_cast<double>(pair[0]), static_cast<double>(pair[1]),
                              screenLike ? "(screen)" : "");
            }
            if (swept == 0) report << " (every Vector2 in 0x00..0x200 is zero)";
            report << "\n";
            // InputObject: the object published externals write MousePosition into. Reported with
            // its own +0xBC value so one run shows whether the cursor lives there instead of on
            // the service.
            const uintptr_t input = m_game.MouseInputObject();
            report << "input object : 0x" << std::hex << input << std::dec;
            if (input == 0) {
                report << " (both InputObject slots are null or implausible)\n";
            } else {
                float pair[2]{};
                if (m_game.ReadBytes(input + RbxOffsets::MouseServiceMousePosition, pair,
                                     sizeof(pair))) {
                    report << Fmt(" MousePosition %.1f, %.1f", pair[0], pair[1]);
                } else {
                    report << " (MousePosition unreadable)";
                }
                report << "\n";
            }
        }
        // Forced Magic-Bullet: Camera+0x284 is a packed int16 pair the client derives from the
        // cursor as (2W - 2cx, 2H - 2cy), i.e. exactly (W, H) with the cursor centred. Reporting it
        // next to the viewport size shows at a glance whether the field is the live one.
        if (game.camera != 0) {
            const uintptr_t at = game.camera + RbxOffsets::CameraViewport;
            uint32_t word = 0;
            unsigned char raw[4]{};
            float dims[2]{};
            report << "shot point   :";
            if (m_game.ReadBytes(at, raw, sizeof(raw))) {
                std::memcpy(&word, raw, sizeof(word));
                const int low = static_cast<int>(word & 0xFFFFu);
                const int high = static_cast<int>((word >> 16) & 0xFFFFu);
                report << Fmt(" 0x%08X -> %d,%d", static_cast<unsigned>(word),
                              low >= 0x8000 ? low - 0x10000 : low,
                              high >= 0x8000 ? high - 0x10000 : high);
            } else {
                report << " unreadable";
            }
            if (m_game.ReadBytes(game.camera + RbxOffsets::CameraViewportSize, dims, sizeof(dims)))
                report << Fmt(" in viewport %.0f x %.0f", static_cast<double>(dims[0]),
                              static_cast<double>(dims[1]));
            report << "\n";
        }
        if (game.camera != 0) {
            float frame[12]{};
            report << "camera frame : ";
            if (m_game.ReadBytes(game.camera + RbxOffsets::CameraRotation, frame, sizeof(frame))) {
                report << Fmt("%.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f | %.1f %.1f %.1f",
                              frame[0], frame[1], frame[2], frame[3], frame[4], frame[5], frame[6],
                              frame[7], frame[8], frame[9], frame[10], frame[11]);
            } else {
                report << "unreadable";
            }
            report << "\n";
        }
    }
    report << "world        : " << game.primitiveCount << " primitives, " << game.candidateModels
           << " models, " << game.characterCount << " characters (" << game.entityNote << ")\n";
    report << m_game.ProbeLivePaths();
    // Per-entity geometry, so a misplaced box can be traced to data instead of guessed at.
    // Screen values use a 1920x1080 viewport; they are what the ESP would draw on a full-screen
    // overlay.
    {
        constexpr float kDiagWidth = 1920.0f;
        constexpr float kDiagHeight = 1080.0f;
        const std::vector<Entity>& entities = m_game.Entities();
        report << "entities     : " << entities.size() << "\n";
        int shown = 0;
        for (const Entity& entity : entities) {
            if (shown >= 8) break;
            ++shown;
            float topX = 0.0f, topY = 0.0f, bottomX = 0.0f, bottomY = 0.0f;
            const Vec3 top{entity.center.x, entity.center.y + entity.halfExtent.y, entity.center.z};
            const Vec3 bottom{entity.center.x, entity.center.y - entity.halfExtent.y, entity.center.z};
            const bool topOk = m_game.WorldToScreen(top, kDiagWidth, kDiagHeight, topX, topY);
            const bool bottomOk =
                m_game.WorldToScreen(bottom, kDiagWidth, kDiagHeight, bottomX, bottomY);
            report << Fmt("  %-14s local=%d valid=%d hp=%.0f/%.0f ", entity.name.c_str(),
                          entity.isLocal ? 1 : 0, entity.valid ? 1 : 0, entity.health,
                          entity.maxHealth);
            report << Fmt("center=%.1f,%.1f,%.1f half=%.1f,%.1f,%.1f root=%.1f,%.1f,%.1f", entity.center.x,
                          entity.center.y, entity.center.z, entity.halfExtent.x, entity.halfExtent.y,
                          entity.halfExtent.z, entity.rootPosition.x, entity.rootPosition.y,
                          entity.rootPosition.z);
            if (topOk && bottomOk) {
                report << Fmt(" screen=(%.0f,%.0f)..(%.0f,%.0f)", topX, topY, bottomX, bottomY);
            } else {
                report << " screen=offscreen";
            }
            report << "\n";
        }
        report << "view matrix  : ";
        for (int i = 0; i < 16; ++i) report << Fmt("%.3f ", game.viewMatrix[i]);
        report << "\n";
    }
    report << "esp          : " << (m_config.espEnabled ? "on" : "off") << " boxes "
           << (m_config.espBoxes ? 1 : 0) << " names " << (m_config.espNames ? 1 : 0)
           << " health " << (m_config.espHealth ? 1 : 0) << " distance "
           << (m_config.espDistance ? 1 : 0) << " max " << Fmt("%.0f", m_config.espMaxDistance)
           << "\n";
    report << "aimbot       : " << (m_config.aimEnabled ? "on" : "off") << " state "
           << AimStateName() << " fov " << Fmt("%.0f", m_config.aimFov) << " smooth "
           << Fmt("%.1f", m_config.aimSmooth) << " max " << Fmt("%.0f", m_config.aimMaxDistance)
           << "\n";
    // Silent aim: the note names the field it resolved (or why it refused to write), which is the
    // one thing that cannot be told from the outside when the pin does nothing.
    report << "silent       : " << m_aimbot.SilentNote() << " | windows "
           << m_aimbot.SilentWindows() << "\n";
    report << "reads        : " << m_game.ReadCallCount() << " total, "
           << Fmt("%.0f", m_performance.ReadsPerSecond()) << "/s\n";
    report << "writes       : " << m_game.WriteCount() << " total, "
           << m_game.WriteRefusedCount() << " refused (object changed), mouse service "
           << (m_game.MouseServiceIsLive() ? "live" : "not live") << "\n";
    report << "frame cap    : " << m_config.overlayFps << " fps\n";
    report << "core         : illuminati_core " << ill_core_version()
           << " (rust: config, telemetry, hotkeys, theme, friends, waypoints)\n";
    report << "store        : friends " << m_friends.Names().size() << ", waypoints "
           << m_waypoints.Points().size();
    if (!m_waypoints.Points().empty()) {
        const Waypoints::Point& first = m_waypoints.Points().front();
        report << " first " << first.name << " " << Fmt("%.1f,%.1f,%.1f", first.position.x,
                                                         first.position.y, first.position.z);
    }
    report << "\n";
    // Character figure: the menu draws nothing when the image cannot be decoded, so the diagnostics
    // have to name the file it tried and why it failed instead of leaving a blank corner.
    report << "figure       : " << (m_config.figureEnabled ? "on" : "off")
           << " path "
           << (m_config.figurePath.empty() ? std::string("(bundled)")
                                           : Narrow(m_config.figurePath))
           << " resolved " << Narrow(Figure::ResolvePath(m_config.figurePath))
           << " image " << (m_overlay.Device() == nullptr ? "not decoded (no D3D device in this mode)"
                                                          : (m_figure.Texture() != 0 ? "loaded" : "failed"))
           << " size " << m_figure.Width() << "x" << m_figure.Height();
    if (!m_figure.Error().empty()) report << " error " << m_figure.Error();
    report << "\n";
    report << "ini path     : " << Config::DefaultPath().string() << "\n";
    return report.str();
}

bool App::WriteDiagnostics(const std::string& path) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    const std::string text = BuildDiagnostics();
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

bool App::DumpState(const std::string& path, float seconds) {
    const auto start = std::chrono::steady_clock::now();
    double elapsed = 0.0;
    while (seconds >= 0.0f && elapsed < seconds) {
        elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        m_target.Refresh();
        m_game.Refresh();
        if (m_game.Status().resolved) {
            m_game.RefreshCharacter();
            m_game.TickEntities(1500, elapsed);
        }
        Sleep(5);
    }
    return WriteDiagnostics(path);
}
