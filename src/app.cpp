#include "app.hpp"

#include "crashlog.hpp"
#include "crosshair.hpp"
#include "esp.hpp"
#include "mocha_core.h"
#include "imgui.h"
#include "keybind.hpp"
#include "offsets_roblox.hpp"
#include "parts.hpp"
#include "radar.hpp"
#include "theme.hpp"
#include "version.hpp"

#include <windows.h>
#include <commdlg.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <bit>
#include <cctype>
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
                                 "Right leg", "Head or torso", "Head (bone only)",
                                 "Weighted (silent part %)"};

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

// MOCHA mark: the block-built M as filled pixel blocks, so it scales with the UI and needs no
// bitmap asset. Same 5x7 block grid as tools/make_mocha_mark.py, which draws the shipped mark;
// the mascots are left out of the fallback because they do not survive tiny sizes.
void DrawMochaMark(ImDrawList* draw, ImVec2 center, float radius, ImU32 line, ImU32 fill) {
    (void)fill;
    static const char* const kGrid[7] = {
        "X...X", "XX.XX", "XXXXX", "X.X.X", "X.X.X", "X...X", "X...X",
    };
    const float r = std::max(radius, 3.0f);
    const float side = r * 1.15f;
    const float cell = side / 7.0f;
    const float left = center.x - cell * 2.5f;
    const float top = center.y - side * 0.5f;
    const float rounding = std::max(cell * 0.28f, 0.5f);
    for (int ry = 0; ry < 7; ++ry) {
        for (int rx = 0; rx < 5; ++rx) {
            if (kGrid[ry][rx] != 'X') continue;
            const ImVec2 a(left + rx * cell, top + ry * cell);
            const ImVec2 b(a.x + cell, a.y + cell);
            draw->AddRectFilled(a, b, line, rounding);
        }
    }
}

// Branding mark. The shipped coloured mark is used when its texture is ready; the vector blocks
// above are the fallback, so a missing asset never leaves a blank space where the logo belongs.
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
    DrawMochaMark(draw, center, size * 0.5f, tint, tint);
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

    // UI Style (reference Options -> User Interface): Glass and Blur drop the window and card
    // alpha so the game shows through, the layered window's real per-pixel alpha doing the work.
    const bool glassStyle = config.uiGlass || config.uiStyle == 3;
    const bool blurStyle = config.uiStyle == 2;
    float windowAlpha = alpha;
    float panelAlpha = std::min(1.0f, alpha + 0.05f);
    if (glassStyle) {
        windowAlpha = std::min(alpha, 0.74f);
        panelAlpha = std::min(alpha, 0.60f);
    } else if (blurStyle) {
        windowAlpha = std::min(alpha, 0.85f);
        panelAlpha = std::min(alpha, 0.74f);
    }

    // The title band is one step darker than the window, as in the reference menu.
    kTitleBg = FromRgb(ThemeDarken(background, 0.05f), windowAlpha);
    kWindowBg = FromRgb(background, std::min(windowAlpha, 0.99f));
    // Panels stay a touch denser than the window so text keeps its contrast on thin glass.
    kPanelBg = FromRgb(panel, std::clamp(panelAlpha, 0.35f, 1.0f));
    kFieldBg = FromRgb(field, std::clamp(std::min(1.0f, panelAlpha + 0.10f), 0.35f, 1.0f));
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

// Matcha card: rounded bordered panel, small muted heading, controls stacked underneath.
void BeginPanel(const char* id, const char* title) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanelBg);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    // Cards whose page already names them (the first card under a pill sub-tab bar in the
    // reference recording) pass an empty title and start straight at their first control.
    if (title != nullptr && title[0] != '\0') {
        ImGui::TextColored(kTextSecondary, "%s", title);
        ImGui::Dummy(ImVec2(0.0f, 1.0f));
    }
}

void EndPanel() {
    ImGui::Spacing();
    ImGui::EndChild();
    ImGui::Spacing();
}

// Amber status note for a feature whose game field is not resolved on this build; wraps to the
// card width so the text never runs past the rounded edge.
void WarnNote(const char* text) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x);
    ImGui::TextColored(kWarn, "%s", text);
    ImGui::PopTextWrapPos();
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

// ---- Matcha widgets --------------------------------------------------------
// Checkbox toggle: a rounded square on the left of the label, dim accent fill when on, field grey
// when off, no tick (the reference recording's switches are plain filled squares). Same hit area
// (full row width, 24 px) as before. The optional key chip on the right of a row is keys::Capture'
// chip, drawn by MatchaToggleKey.
bool MatchaToggleRow(const char* label, bool* value, float width, const char* id) {
    ImGui::PushID(id);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float w = std::max(width, 40.0f);
    const float height = 24.0f;
    const bool pressed = ImGui::InvisibleButton("##row", ImVec2(w, height));
    const bool hovered = ImGui::IsItemHovered();
    if (pressed) *value = !*value;

    if (hovered) {
        draw->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + height), IM_COL32(255, 255, 255, 12), 5.0f);
    }

    const float box = 18.0f;
    const ImVec2 boxMin(pos.x, pos.y + (height - box) * 0.5f);
    const ImVec2 boxMax(boxMin.x + box, boxMin.y + box);
    const ImU32 fill = *value ? kAccentTrackU32 : IM_COL32(0x2B, 0x2C, 0x33, 255);
    const ImU32 edge = *value ? kAccentU32 : IM_COL32(0x3D, 0x40, 0x4B, 255);
    draw->AddRectFilled(boxMin, boxMax, fill, 5.0f);
    draw->AddRect(boxMin, boxMax, edge, 5.0f, 0, 1.0f);
    draw->AddText(ImVec2(boxMax.x + 10.0f, pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f),
                  ImGui::GetColorU32(*value ? kTextPrimary : kTextSecondary), label);

    ImGui::PopID();
    return pressed;
}

bool VoltToggle(const char* label, bool* value) {
    ImGui::PushID(label);
    const float width = ImGui::GetContentRegionAvail().x;
    const bool changed = MatchaToggleRow(label, value, width, "##t");
    ImGui::PopID();
    return changed;
}

// Toggle row with a rebindable key chip at the right edge, laid out like the reference cards
// ("Enabled" + "xbutton1"). The chip is keys::Capture's, so it captures and cancels identically.
bool MatchaToggleKey(const char* label, bool* value, int& key) {
    ImGui::PushID(label);
    const float chipWidth = 78.0f;
    const float full = std::max(ImGui::GetContentRegionAvail().x, chipWidth + 24.0f);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const bool changed = MatchaToggleRow(label, value, full - chipWidth - 8.0f, "##tk");
    const float chipHeight = std::max(ImGui::GetFrameHeight(), 22.0f);
    ImGui::SetCursorScreenPos(
        ImVec2(start.x + full - chipWidth, start.y + (24.0f - chipHeight) * 0.5f));
    keys::Capture("", key, chipWidth);
    ImGui::SetCursorScreenPos(
        ImVec2(start.x, start.y + 24.0f + ImGui::GetStyle().ItemSpacing.y));
    ImGui::PopID();
    return changed;
}

// Full-width dropdown: optional label line above, rounded field with the current text and a
// chevron, popup list below. Returns true when the selection changed.
bool MatchaCombo(const char* label, const char* const* items, int count, int* value) {
    if (label != nullptr && label[0] != '\0') ImGui::TextColored(kTextSecondary, "%s", label);
    ImGui::PushID(label);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float width = std::max(ImGui::GetContentRegionAvail().x, 80.0f);
    const float height = 30.0f;
    const int current = count > 0 ? std::clamp(*value, 0, count - 1) : 0;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##field", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 end(pos.x + width, pos.y + height);

    draw->AddRectFilled(pos, end, ImGui::GetColorU32(hovered ? kBorder : kFieldBg), 6.0f);
    draw->AddRect(pos, end, ImGui::GetColorU32(hovered ? kBorderStrong : kBorder), 6.0f, 0, 1.0f);
    draw->AddText(ImVec2(pos.x + 10.0f, pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f),
                  ImGui::GetColorU32(kTextBright), count > 0 ? items[current] : "");
    const ImVec2 chevron(end.x - 16.0f, pos.y + height * 0.5f - 1.0f);
    draw->AddTriangleFilled(ImVec2(chevron.x - 4.0f, chevron.y - 2.0f),
                            ImVec2(chevron.x + 4.0f, chevron.y - 2.0f),
                            ImVec2(chevron.x, chevron.y + 3.0f), ImGui::GetColorU32(kTextSecondary));

    if (pressed) ImGui::OpenPopup("##combo_popup");
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, kAccentSoft);
    if (ImGui::BeginPopup("##combo_popup")) {
        for (int index = 0; index < count; ++index) {
            if (ImGui::Selectable(items[index], index == current, 0, ImVec2(width - 8.0f, 0.0f))) {
                if (*value != index) {
                    *value = index;
                    changed = true;
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::PopID();
    return changed;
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
// Pill sub-tabs, as in the reference cards: rounded pills, the active one filled with the soft
// accent and its label in the bright accent; hovered labels brighten.
void SubTabBar(const char* const* labels, int count, int* value) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));
    for (int index = 0; index < count; ++index) {
        if (index > 0) ImGui::SameLine();
        const ImVec2 text = ImGui::CalcTextSize(labels[index]);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 size(text.x + 20.0f, 24.0f);
        const bool active = *value == index;
        if (ImGui::InvisibleButton(labels[index], size)) *value = index;
        const bool hovered = ImGui::IsItemHovered();
        if (active) {
            draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                                ImGui::GetColorU32(kAccentSoft), 12.0f);
        } else if (hovered) {
            draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                                IM_COL32(255, 255, 255, 12), 12.0f);
        }
        draw->AddText(ImVec2(pos.x + 10.0f, pos.y + (size.y - text.y) * 0.5f),
                      ImGui::GetColorU32(active ? kAccentBright
                                                : (hovered ? kTextPrimary : kTextSecondary)),
                      labels[index]);
    }
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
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

// Reference tab-row glyphs: 7 crossed swords, 8 sliders, 9 document, 10 NPC, 11 flag.
void NavIcon(ImDrawList* draw, const ImVec2& c, int kind, ImU32 color) {
    switch (kind) {
        case 7:  // crossed swords
            draw->AddLine(ImVec2(c.x - 5.0f, c.y - 5.0f), ImVec2(c.x + 5.0f, c.y + 5.0f), color, 1.4f);
            draw->AddLine(ImVec2(c.x + 5.0f, c.y - 5.0f), ImVec2(c.x - 5.0f, c.y + 5.0f), color, 1.4f);
            draw->AddLine(ImVec2(c.x - 5.5f, c.y + 3.0f), ImVec2(c.x - 3.0f, c.y + 5.5f), color, 1.4f);
            draw->AddLine(ImVec2(c.x + 5.5f, c.y + 3.0f), ImVec2(c.x + 3.0f, c.y + 5.5f), color, 1.4f);
            break;
        case 8:  // sliders
            for (int i = 0; i < 3; ++i) {
                const float y = c.y - 4.0f + static_cast<float>(i) * 4.0f;
                draw->AddLine(ImVec2(c.x - 6.0f, y), ImVec2(c.x + 6.0f, y), color, 1.3f);
                const float knob = i == 0 ? -2.5f : (i == 1 ? 2.5f : 0.5f);
                draw->AddCircleFilled(ImVec2(c.x + knob, y), 1.5f, color);
            }
            break;
        case 9:  // document
            draw->AddRect(ImVec2(c.x - 4.0f, c.y - 6.0f), ImVec2(c.x + 4.0f, c.y + 6.0f), color, 1.5f,
                          0, 1.3f);
            for (int i = 0; i < 3; ++i) {
                const float y = c.y - 3.0f + static_cast<float>(i) * 3.0f;
                draw->AddLine(ImVec2(c.x - 2.0f, y), ImVec2(c.x + 2.0f, y), color, 1.1f);
            }
            break;
        case 10:  // NPC: person with plus
            draw->AddCircle(ImVec2(c.x - 1.5f, c.y - 2.5f), 2.4f, color, 12, 1.3f);
            draw->AddLine(ImVec2(c.x - 5.5f, c.y + 5.0f), ImVec2(c.x - 5.5f, c.y + 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x - 5.5f, c.y + 2.0f), ImVec2(c.x + 1.5f, c.y + 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 4.0f, c.y + 1.5f), ImVec2(c.x + 4.0f, c.y + 6.5f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 1.5f, c.y + 4.0f), ImVec2(c.x + 6.5f, c.y + 4.0f), color, 1.3f);
            break;
        case 11:  // flag
            draw->AddLine(ImVec2(c.x - 4.0f, c.y - 6.0f), ImVec2(c.x - 4.0f, c.y + 6.0f), color, 1.3f);
            draw->AddRectFilled(ImVec2(c.x - 3.5f, c.y - 6.0f), ImVec2(c.x + 5.0f, c.y - 1.0f), color,
                                1.5f);
            break;
        default: TabIcon(draw, c, kind, color); break;
    }
}

// Top utility bar glyphs in the reference order:
// 0 pipette, 1 person, 2 people, 3 copy, 4 flask, 5 bug, 6 scroll, 7 equalizer, 8 music, 9 wand.
void BarIcon(ImDrawList* draw, const ImVec2& c, int kind, ImU32 color) {
    const float r = 6.0f;
    switch (kind) {
        case 0:  // pipette
            draw->AddLine(ImVec2(c.x - 4.5f, c.y + 4.5f), ImVec2(c.x + 4.5f, c.y - 4.5f), color, 1.5f);
            draw->AddCircleFilled(ImVec2(c.x + 4.5f, c.y - 4.5f), 2.0f, color);
            draw->AddRectFilled(ImVec2(c.x - 6.5f, c.y + 4.5f), ImVec2(c.x - 2.5f, c.y + 6.5f), color,
                                1.0f);
            break;
        case 1:  // person
            draw->AddCircle(ImVec2(c.x, c.y - 3.0f), 2.6f, color, 12, 1.4f);
            draw->AddLine(ImVec2(c.x - 4.5f, c.y + 5.0f), ImVec2(c.x - 4.5f, c.y + 2.5f), color, 1.4f);
            draw->AddLine(ImVec2(c.x - 4.5f, c.y + 2.5f), ImVec2(c.x + 4.5f, c.y + 2.5f), color, 1.4f);
            draw->AddLine(ImVec2(c.x + 4.5f, c.y + 2.5f), ImVec2(c.x + 4.5f, c.y + 5.0f), color, 1.4f);
            break;
        case 2:  // people group
            draw->AddCircle(ImVec2(c.x - 2.5f, c.y - 2.5f), 2.2f, color, 12, 1.3f);
            draw->AddCircle(ImVec2(c.x + 3.0f, c.y - 1.5f), 1.9f, color, 12, 1.3f);
            draw->AddLine(ImVec2(c.x - 6.0f, c.y + 4.5f), ImVec2(c.x - 6.0f, c.y + 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x - 6.0f, c.y + 2.0f), ImVec2(c.x + 1.0f, c.y + 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 1.0f, c.y + 2.0f), ImVec2(c.x + 1.0f, c.y + 4.5f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 2.5f, c.y + 5.0f), ImVec2(c.x + 6.0f, c.y + 5.0f), color, 1.3f);
            break;
        case 3:  // copy / explorer
            draw->AddRect(ImVec2(c.x - 5.5f, c.y - 5.5f), ImVec2(c.x + 1.5f, c.y + 1.5f), color, 1.5f,
                          0, 1.3f);
            draw->AddRect(ImVec2(c.x - 1.5f, c.y - 1.5f), ImVec2(c.x + 5.5f, c.y + 5.5f), color, 1.5f,
                          0, 1.3f);
            break;
        case 4:  // flask
            draw->AddLine(ImVec2(c.x - 2.0f, c.y - 6.0f), ImVec2(c.x + 2.0f, c.y - 6.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x - 1.5f, c.y - 6.0f), ImVec2(c.x - 1.5f, c.y - 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 1.5f, c.y - 6.0f), ImVec2(c.x + 1.5f, c.y - 2.0f), color, 1.3f);
            draw->AddLine(ImVec2(c.x - 1.5f, c.y - 2.0f), ImVec2(c.x - 5.5f, c.y + 5.5f), color, 1.3f);
            draw->AddLine(ImVec2(c.x + 1.5f, c.y - 2.0f), ImVec2(c.x + 5.5f, c.y + 5.5f), color, 1.3f);
            draw->AddLine(ImVec2(c.x - 5.5f, c.y + 5.5f), ImVec2(c.x + 5.5f, c.y + 5.5f), color, 1.3f);
            break;
        case 5: {  // bug (Output)
            draw->AddEllipse(c, ImVec2(4.0f, 5.5f), color, 0.0f, 16, 1.3f);
            draw->AddLine(ImVec2(c.x - 2.0f, c.y - 5.5f), ImVec2(c.x - 4.0f, c.y - 7.5f), color, 1.2f);
            draw->AddLine(ImVec2(c.x + 2.0f, c.y - 5.5f), ImVec2(c.x + 4.0f, c.y - 7.5f), color, 1.2f);
            draw->AddLine(ImVec2(c.x - 4.0f, c.y - 1.0f), ImVec2(c.x - 6.5f, c.y - 1.0f), color, 1.2f);
            draw->AddLine(ImVec2(c.x + 4.0f, c.y - 1.0f), ImVec2(c.x + 6.5f, c.y - 1.0f), color, 1.2f);
            draw->AddLine(ImVec2(c.x - 4.0f, c.y + 2.5f), ImVec2(c.x - 6.5f, c.y + 4.0f), color, 1.2f);
            draw->AddLine(ImVec2(c.x + 4.0f, c.y + 2.5f), ImVec2(c.x + 6.5f, c.y + 4.0f), color, 1.2f);
            break;
        }
        case 6:  // scroll
            draw->AddRect(ImVec2(c.x - 4.0f, c.y - 5.0f), ImVec2(c.x + 4.0f, c.y + 5.0f), color,
                          1.5f, 0, 1.3f);
            draw->AddLine(ImVec2(c.x - 4.0f, c.y - 5.0f), ImVec2(c.x - 6.0f, c.y - 3.5f), color, 1.2f);
            draw->AddLine(ImVec2(c.x - 6.0f, c.y - 3.5f), ImVec2(c.x - 6.0f, c.y + 3.5f), color, 1.2f);
            draw->AddLine(ImVec2(c.x - 4.0f, c.y + 5.0f), ImVec2(c.x + 2.0f, c.y + 5.0f), color, 1.2f);
            break;
        case 7:  // equalizer
            draw->AddRect(ImVec2(c.x - 6.0f, c.y - 4.5f), ImVec2(c.x + 6.0f, c.y - 2.0f), color,
                          1.5f, 0, 1.2f);
            draw->AddRect(ImVec2(c.x - 6.0f, c.y + 0.5f), ImVec2(c.x + 6.0f, c.y + 3.0f), color,
                          1.5f, 0, 1.2f);
            draw->AddCircleFilled(ImVec2(c.x - 1.5f, c.y - 3.2f), 1.3f, color);
            draw->AddCircleFilled(ImVec2(c.x + 2.0f, c.y + 1.7f), 1.3f, color);
            break;
        case 8:  // music note
            draw->AddLine(ImVec2(c.x + 1.5f, c.y - 6.0f), ImVec2(c.x + 1.5f, c.y + 3.0f), color, 1.4f);
            draw->AddLine(ImVec2(c.x + 1.5f, c.y - 6.0f), ImVec2(c.x + 5.0f, c.y - 4.5f), color, 1.4f);
            draw->AddCircleFilled(ImVec2(c.x - 0.5f, c.y + 3.5f), 2.2f, color);
            break;
        default:  // wand
            draw->AddLine(ImVec2(c.x - 3.0f, c.y + 5.5f), ImVec2(c.x + 4.5f, c.y - 2.0f), color, 1.5f);
            draw->AddLine(ImVec2(c.x + 0.5f, c.y - 5.0f), ImVec2(c.x + 0.5f, c.y - 2.0f), color, 1.2f);
            draw->AddLine(ImVec2(c.x - 1.0f, c.y - 3.5f), ImVec2(c.x + 2.0f, c.y - 3.5f), color, 1.2f);
            draw->AddCircleFilled(ImVec2(c.x + 4.5f, c.y - 5.0f), 1.2f, color);
            break;
    }
    (void)r;
}

// Toggle row with a small "?" glyph at the right edge (reference cards mark a few rows so).
bool ToggleHelp(const char* label, bool* value) {
    ImGui::PushID(label);
    const float full = ImGui::GetContentRegionAvail().x;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const bool changed = MatchaToggleRow(label, value, std::max(full - 22.0f, 60.0f), "##th");
    ImGui::SetCursorScreenPos(ImVec2(start.x + full - 10.0f, start.y + 4.0f));
    ImGui::TextDisabled("?");
    ImGui::SetCursorScreenPos(
        ImVec2(start.x, start.y + 24.0f + ImGui::GetStyle().ItemSpacing.y));
    ImGui::PopID();
    return changed;
}

// Toggle row with one or two colour swatches at the right edge (Box, Health, FOV, ...).
bool ToggleSwatch(const char* label, bool* value, int* color, int* color2 = nullptr) {
    ImGui::PushID(label);
    const float full = ImGui::GetContentRegionAvail().x;
    const float swatch = 18.0f;
    const float reserve = color2 != nullptr ? (swatch * 2.0f + 6.0f) : swatch;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const bool changed =
        MatchaToggleRow(label, value, std::max(full - reserve - 8.0f, 60.0f), "##tsw");
    auto drawSwatch = [&](float x, int* col) {
        float rgb[3] = {static_cast<float>((*col >> 16) & 0xFF) / 255.0f,
                        static_cast<float>((*col >> 8) & 0xFF) / 255.0f,
                        static_cast<float>(*col & 0xFF) / 255.0f};
        ImGui::SetCursorScreenPos(ImVec2(x, start.y + 3.0f));
        ImGui::SetNextItemWidth(swatch);
        ImGui::PushID(col);
        if (ImGui::ColorEdit3("##sw", rgb,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel |
                                  ImGuiColorEditFlags_PickerHueBar)) {
            const auto ch = [](float v) {
                return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
            };
            *col = (ch(rgb[0]) << 16) | (ch(rgb[1]) << 8) | ch(rgb[2]);
        }
        ImGui::PopID();
    };
    if (color2 != nullptr) {
        drawSwatch(start.x + full - swatch * 2.0f - 6.0f, color);
        drawSwatch(start.x + full - swatch, color2);
    } else {
        drawSwatch(start.x + full - swatch, color);
    }
    ImGui::SetCursorScreenPos(
        ImVec2(start.x, start.y + 24.0f + ImGui::GetStyle().ItemSpacing.y));
    ImGui::PopID();
    return changed;
}

// Label left, key chip right (Menu Key, Eject Bind).
bool KeyRow(const char* label, int& key) {
    ImGui::PushID(label);
    const float chipWidth = 74.0f;
    const float full = ImGui::GetContentRegionAvail().x;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kTextSecondary, "%s", label);
    ImGui::SetCursorScreenPos(ImVec2(start.x + full - chipWidth, start.y));
    const bool changed = keys::Capture("", key, chipWidth);
    ImGui::SetCursorScreenPos(
        ImVec2(start.x, start.y + 26.0f + ImGui::GetStyle().ItemSpacing.y));
    ImGui::PopID();
    return changed;
}

// Reference chip: small rounded key label ("xbutton1", "o", "r", "f10").
std::string ChipLabel(int vk) { return KeyLabel(vk); }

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
    // Direct syscall stubs, resolved once against this machine's own ntdll. A failure is not fatal:
    // the panel shows the reason and every read/write stays on the ordinary Win32 path.
    std::string syscallNote;
    if (m_syscalls.Init(syscallNote)) {
        m_game.SetSyscalls(&m_syscalls);
    }
    CrashLog::Notef("init: %s", syscallNote.c_str());
    m_game.EnableSyscalls(m_config.directSyscalls);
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

        // The switch is live: flipping it in the panel changes the transport this frame.
        m_game.EnableSyscalls(m_config.directSyscalls && m_syscalls.Ready());

        // Online presence: a worker thread heartbeats the configured endpoint so the HUD and the
        // footer can print how many people run the tool right now. Re-configured only when the
        // URL in the config changes.
        if (m_config.presenceUrl != m_presenceUrlApplied) {
            m_presenceUrlApplied = m_config.presenceUrl;
            m_presence.Configure(m_config.presenceUrl, BuildInfo::kVersion);
        }
        m_presence.Tick(m_elapsed);
        {
            std::string hopInstance;
            std::string hopMessage;
            if (m_presence.ConsumeHop(hopInstance, hopMessage)) {
                if (!hopInstance.empty() && m_hopPlaceId > 0) {
                    const std::wstring url = L"roblox://experiences/start?placeId=" +
                                             std::to_wstring(m_hopPlaceId) +
                                             L"&gameInstanceId=" +
                                             std::wstring(hopInstance.begin(), hopInstance.end());
                    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    m_hopStatus = "Hopped to server " + hopInstance.substr(0, 8) + "...";
                } else {
                    m_hopStatus = "Server hop failed: " +
                                  (hopMessage.empty() ? std::string("unknown error") : hopMessage);
                }
                m_hopStatusTime = m_elapsed;
                LogLine(m_hopStatus);
            }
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
                m_config.aimEnabled || m_config.aimMode == 2 || m_config.triggerEnabled ||
                m_config.hitmarkerEnabled ||
                m_config.hitsoundEnabled || m_config.killsoundEnabled || m_config.noclipEnabled ||
                m_config.hideSelfEnabled || m_config.hitboxEnabled;
            // Bone positions are one read per bone per entity at 60 Hz. Only the skeleton, the head
            // dot and the aim/trigger points consume them; a box-and-name ESP does not.
            const bool wantsBones =
                (m_config.espEnabled && (m_config.espSkeleton || m_config.espHeadDot)) ||
                m_config.aimEnabled || m_config.aimMode == 2 || m_config.triggerEnabled;
            // The occluder cache is a full walk of every world part, rebuilt every 4 s. It is only
            // worth that when a line-of-sight colour or the wall bang actually reads it.
            const bool wantsVisibility =
                m_config.wallbangEnabled ||
                (m_config.aimEnabled && m_config.aimMode != 2 && m_config.aimVisCheck) ||
                (m_config.aimMode == 2 && m_config.silentVisCheck) ||
                (m_config.espVisCheck && (m_config.espEnabled || m_config.espChams));
            // Part-box rotation refreshes only when the chams / wireframe skeleton / head ring
            // actually read it: one extra read per bone per bone tick otherwise.
            const bool wantsPartBoxes =
                m_config.espEnabled &&
                (m_config.espChams || (m_config.espSkeleton &&
                                       (m_config.espSkeletonStyle == 2 || m_config.espSkeletonHead)));
            m_game.SetScanDemand(wantsEntities, wantsBones, wantsVisibility, wantsPartBoxes);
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
        // Preview is a layout review over the desktop: reads stay available (the ESP preview
        // avatar reads the local BodyColors) but no write-backed feature may run from it, even
        // when the game window is attached and a keybind fires.
        const bool canUse = !m_preview && target.CanWrite() && buildOk && game.resolved;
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

        const bool freecamDown = !capturing && KeyDown(m_config.freecamKey);
        if (freecamDown && !m_freecamKeyDown && canUse) {
            m_config.freecamEnabled = !m_config.freecamEnabled;
        }
        m_freecamKeyDown = freecamDown;

        const bool freecamTpDown = !capturing && KeyDown(m_config.freecamTeleportKey);
        const bool freecamTpPressed = freecamTpDown && !m_freecamTpKeyDown;
        m_freecamTpKeyDown = freecamTpDown;

        // Movement keys are only read while the Roblox client is the foreground window, so WASD
        // typed into another app can never steer the character (fly/speed) or trigger Inf Jump.
        const bool gameKeys = gameForeground && !capturing;
        MoveKeys keys;
        keys.forward = gameKeys && KeyDown('W');
        keys.back = gameKeys && KeyDown('S');
        keys.left = gameKeys && KeyDown('A');
        keys.right = gameKeys && KeyDown('D');
        keys.up = gameKeys && KeyDown(VK_SPACE);
        keys.down = gameKeys && KeyDown(VK_CONTROL);
        m_movement.Tick(m_game, m_config, keys, m_elapsed, canUse);
        // Freecam only consumes keys and raw mouse deltas while the client is foreground and the
        // menu is closed, so moving the cursor over the menu never turns the detached camera.
        m_freecam.Tick(m_game, m_config, keys, canUse, gameKeys && !m_menuOpen, freecamTpPressed,
                       m_elapsed);
        m_jump.Tick(m_game, m_config, m_elapsed, canUse, gameKeys && keys.up);
        // Noclip / hitbox expander / wall bang / lighting. The slider-driven passes pause while
        // the menu is open so a value being dragged is not fought by the re-assert loop; noclip
        // and hide-self keep running because they have no draggable value.
        m_exploits.Tick(m_game, m_config, m_elapsed, canUse, !m_menuOpen);
        m_waypoints.Tick(m_game, m_config, m_elapsed, canUse && !m_menuOpen);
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

        // Silent-aim hits: the aimbot watches the pinned target's health for a drop (silent shots
        // leave off the camera axis, so the camera-ray attribution in HitSound cannot see them).
        // Each drop drives the hit sound, the hit marker and, when enabled, one bullet tracer.
        {
            Aimbot::SilentHit silentHit;
            while (m_aimbot.PopSilentHit(silentHit)) {
                m_hitsound.NoteSilentHit(m_config, silentHit.event);
                if (m_config.silentTracers) {
                    m_tracers.Add(silentHit.origin, silentHit.point, m_elapsed);
                }
            }
        }
        m_tracers.Tick(m_elapsed);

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
        // Hidden overlay (game not focused, menu closed, not preview): nothing is visible, so the
        // ESP / HUD / menu geometry is not built at all this frame. Only the game reads and key
        // polling above ran; EndFrame renders an empty list and skips the GPU copy.
        const bool overlayShown = m_preview || m_menuOpen || gameForeground;
        if (overlayShown) {
        ImDrawList* background = ImGui::GetBackgroundDrawList();

        // FOV rings. The radius drawn is the radius the aim path gates on, so the ring is the real
        // gate rather than an approximation. Silent aim owns a second ring because it can be set
        // to its own radius; filled and glow are presentation only.
        auto drawFovRing = [&](float x, float y, float radius, int rgb, bool filled, bool glow) {
            if (!std::isfinite(radius) || radius <= 0.0f) return;
            const int red = (rgb >> 16) & 0xFF;
            const int green = (rgb >> 8) & 0xFF;
            const int blue = rgb & 0xFF;
            if (filled) {
                background->AddCircleFilled(ImVec2(x, y), radius,
                                            IM_COL32(red, green, blue, 22));
            }
            if (glow) {
                for (int step = 3; step >= 1; --step) {
                    background->AddCircle(ImVec2(x, y), radius + static_cast<float>(step) * 1.6f,
                                          IM_COL32(red, green, blue, 16), 0, 3.0f);
                }
            }
            background->AddCircle(ImVec2(x, y), radius, IM_COL32(red, green, blue, 90), 0, 1.2f);
        };

        if (m_config.aimFovCircle && cursorInClient) {
            drawFovRing(cursorX, cursorY, m_config.aimFov, m_config.aimFovColor,
                        m_config.aimFovFilled, m_config.aimFovGlow);
        }
        if (m_config.aimMode == 2 && m_config.silentFovOn && cursorInClient) {
            drawFovRing(cursorX, cursorY, m_config.silentFov, m_config.silentFovColor,
                        m_config.aimFovFilled, m_config.silentFovGlow);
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
        m_tracers.Draw(background, m_game, m_config, clientWidth, clientHeight);
        DrawRadar(background, m_game, m_config, &m_friends, clientWidth, clientHeight);
        if (m_config.waypointVisualize) {
            m_waypoints.Draw(background, m_game, clientWidth, clientHeight);
        }
        // The crosshair follows the aimbot's target point on request, so the aim point is visible
        // while the cursor path is still travelling toward it. Falls back to the cursor whenever
        // there is no target this frame.
        float crosshairX = cursorX;
        float crosshairY = cursorY;
        if (m_config.crosshairFollowTarget) {
            float targetX = 0.0f;
            float targetY = 0.0f;
            if (m_aimbot.TargetScreenPoint(targetX, targetY)) {
                crosshairX = targetX;
                crosshairY = targetY;
            }
        }
        if (cursorInClient || m_config.crosshairFollowTarget) {
            DrawCrosshair(background, m_config, crosshairX, crosshairY, clientWidth, clientHeight);
        }
        m_hitmarker.Draw(background, m_game, m_config);
        m_performance.Draw(background, clientWidth, clientHeight, m_config);
        // The legacy top-left watermark pill is not part of the reference HUD: DrawHud draws the
        // Matcha-style session bar instead, so the old pill is no longer painted.
        if (m_config.figureEnabled && (!m_config.figureMenuOnly || m_menuOpen)) {
            DrawFigure(background, clientWidth, clientHeight);
        }

        DrawHud();
        DrawUi();
        }  // overlayShown
        m_overlay.EndFrame();

        // Pace the loop instead of spinning as fast as the machine allows. A hidden overlay (game
        // not focused, menu closed, no preview) only polls keys and the half-second chain refresh,
        // so it drops to 30 Hz; a visible one runs at the configured overlay cap. Sleep(1)
        // granularity is 1 ms here because main() calls timeBeginPeriod(1).
        const int frameCap = overlayShown ? std::clamp(m_config.overlayFps, 30, 360) : 30;
        const double frameSeconds = 1.0 / static_cast<double>(frameCap);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                  std::chrono::duration<double>(frameSeconds));
        // Sleep(1) for the whole wait (timeBeginPeriod(1) makes it ~1 ms). The old tail spun on
        // SwitchToThread for the last 3 ms of every frame, which kept the thread runnable and
        // cost ~20% of a core at 60 fps for nothing.
        while (std::chrono::steady_clock::now() < deadline) Sleep(1);
    }

    m_aimbot.Shutdown(m_game);
    m_exploits.Shutdown(m_game);
    m_freecam.Shutdown(m_game);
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

void App::Rescan() {
    // Session card Rescan: re-resolve the target (process list, handle, module), drop every game
    // cache (entity list, occluders, character slow pass, scan timers) and force a fresh chain
    // read. The runtime offset table is re-checked by Game::Refresh through LiveOffsets.
    m_target.Refresh();
    m_game.ForceRescan();
    m_game.Refresh();
    m_lastTargetRefresh = m_elapsed;
    const GameStatus& status = m_game.Status();
    m_toast = status.resolved ? "Rescanned: chain resolved" : "Rescan: " + status.failReason;
    LogLine("rescan: " + m_toast);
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

    // Rebuild only when one of the appearance settings actually changed.
    static std::size_t themedHash = 0;
    static bool themed = false;
    std::size_t themeHash = 0xCBF29CE484222325ull;
    auto hashIn = [&themeHash](unsigned value) {
        themeHash ^= value;
        themeHash *= 0x100000001B3ull;
    };
    hashIn(static_cast<unsigned>(m_config.uiStyle));
    hashIn(m_config.uiGlass ? 1u : 0u);
    hashIn(static_cast<unsigned>(m_config.uiAccent));
    hashIn(static_cast<unsigned>(m_config.uiColorBackground));
    hashIn(static_cast<unsigned>(m_config.uiColorPanel));
    hashIn(static_cast<unsigned>(m_config.uiColorField));
    hashIn(static_cast<unsigned>(m_config.uiColorBorder));
    hashIn(static_cast<unsigned>(m_config.uiColorBorderStrong));
    hashIn(static_cast<unsigned>(m_config.uiColorText));
    hashIn(static_cast<unsigned>(m_config.uiColorMuted));
    hashIn(std::bit_cast<unsigned>(m_config.uiOpacity));
    hashIn(std::bit_cast<unsigned>(m_config.uiRounding));
    if (!themed || themeHash != themedHash) {
        ApplyAppearance(m_config, m_overlay.UiScale());
        themedHash = themeHash;
        themed = true;
    }

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float menuWidth = std::clamp(display.x - 60.0f, 600.0f, 756.0f);
    const float menuHeight = std::clamp(display.y - 120.0f, 480.0f, 1000.0f);

    static ImVec2 menuPos(-1.0f, -1.0f);
    static ImVec2 fittedDisplay(0.0f, 0.0f);
    if (menuPos.x < 0.0f || fittedDisplay.x != display.x || fittedDisplay.y != display.y) {
        fittedDisplay = display;
        menuPos = ImVec2((display.x - menuWidth) * 0.5f,
                         std::max((display.y - menuHeight) * 0.5f + 14.0f, 60.0f));
    }
    menuPos.x = std::clamp(menuPos.x, 0.0f, std::max(display.x - menuWidth, 0.0f));
    menuPos.y = std::clamp(menuPos.y, 56.0f, std::max(display.y - menuHeight, 56.0f));

    // Glass style adds a soft outer shadow under the rounded window so it lifts off the game.
    const bool glassLook = m_config.uiGlass || m_config.uiStyle == 3 || m_config.uiStyle == 2;
    if (glassLook) {
        ImDrawList* shadowDraw = ImGui::GetBackgroundDrawList();
        shadowDraw->AddRectFilled(ImVec2(menuPos.x - 6.0f, menuPos.y - 4.0f),
                                  ImVec2(menuPos.x + menuWidth + 6.0f, menuPos.y + menuHeight + 10.0f),
                                  IM_COL32(0, 0, 0, 70), 18.0f);
    }

    ImGui::SetNextWindowPos(menuPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(menuWidth, menuHeight), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, glassLook ? 14.0f : 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kWindowBg);
    ImGui::Begin("##mocha_menu", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    if (glassLook) {
        // Top sheen + hairline highlight: the glass read on a layered window.
        draw->AddRectFilled(origin, ImVec2(origin.x + menuWidth, origin.y + 60.0f),
                            IM_COL32(255, 255, 255, 9), 14.0f, ImDrawFlags_RoundCornersTop);
        draw->AddLine(ImVec2(origin.x + 14.0f, origin.y + 1.0f),
                      ImVec2(origin.x + menuWidth - 14.0f, origin.y + 1.0f),
                      IM_COL32(255, 255, 255, 36), 1.0f);
    }

    // Account name shown at the right of the header (reference: "Jano").
    std::string accountName = Narrow(m_config.userDisplayName);
    if (accountName.empty()) {
        for (const Entity& entity : m_game.Entities()) {
            if (entity.isLocal && !entity.name.empty()) {
                accountName = entity.name;
                break;
            }
        }
    }
    if (accountName.empty()) accountName = "guest";

    // ---- header: brand wordmark on the accent, two chips, account name, drag handle ----
    const float headerH = 40.0f;
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##header_drag", ImVec2(menuWidth, headerH));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        menuPos.x += ImGui::GetIO().MouseDelta.x;
        menuPos.y += ImGui::GetIO().MouseDelta.y;
    }
    const float textH = ImGui::GetTextLineHeight();
    draw->AddText(ImVec2(origin.x + 18.0f, origin.y + (headerH - textH) * 0.5f),
                  ImGui::GetColorU32(kAccentBright), "Mocha");
    auto chip = [&](float x, const char* text) {
        const ImVec2 size = ImGui::CalcTextSize(text);
        const ImVec2 a(x, origin.y + 11.0f);
        const ImVec2 b(x + size.x + 14.0f, origin.y + 11.0f + textH + 6.0f);
        draw->AddRectFilled(a, b, IM_COL32(255, 255, 255, 12), 9.0f);
        draw->AddText(ImVec2(x + 7.0f, a.y + 3.0f), ImGui::GetColorU32(kTextSecondary), text);
        return b.x + 6.0f;
    };
    float chipX = origin.x + 18.0f + ImGui::CalcTextSize("Mocha").x + 10.0f;
    chipX = chip(chipX, "Interface");
    chip(chipX, "Pro");
    {
        const ImVec2 nameSize = ImGui::CalcTextSize(accountName.c_str());
        draw->AddText(ImVec2(origin.x + menuWidth - 18.0f - nameSize.x,
                             origin.y + (headerH - textH) * 0.5f),
                      ImGui::GetColorU32(kTextBright), accountName.c_str());
    }

    // ---- tab row: the 8 tabs the reference recording shows ----
    static const char* const kTabs[] = {"Combat", "Visuals", "World", "Character",
                                        "Options", "Configs", "NPC", "Teams"};
    static const int kTabIcons[] = {7, 1, 3, 2, 8, 9, 10, 11};
    const int tabCount = static_cast<int>(std::size(kTabs));
    const float tabY = origin.y + headerH;
    const float tabH = 36.0f;
    float tabX = origin.x + 18.0f;
    for (int index = 0; index < tabCount; ++index) {
        const ImVec2 label = ImGui::CalcTextSize(kTabs[index]);
        const float w = 28.0f + label.x + 12.0f;
        ImGui::SetCursorScreenPos(ImVec2(tabX, tabY + 3.0f));
        ImGui::PushID(index);
        if (ImGui::InvisibleButton("##tab", ImVec2(w, tabH - 6.0f))) m_tab = index;
        ImGui::PopID();
        const bool active = m_tab == index;
        const bool hovered = ImGui::IsItemHovered();
        if (active) {
            draw->AddRectFilled(ImVec2(tabX, tabY + 3.0f), ImVec2(tabX + w, tabY + tabH - 3.0f),
                                IM_COL32(255, 255, 255, 14), 8.0f);
        }
        const ImU32 col =
            ImGui::GetColorU32(active ? kAccentBright : (hovered ? kTextPrimary : kTextSecondary));
        NavIcon(draw, ImVec2(tabX + 16.0f, tabY + tabH * 0.5f), kTabIcons[index], col);
        draw->AddText(ImVec2(tabX + 28.0f, tabY + (tabH - label.y) * 0.5f), col, kTabs[index]);
        tabX += w + 6.0f;
    }
    draw->AddLine(ImVec2(origin.x, tabY + tabH), ImVec2(origin.x + menuWidth, tabY + tabH),
                  ImGui::GetColorU32(kBorder), 1.0f);

    // ---- content ----
    const float contentTop = tabY + tabH + 10.0f;
    const float footerH = 28.0f;
    const float contentHeight = std::max(menuHeight - (contentTop - origin.y) - footerH, 60.0f);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 14.0f, contentTop));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::BeginChild("##content", ImVec2(menuWidth - 28.0f, contentHeight), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    switch (m_tab) {
        case 0: DrawCombatPanel(); break;
        case 1: DrawVisualsPanel(); break;
        case 2: DrawWorldPanel(); break;
        case 3: DrawCharacterPanel(); break;
        case 4: DrawSettingsPanel(); break;
        case 5: DrawConfigsPanel(); break;
        case 6: DrawNpcPanel(); break;
        case 7: DrawTeamsPanel(); break;
        default: DrawCombatPanel(); break;
    }
    ImGui::EndChild();

    // ---- footer: online count, community link, build ----
    const float footY = origin.y + menuHeight - footerH;
    draw->AddLine(ImVec2(origin.x, footY), ImVec2(origin.x + menuWidth, footY),
                  ImGui::GetColorU32(kBorder), 1.0f);
    {
        // Users running Mocha right now (presence worker), not the number of players in the
        // server. "-- online" until a presence endpoint answers.
        const int online = m_presence.Online();
        const std::string left = online >= 0 ? Fmt("%d online", online) : std::string("-- online");
        draw->AddText(ImVec2(origin.x + 18.0f, footY + 6.0f), ImGui::GetColorU32(kTextSecondary),
                      left.c_str());
        const std::string centre = "github.com/V2skype/Roblox-external";
        const ImVec2 centreSize = ImGui::CalcTextSize(centre.c_str());
        draw->AddText(ImVec2(origin.x + (menuWidth - centreSize.x) * 0.5f, footY + 6.0f),
                      ImGui::GetColorU32(kTextMuted), centre.c_str());
        const std::string version = std::string("Build: ") + BuildInfo::kVersion;
        const ImVec2 size = ImGui::CalcTextSize(version.c_str());
        draw->AddText(ImVec2(origin.x + menuWidth - 18.0f - size.x, footY + 6.0f),
                      ImGui::GetColorU32(kTextMuted), version.c_str());
    }

    ImGui::End();
    ImGui::PopStyleVar(3);

    // ---- top utility bar: 10 icon buttons, matching the reference recording ----
    {
        struct BarItem {
            const char* tip;
            int icon;
            bool* open;  // drawer toggle; nullptr = jump to a menu tab
            int tab;
        };
        BarItem items[10] = {
            {"Theme", 0, nullptr, 4},
            {"ESP Preview", 1, &m_espPreviewOpen, -1},
            {"Player List", 2, &m_playerListOpen, -1},
            {"Explorer", 3, &m_explorerOpen, -1},
            {"Remote Spy", 4, &m_remoteSpyOpen, -1},
            {"Output", 5, &m_outputOpen, -1},
            {"LuaU", 6, &m_luauOpen, -1},
            {"Options", 7, nullptr, 4},
            {"Music", 8, &m_musicOpen, -1},
            {"Combat", 9, nullptr, 0},
        };
        // The reference shows a small dot under icons 1-4 and 9-10.
        const bool hasDot[10] = {true, true, true, true, false, false, false, false, true, true};
        const float cell = 34.0f;
        const float barW = cell * 10.0f + 22.0f;
        const float barH = 40.0f;
        ImVec2 barPos(menuPos.x + (menuWidth - barW) * 0.5f, menuPos.y - barH - 8.0f);
        if (barPos.y < 4.0f) barPos.y = 4.0f;
        ImGui::SetNextWindowPos(barPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(barW, barH), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
        ImGui::Begin("##mocha_topbar", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoMove);
        ImGui::PopStyleColor();
        ImDrawList* barDraw = ImGui::GetWindowDrawList();
        for (int index = 0; index < 10; ++index) {
            ImGui::PushID(index);
            ImGui::SetCursorPos(ImVec2(6.0f + cell * static_cast<float>(index), 5.0f));
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##bar_item", ImVec2(cell - 4.0f, barH - 10.0f))) {
                if (items[index].open != nullptr) {
                    *items[index].open = !*items[index].open;
                } else {
                    m_menuOpen = true;
                    m_tab = items[index].tab;
                }
            }
            const bool hovered = ImGui::IsItemHovered();
            const bool active =
                items[index].open != nullptr ? *items[index].open : (m_menuOpen && m_tab == items[index].tab);
            if (hovered || (items[index].open != nullptr && active)) {
                barDraw->AddRectFilled(pos, ImVec2(pos.x + cell - 4.0f, pos.y + barH - 10.0f),
                                       ImGui::GetColorU32(hovered ? ImVec4(1, 1, 1, 0.07f)
                                                                  : kAccentSoft),
                                       9.0f);
            }
            BarIcon(barDraw, ImVec2(pos.x + (cell - 4.0f) * 0.5f, pos.y + (barH - 10.0f) * 0.5f - 1.0f),
                    items[index].icon,
                    ImGui::GetColorU32(active ? kAccentBright
                                              : (hovered ? kTextPrimary : kTextSecondary)));
            if (hasDot[index]) {
                barDraw->AddCircleFilled(ImVec2(pos.x + (cell - 4.0f) * 0.5f, pos.y + barH - 14.0f),
                                         1.6f, ImGui::GetColorU32(kTextBright));
            }
            if (hovered) ImGui::SetTooltip("%s", items[index].tip);
            ImGui::PopID();
        }
        ImGui::End();
        ImGui::PopStyleVar(3);
    }

    DrawTopBarDrawers(menuPos, menuWidth, display);
    DrawAimTestWindow(display);
}

void App::LogLine(const std::string& text) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "[%02u:%02u:%02u] [Mocha] ", t.wHour, t.wMinute, t.wSecond);
    m_log.push_back(std::string(stamp) + text);
    while (m_log.size() > 400) m_log.pop_front();
}

void App::DrawTopBarDrawers(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    // ---- ESP Preview drawer: the local R15 avatar drawn with the live ESP settings ----
    if (m_espPreviewOpen) {
        const float pw = 244.0f;
        const float ph = 380.0f;
        ImVec2 ppos(menuPos.x + menuWidth + 10.0f, menuPos.y + 70.0f);
        if (ppos.x + pw > display.x - 4.0f) ppos.x = std::max(display.x - pw - 4.0f, 4.0f);
        ImGui::SetNextWindowPos(ppos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(pw, ph), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
        ImGui::Begin("##esp_preview_window", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoMove);
        ImGui::PopStyleColor();
        ImDrawList* pdraw = ImGui::GetWindowDrawList();
        const ImVec2 wpos = ImGui::GetWindowPos();
        pdraw->AddText(ImVec2(wpos.x + 12.0f, wpos.y + 8.0f),
                       ImGui::GetColorU32(kAccentBright), "ESP");
        const ImVec2 espSize = ImGui::CalcTextSize("ESP");
        pdraw->AddText(ImVec2(wpos.x + 12.0f + espSize.x + 5.0f, wpos.y + 8.0f),
                       ImGui::GetColorU32(kTextMuted), "·");
        const float previewX = wpos.x + 12.0f + espSize.x + 14.0f;
        pdraw->AddText(ImVec2(previewX, wpos.y + 8.0f),
                       ImGui::GetColorU32(kTextSecondary), "Preview");
        {
            const ImVec2 previewSize = ImGui::CalcTextSize("Preview");
            const ImVec2 chipMin(previewX + previewSize.x + 8.0f, wpos.y + 7.0f);
            const ImVec2 chipMax(chipMin.x + 26.0f, chipMin.y + 16.0f);
            pdraw->AddRect(chipMin, chipMax, ImGui::GetColorU32(ImVec4(1, 1, 1, 0.16f)), 8.0f, 0, 1.0f);
            pdraw->AddRectFilled(chipMin, chipMax, ImGui::GetColorU32(ImVec4(1, 1, 1, 0.05f)), 8.0f);
            const ImVec2 chipText = ImGui::CalcTextSize("3D");
            pdraw->AddText(ImVec2((chipMin.x + chipMax.x - chipText.x) * 0.5f,
                                  (chipMin.y + chipMax.y - chipText.y) * 0.5f),
                           ImGui::GetColorU32(kTextSecondary), "3D");
        }
        ImGui::SetCursorScreenPos(ImVec2(wpos.x + pw - 32.0f, wpos.y + 4.0f));
        const ImVec2 closePos = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##esp_preview_close", ImVec2(22.0f, 22.0f))) {
            m_espPreviewOpen = false;
        }
        // Glyph is painted from the button's own position; ImGui::GetCursorScreenPos() after the
        // InvisibleButton points at the NEXT line (top-left of the panel), which used to draw the
        // cross under the title.
        pdraw->AddLine(ImVec2(closePos.x + 7.0f, closePos.y + 7.0f),
                       ImVec2(closePos.x + 13.0f, closePos.y + 13.0f),
                       ImGui::GetColorU32(kTextSecondary), 1.4f);
        pdraw->AddLine(ImVec2(closePos.x + 13.0f, closePos.y + 7.0f),
                       ImVec2(closePos.x + 7.0f, closePos.y + 13.0f),
                       ImGui::GetColorU32(kTextSecondary), 1.4f);
        const ImVec2 canvasPos(wpos.x + 12.0f, wpos.y + 34.0f);
        const ImVec2 canvasSize(pw - 24.0f, ph - 48.0f);
        pdraw->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
                             IM_COL32(0, 0, 0, 56), 8.0f);
        // Walking the character's children for the skin and the held tool is a handful of reads;
        // the preview only needs them current, not every frame, so they refresh at 0.66 Hz.
        if (m_lastLocalPreviewRead < 0.0 || m_elapsed - m_lastLocalPreviewRead > 1.5) {
            m_lastLocalPreviewRead = m_elapsed;
            m_previewColors = m_game.LocalAvatarColors();
            m_previewRig = m_game.LocalAvatarRig();
            m_previewTool = m_game.LocalToolName();
        }
        EspPreviewSkin skin;
        const AvatarColors& colours = m_previewColors;
        if (colours.known) {
            skin.fromLocal = true;
            skin.head = colours.head;
            skin.torso = colours.torso;
            skin.leftArm = colours.leftArm;
            skin.rightArm = colours.rightArm;
            skin.leftLeg = colours.leftLeg;
            skin.rightLeg = colours.rightLeg;
        }
        skin.rig = m_previewRig == AvatarRig::R6 ? EspPreviewRig::R6 : EspPreviewRig::R15;
        skin.weapon = m_previewTool;
        DrawEspPreview(pdraw, canvasPos.x, canvasPos.y, canvasSize.x, canvasSize.y, m_config, skin);
        ImGui::End();
        ImGui::PopStyleVar(3);
    }

    // ---- Player List drawer ----
    if (m_playerListOpen) {
        const float lw = 420.0f;
        ImVec2 lpos(menuPos.x - lw - 10.0f, menuPos.y + 70.0f);
        if (lpos.x < 4.0f) lpos.x = std::min(menuPos.x + menuWidth + 10.0f, display.x - lw - 4.0f);
        lpos.x = std::max(lpos.x, 4.0f);
        ImGui::SetNextWindowPos(lpos, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(lw, 430.0f), ImGuiCond_FirstUseEver);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
        if (ImGui::Begin("Player List###player_list_window", &m_playerListOpen,
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
            m_players.DrawContent(m_game, m_friends);
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    DrawExplorerWindow(menuPos, menuWidth, display);
    DrawRemoteSpyWindow(menuPos, menuWidth, display);
    DrawOutputWindow(menuPos, menuWidth, display);
    DrawLuauWindow(menuPos, menuWidth, display);
    DrawMusicWindow(menuPos, menuWidth, display);
}

void App::DrawExplorerWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    if (!m_explorerOpen) return;
    const float w = 430.0f;
    const float h = 480.0f;
    ImVec2 pos(menuPos.x - w - 10.0f, menuPos.y + 70.0f);
    if (pos.x < 4.0f) pos.x = std::min(menuPos.x + menuWidth + 10.0f, display.x - w - 4.0f);
    pos.x = std::max(pos.x, 4.0f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("Explorer###explorer_window", &m_explorerOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        const GameStatus& game = m_game.Status();
        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 78.0f, 80.0f));
        ImGui::InputTextWithHint("##ex_search", "Search Instances", m_explorerSearch,
                                 sizeof(m_explorerSearch));
        ImGui::SameLine();
        if (ImGui::Button(m_explorerPause ? "Resume" : "Pause", ImVec2(64.0f, 0.0f))) {
            m_explorerPause = !m_explorerPause;
        }
        ImGui::TextColored(kAccentBright, "Instances");
        ImGui::BeginChild("##ex_list", ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.56f),
                          ImGuiChildFlags_Borders);
        struct ExRow {
            const char* cls;
            std::string name;
            uintptr_t address;
        };
        std::vector<ExRow> rows;
        if (game.resolved) {
            rows.push_back({"DataModel", game.dataModelName.empty() ? "Game" : game.dataModelName,
                            game.dataModel});
            rows.push_back({"Workspace", game.workspaceName.empty() ? "Workspace" : game.workspaceName,
                            game.workspace});
            rows.push_back({"Camera", game.cameraName.empty() ? "Camera" : game.cameraName,
                            game.camera});
            if (game.humanoid != 0) {
                rows.push_back({"Humanoid", game.subjectName.empty() ? "Humanoid" : game.subjectName,
                                game.humanoid});
            }
        }
        int shown = 0;
        for (const ExRow& row : rows) {
            if (m_explorerSearch[0] != '\0' &&
                row.cls != std::string(m_explorerSearch) && row.name != std::string(m_explorerSearch)) {
                continue;
            }
            ++shown;
            const std::string label = Fmt("%s  (%s)   0x%llX", row.cls, row.name.c_str(),
                                          static_cast<unsigned long long>(row.address));
            if (ImGui::Selectable(label.c_str(), false)) {
                static char selected[160];
                std::snprintf(selected, sizeof(selected), "%s", label.c_str());
                m_explorerSearch[0] = '\0';
            }
        }
        if (shown == 0) {
            ImGui::TextColored(kTextMuted,
                               game.resolved ? "No matching instances" : "Waiting for the game chain");
        }
        ImGui::EndChild();
        ImGui::TextColored(kAccentBright, "Properties");
        ImGui::BeginChild("##ex_props", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        if (!game.resolved) {
            ImGui::TextColored(kTextMuted, "Select an instance");
        } else {
            ImGui::TextDisabled("DataModel  0x%llX", static_cast<unsigned long long>(game.dataModel));
            ImGui::TextDisabled("Workspace  0x%llX", static_cast<unsigned long long>(game.workspace));
            ImGui::TextDisabled("Camera     0x%llX", static_cast<unsigned long long>(game.camera));
            ImGui::TextDisabled("Character  %d tracked", game.characterCount);
        }
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void App::DrawRemoteSpyWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    if (!m_remoteSpyOpen) return;
    const float w = 470.0f;
    const float h = 420.0f;
    ImVec2 pos(menuPos.x - w - 40.0f, menuPos.y + 120.0f);
    if (pos.x < 4.0f) pos.x = std::min(menuPos.x + menuWidth + 10.0f, display.x - w - 4.0f);
    pos.x = std::max(pos.x, 4.0f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("Remote Spy###remote_spy_window", &m_remoteSpyOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::Button(m_remoteSpyRecording ? "Stop" : "Record", ImVec2(76.0f, 0.0f))) {
            m_remoteSpyRecording = !m_remoteSpyRecording;
            LogLine(m_remoteSpyRecording ? "Remote Spy recording armed (no capture backend)"
                                         : "Remote Spy recording stopped");
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear", ImVec2(64.0f, 0.0f))) m_remoteSpyFilter[0] = '\0';
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##rs_search", "Search remote...", m_remoteSpyFilter,
                                 sizeof(m_remoteSpyFilter));
        ImGui::BeginChild("##rs_list", ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.6f),
                          ImGuiChildFlags_Borders);
        ImGui::TextColored(kTextMuted,
                           m_remoteSpyRecording ? "No remote calls captured"
                                                : "Press Record to start");
        ImGui::EndChild();
        ImGui::BeginChild("##rs_inspect", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        ImGui::TextColored(kTextMuted, "Select a remote call to inspect");
        ImGui::TextDisabled("Remote Spy has no native capture backend in this external build.");
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void App::DrawOutputWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    if (!m_outputOpen) return;
    const float w = std::max(menuWidth - 80.0f, 420.0f);
    const float h = 210.0f;
    ImVec2 pos(menuPos.x + (menuWidth - w) * 0.5f, display.y - h - 60.0f);
    pos.x = std::clamp(pos.x, 4.0f, std::max(display.x - w - 4.0f, 4.0f));
    pos.y = std::clamp(pos.y, 4.0f, std::max(display.y - h - 4.0f, 4.0f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("Output###output_window", &m_outputOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::Button("Copy", ImVec2(58.0f, 0.0f))) {
            std::string all;
            for (const std::string& line : m_log) all += line + "\n";
            ImGui::SetClipboardText(all.c_str());
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear", ImVec2(58.0f, 0.0f))) m_log.clear();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##out_filter", "Filter", m_outputFilter, sizeof(m_outputFilter));
        ImGui::BeginChild("##out_log", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        std::string filter = m_outputFilter;
        std::transform(filter.begin(), filter.end(), filter.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const std::string& line : m_log) {
            if (!filter.empty()) {
                std::string lower = line;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower.find(filter) == std::string::npos) continue;
            }
            ImGui::TextUnformatted(line.c_str());
        }
        if (m_log.empty()) ImGui::TextColored(kTextMuted, "[Mocha] output ready");
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void App::DrawLuauWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    if (!m_luauOpen) return;
    const float w = std::min(std::max(menuWidth - 60.0f, 460.0f), display.x - 20.0f);
    const float h = std::min(std::max(display.y - 200.0f, 380.0f), 620.0f);
    ImVec2 pos(menuPos.x + 30.0f, menuPos.y + 40.0f);
    pos.x = std::clamp(pos.x, 4.0f, std::max(display.x - w - 4.0f, 4.0f));
    pos.y = std::clamp(pos.y, 4.0f, std::max(display.y - h - 4.0f, 4.0f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("LuaU###luau_window", &m_luauOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        static const char* const kLuauTabs[] = {"Luau", "Scripts", "Strings"};
        if (ImGui::BeginTabBar("##luau_tabs")) {
            for (int t = 0; t < 3; ++t) {
                if (ImGui::BeginTabItem(kLuauTabs[t])) {
                    m_luauTab = t;
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        if (m_luauTab == 0) {
            ImGui::BeginChild("##luau_rail", ImVec2(120.0f, 220.0f), ImGuiChildFlags_Borders);
            ImGui::TextColored(kTextSecondary, "Documents");
            ImGui::TextDisabled("untitled.lua");
            ImGui::TextColored(kTextSecondary, "Scripts");
            ImGui::TextDisabled("(empty)");
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("##luau_editor", ImVec2(0.0f, 220.0f), ImGuiChildFlags_Borders);
            ImGui::TextColored(kAccentBright, "untitled.lua");
            ImGui::InputTextMultiline("##luau_code", m_luauScript, sizeof(m_luauScript),
                                      ImVec2(-1.0f, -32.0f));
            if (ImGui::Button("Execute", ImVec2(88.0f, 0.0f))) {
                LogLine("LuaU Execute pressed: no Luau runtime attached in the external build");
            }
            ImGui::SameLine();
            ImGui::TextColored(kTextMuted, "no Luau runtime attached");
            ImGui::EndChild();
        } else if (m_luauTab == 1) {
            ImGui::TextColored(kTextMuted, "No scripts loaded");
        } else {
            ImGui::SetNextItemWidth(200.0f);
            ImGui::InputTextWithHint("##str_search", "Search strings", m_luauFilter,
                                     sizeof(m_luauFilter));
            ImGui::TextColored(kTextMuted, "No strings scanned yet");
        }
        ImGui::Separator();
        ImGui::TextColored(kAccentBright, "Output");
        ImGui::BeginChild("##luau_output", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        if (m_log.empty()) ImGui::TextColored(kTextMuted, "[Mocha] output ready");
        for (std::size_t i = m_log.size() > 16 ? m_log.size() - 16 : 0; i < m_log.size(); ++i) {
            ImGui::TextUnformatted(m_log[i].c_str());
        }
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void App::DrawMusicWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display) {
    if (!m_musicOpen) return;
    const float w = 190.0f;
    const float h = 96.0f;
    ImVec2 pos(menuPos.x + menuWidth + 10.0f, menuPos.y + 70.0f);
    if (pos.x + w > display.x - 4.0f) pos.x = std::max(display.x - w - 4.0f, 4.0f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("Music###music_window", &m_musicOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextColored(kTextSecondary, "Not playing");
        ImGui::TextColored(kTextMuted, "Play something...");
        ImGui::TextDisabled("No music source configured");
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void App::DrawAimTestWindow(const ImVec2& display) {
    if (!m_aimTestOpen) return;
    ImVec2 pos((display.x - 560.0f) * 0.5f, (display.y - 680.0f) * 0.5f);
    pos.x = std::clamp(pos.x, 4.0f, std::max(display.x - 564.0f, 4.0f));
    pos.y = std::clamp(pos.y, 4.0f, std::max(display.y - 684.0f, 4.0f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(560.0f, 640.0f), ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPanelBg);
    if (ImGui::Begin("Humanizer / Aim Test###aim_test_window", &m_aimTestOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        DrawAimAdvancedPage();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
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
    std::string accountName = Narrow(m_config.userDisplayName);
    if (accountName.empty()) accountName = localName;

    const int seconds = static_cast<int>(m_elapsed);
    char fpsText[32];
    char sessionText[32];
    char memText[32];
    std::snprintf(fpsText, sizeof(fpsText), "%d FPS", static_cast<int>(std::lround(m_fps)));
    std::snprintf(sessionText, sizeof(sessionText), "%02d:%02d:%02d", (seconds / 3600) % 100,
                  (seconds / 60) % 60, seconds % 60);
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        std::snprintf(memText, sizeof(memText), "%.0f MB",
                      static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0));
    } else {
        std::snprintf(memText, sizeof(memText), "-- MB");
    }

    int online = 0;
    for (const Entity& entity : m_game.Entities()) {
        if (entity.valid && !m_game.IsSelf(entity)) ++online;
    }

    const float margin = 14.0f;
    const float pillHeight = 30.0f;
    const float textHeight = ImGui::GetTextLineHeight();
    const float padX = 10.0f;
    const float dividerGap = 8.0f;
    auto divider = [&](float x, float y) {
        draw->AddLine(ImVec2(x, y + 7.0f), ImVec2(x, y + pillHeight - 7.0f),
                      ImGui::GetColorU32(kBorderStrong), 1.0f);
    };

    // ---- Mocha session bar (top-left, reference layout): a translucent dark pill holding
    // [Hotkeys] [logo] [FPS] [frame MS] [session timer] [online users] [account + avatar]. ----
    const int onlineUsers = m_presence.Online();
    const float frameMs = m_fps > 0.01f ? 1000.0f / m_fps : 0.0f;
    char msText[32];
    std::snprintf(msText, sizeof(msText), "%.0f MS", frameMs);
    char onlineText[48];
    if (onlineUsers >= 0) {
        std::snprintf(onlineText, sizeof(onlineText), "%d online", onlineUsers);
    } else {
        std::snprintf(onlineText, sizeof(onlineText), "-- online");
    }
    const float glassAlpha = std::clamp(m_config.uiOpacity, 0.35f, 1.0f);
    const ImU32 glassFill = IM_COL32(0x14, 0x13, 0x1A, static_cast<int>(210.0f * glassAlpha));
    const ImU32 glassEdge = IM_COL32(255, 255, 255, 26);
    const ImU32 glassSheen = IM_COL32(255, 255, 255, 10);
    const float barH = 32.0f;
    const float barRadius = 10.0f;
    {
        const ImVec2 hotSize = ImGui::CalcTextSize("Hotkeys");
        const ImVec2 fpsSize = ImGui::CalcTextSize(fpsText);
        const ImVec2 msSize = ImGui::CalcTextSize(msText);
        const ImVec2 sesSize = ImGui::CalcTextSize(sessionText);
        const ImVec2 onlineSize = ImGui::CalcTextSize(onlineText);
        const ImVec2 nameSize = ImGui::CalcTextSize(accountName.c_str());
        const float segGap = 14.0f;
        const float iconW = 15.0f;
        const float barW = padX + iconW + 6.0f + hotSize.x + segGap + 22.0f + segGap + iconW + 6.0f +
                           fpsSize.x + segGap + iconW + 6.0f + msSize.x + segGap + iconW + 6.0f +
                           sesSize.x + segGap + iconW + 6.0f + onlineSize.x + segGap + iconW + 6.0f +
                           nameSize.x + 8.0f + 22.0f + padX;
        const ImVec2 barMin(margin, margin);
        const ImVec2 barMax(barMin.x + barW, barMin.y + barH);
        draw->AddRectFilled(barMin, barMax, glassFill, barRadius);
        // Top sheen + hairline edge: the glass read on a layered window.
        draw->AddRectFilled(barMin, ImVec2(barMax.x, barMin.y + barH * 0.45f), glassSheen, barRadius,
                            ImDrawFlags_RoundCornersTop);
        draw->AddRect(barMin, barMax, glassEdge, barRadius, 0, 1.0f);
        const float midY = margin + barH * 0.5f;
        const float ty = midY - textHeight * 0.5f;
        float x = barMin.x + padX;
        const ImU32 accent = ImGui::GetColorU32(kAccentBright);
        const ImU32 bright = ImGui::GetColorU32(kTextBright);
        const ImU32 primary = ImGui::GetColorU32(kTextPrimary);
        // list icon
        for (int row = 0; row < 3; ++row) {
            const float ly = midY - 5.0f + row * 5.0f;
            draw->AddCircleFilled(ImVec2(x + 2.0f, ly), 1.2f, accent);
            draw->AddLine(ImVec2(x + 6.0f, ly), ImVec2(x + iconW, ly), accent, 1.6f);
        }
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), primary, "Hotkeys");
        x += hotSize.x + segGap;
        DrawBrandMark(draw, ImVec2(x + 11.0f, midY), 22.0f, IM_COL32(255, 255, 255, 255), SealTexture(),
                      m_seal.Width(), m_seal.Height());
        x += 22.0f + segGap;
        // signal/fps icon
        draw->AddLine(ImVec2(x + 1.0f, midY + 4.0f), ImVec2(x + 1.0f, midY + 1.0f), accent, 2.0f);
        draw->AddLine(ImVec2(x + 5.0f, midY + 4.0f), ImVec2(x + 5.0f, midY - 2.0f), accent, 2.0f);
        draw->AddLine(ImVec2(x + 9.0f, midY + 4.0f), ImVec2(x + 9.0f, midY - 5.0f), accent, 2.0f);
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), bright, fpsText);
        x += fpsSize.x + segGap;
        // latency/frame icon (three steps, like the reference)
        draw->AddLine(ImVec2(x + 1.0f, midY + 4.0f), ImVec2(x + 1.0f, midY + 1.0f), accent, 2.0f);
        draw->AddLine(ImVec2(x + 5.0f, midY + 4.0f), ImVec2(x + 5.0f, midY - 1.0f), accent, 2.0f);
        draw->AddLine(ImVec2(x + 9.0f, midY + 4.0f), ImVec2(x + 9.0f, midY - 4.0f), accent, 2.0f);
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), bright, msText);
        x += msSize.x + segGap;
        // clock icon
        draw->AddCircle(ImVec2(x + 6.0f, midY), 5.5f, accent, 0, 1.5f);
        draw->AddLine(ImVec2(x + 6.0f, midY), ImVec2(x + 6.0f, midY - 3.0f), accent, 1.4f);
        draw->AddLine(ImVec2(x + 6.0f, midY), ImVec2(x + 8.5f, midY + 1.5f), accent, 1.4f);
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), bright, sessionText);
        x += sesSize.x + segGap;
        // globe icon for the online count (people running Mocha right now)
        draw->AddCircle(ImVec2(x + 6.0f, midY), 5.5f, accent, 0, 1.4f);
        draw->AddLine(ImVec2(x + 0.8f, midY), ImVec2(x + 11.2f, midY), accent, 1.2f);
        draw->AddLine(ImVec2(x + 6.0f, midY - 5.2f), ImVec2(x + 6.0f, midY + 5.2f), accent, 1.2f);
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), primary, onlineText);
        x += onlineSize.x + segGap;
        // person icon + account name
        draw->AddCircleFilled(ImVec2(x + 5.0f, midY - 3.5f), 2.8f, primary);
        draw->AddCircleFilled(ImVec2(x + 5.0f, midY + 5.0f), 4.6f, primary);
        draw->AddRectFilled(ImVec2(x - 1.0f, midY + 5.0f), ImVec2(x + 11.0f, midY + 6.2f), glassFill);
        x += iconW + 6.0f;
        draw->AddText(ImVec2(x, ty), bright, accountName.c_str());
        x += nameSize.x + 8.0f;
        draw->AddCircleFilled(ImVec2(x + 9.0f, midY), 9.0f, accent);
        char initial[2] = {static_cast<char>(std::toupper(static_cast<unsigned char>(accountName[0]))),
                           '\0'};
        const ImVec2 initSize = ImGui::CalcTextSize(initial);
        draw->AddText(ImVec2(x + 9.0f - initSize.x * 0.5f, midY - initSize.y * 0.5f),
                      IM_COL32(255, 255, 255, 255), initial);
    }
    const float sessionTop = margin + barH;

    // ---- keybind chips under the session bar: a rounded key pill then the feature pill, the
    // reference's `Xbutton1 | Aimbot` rows, wrapping into columns when a row fills up. ----
    if (m_config.hudShowBinds && m_config.hudKeybindList) {
        struct BindRow {
            const char* name;
            int vk;
            bool on;
        };
        const BindRow rows[] = {
            {"Aimbot", m_config.aimKey, m_config.aimEnabled && m_config.aimMode != 2},
            {"Silent Aim", m_config.aimKey, m_config.aimMode == 2},
            {"Trigger Bot", m_config.triggerKey, m_config.triggerEnabled},
            {"ESP", m_config.espKey, m_config.espEnabled},
            {"Speed", m_config.speedKey, m_config.speedEnabled},
            {"Fly", m_config.flyKey, m_config.flyEnabled},
            {"Jump", m_config.jumpKey, m_config.jumpEnabled},
            {"No-Clip", m_config.noclipKey, m_config.noclipEnabled},
            {"Freecam", m_config.freecamKey, m_config.freecamEnabled},
        };
        const ImU32 bright = ImGui::GetColorU32(kTextBright);
        const ImU32 primary = ImGui::GetColorU32(kTextPrimary);
        const float chipH = 21.0f;
        float chipX = margin;
        float chipY = sessionTop + 7.0f;
        const float rowLimit = std::min(ImGui::GetIO().DisplaySize.x * 0.55f, 520.0f);
        int shown = 0;
        for (const BindRow& row : rows) {
            if (!row.on) continue;
            if (shown >= 8) break;
            ++shown;
            const std::string key = ChipLabel(row.vk);
            const ImVec2 keySize = ImGui::CalcTextSize(key.c_str());
            const ImVec2 nameSize = ImGui::CalcTextSize(row.name);
            const float keyW = std::max(keySize.x + 16.0f, 30.0f);
            const float nameW = nameSize.x + 18.0f;
            const float total = keyW + 5.0f + nameW;
            if (chipX + total > margin + rowLimit && chipX > margin) {
                chipX = margin;
                chipY += chipH + 5.0f;
            }
            const float textY = chipY + (chipH - textHeight) * 0.5f;
            // key pill
            const ImVec2 keyMin(chipX, chipY);
            const ImVec2 keyMax(chipX + keyW, chipY + chipH);
            draw->AddRectFilled(keyMin, keyMax, glassFill, 6.0f);
            draw->AddRect(keyMin, keyMax, glassEdge, 6.0f, 0, 1.0f);
            draw->AddText(ImVec2(keyMin.x + (keyW - keySize.x) * 0.5f, textY), bright, key.c_str());
            // feature pill
            const ImVec2 nameMin(chipX + keyW + 5.0f, chipY);
            const ImVec2 nameMax(nameMin.x + nameW, chipY + chipH);
            draw->AddRectFilled(nameMin, nameMax, glassFill, 6.0f);
            draw->AddRect(nameMin, nameMax, glassEdge, 6.0f, 0, 1.0f);
            draw->AddText(ImVec2(nameMin.x + 9.0f, textY), primary, row.name);
            chipX += total + 6.0f;
        }
    }

    // ---- array list (top-right): FPS / Min / Max / AVG ----
    if (m_config.hudArrayList) {
        if (m_fps > 1.0f) {
            if (m_hudFpsMin <= 0.0f || m_fps < m_hudFpsMin) m_hudFpsMin = m_fps;
            if (m_fps > m_hudFpsMax) m_hudFpsMax = m_fps;
            m_hudFpsSum += m_fps;
            ++m_hudFpsFrames;
        }
        if (m_elapsed - m_hudLastSample >= 1.0) {
            m_hudLastSample = m_elapsed;
            m_hudFpsMin = m_hudFpsMax = 0.0f;
            m_hudFpsSum = 0.0;
            m_hudFpsFrames = 0;
        }
        const float avg = m_hudFpsFrames > 0 ? static_cast<float>(m_hudFpsSum / m_hudFpsFrames)
                                             : m_fps;
        char fpsLine[32], minLine[32], maxLine[32], avgLine[32];
        std::snprintf(fpsLine, sizeof(fpsLine), "FPS %d", static_cast<int>(std::lround(m_fps)));
        std::snprintf(minLine, sizeof(minLine), "Min %d",
                      static_cast<int>(std::lround(m_hudFpsMin > 0 ? m_hudFpsMin : m_fps)));
        std::snprintf(maxLine, sizeof(maxLine), "Max %d",
                      static_cast<int>(std::lround(m_hudFpsMax > 0 ? m_hudFpsMax : m_fps)));
        std::snprintf(avgLine, sizeof(avgLine), "AVG %d", static_cast<int>(std::lround(avg)));
        const char* parts[4] = {fpsLine, minLine, maxLine, avgLine};
        const float w = 14.0f + ImGui::CalcTextSize(fpsLine).x + 12.0f +
                        ImGui::CalcTextSize(minLine).x + 12.0f + ImGui::CalcTextSize(maxLine).x +
                        12.0f + ImGui::CalcTextSize(avgLine).x + 14.0f;
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const ImVec2 barMin(display.x - margin - w, margin);
        const ImVec2 barMax(display.x - margin, margin + 26.0f);
        draw->AddRectFilled(barMin, barMax, ImGui::GetColorU32(kPanelBg), 7.0f);
        draw->AddRect(barMin, barMax, ImGui::GetColorU32(kBorder), 7.0f, 0, 1.0f);
        float x = barMin.x + 14.0f;
        for (int i = 0; i < 4; ++i) {
            draw->AddText(ImVec2(x, barMin.y + 5.0f),
                          ImGui::GetColorU32(i == 0 ? kAccentBright : kTextPrimary), parts[i]);
            x += ImGui::CalcTextSize(parts[i]).x + 12.0f;
        }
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

    if (!target.memoryViaKernel) {
        Row("Syscalls", m_game.SyscallsActive() ? kGood : kWarn, m_game.SyscallStatus().c_str());
        if (m_game.SyscallsActive()) {
            Row("Syscall writes", kGood,
                Fmt("%lu through the stub page", m_game.SyscallWrites()).c_str());
        }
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

// Brand mark from assets, decoded with its own colours (the mark is coloured art on transparency,
// not an ink stamp). Returns 0 when the asset is missing or the device is not ready yet.
ImTextureID App::SealTexture() {
    ID3D11Device* device = m_overlay.Device();
    if (device == nullptr) return 0;
    const std::wstring path = Figure::SealPath();
    if (path.empty()) return 0;
    m_seal.EnsureLoaded(device, path, false);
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

// Combat -> Advanced page: the mouse humanizer, the quick aim test and the state block. These
// panels used to sit under the old Aimbot tab; their bodies are unchanged.
void App::DrawAimAdvancedPage() {
    const GameStatus& game = m_game.Status();
    BeginPanel("##humanizer_panel", "Humanizer (mouse mode)");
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

    BeginPanel("##aimtest_panel", "Quick Aim Test");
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

    BeginPanel("##aim_state_panel", "State");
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

// Options -> dressing panels (bottom-right character figure, hit feedback, autoclicker). Moved
// out of the old Visuals tab when the shell became Matcha's 8-tab layout; bodies unchanged.
void App::DrawDressingPanel() {
    BeginPanel("##figure_panel", "Character Figure");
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
    BeginPanel("##feedback_panel", "Feedback");
    VoltToggle("Hit marker", &m_config.hitmarkerEnabled);
    VoltSliderFloat("Marker scale", &m_config.hitmarkerScale, 0.25f, 4.0f, "%.2fx");
    VoltToggle("Notifications", &m_config.notificationsEnabled);
    VoltSliderFloat("Toast duration", &m_config.notificationsDuration, 0.5f, 10.0f, "%.1f s");
    VoltToggle("Hit sound", &m_config.hitsoundEnabled);
    VoltSliderFloat("Hit volume", &m_config.hitsoundVolume, 0.0f, 1.0f, "%.2f");
    VoltToggle("Kill sound", &m_config.killsoundEnabled);
    ToggleSwatch("Bullet tracers", &m_config.silentTracers, &m_config.silentTracerColor);
    VoltSliderFloat("Tracer thickness", &m_config.silentTracerThickness, 1.0f, 6.0f, "%.1f px");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("Empty paths play a built-in click. Set hitsound_path / killsound_path in the "
                       "ini to use a WAV file; the device volume is raised only while that file plays.");
    ImGui::PopStyleColor();
    EndPanel();

    BeginPanel("##clicker_panel", "Autoclicker");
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
}

// Combat tab (Matcha): left column Aimbot / Prediction / Smoothness / FOV (+ Advanced, which keeps
// the humanizer, aim test and state panels reachable), right column Silent Aim / Prediction /
// FOV with the Trigger Bot card under Silent Aim.
void App::DrawCombatPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canRead =
        target.CanRead() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.5f, 220.0f);

    // Hit Part list from the reference recording: Head, Body, Left Leg, Right Leg, Left Arm,
    // Right Arm, Closest Part, Part Percentage. Mapped onto parts.hpp indices (7 = closest to the
    // cursor, 9 = the weighted Head/Body/Legs/Arms roll).
    static const char* const kParts[] = {"Head", "Body", "Left Leg", "Right Leg",
                                         "Left Arm", "Right Arm", "Closest Part",
                                         "Part Percentage"};
    static const int kPartIndex[] = {0, 1, 5, 6, 3, 4, 7, 9};
    auto partCombo = [&](const char* label, int* store) {
        int sel = 6;
        for (int i = 0; i < 8; ++i) {
            if (kPartIndex[i] == *store) sel = i;
        }
        if (MatchaCombo(label, kParts, 8, &sel)) *store = kPartIndex[sel];
    };

    ImGui::BeginChild("##combat_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        static const char* const kLeftTabs[] = {"Aimbot", "Prediction", "Smoothness", "FOV"};
        SubTabBar(kLeftTabs, 4, &m_combatSub[0]);
        switch (m_combatSub[0]) {
            case 0: {  // Aimbot
                BeginPanel("##aim_card", "");
                MatchaToggleKey("Enabled", &m_config.aimEnabled, m_config.aimKey);
                if (m_config.aimEnabled && m_config.aimMode != 2 && !canRead) {
                    ImGui::TextColored(kWarn,
                                       "Aimbot armed: moves stay idle until the game chain resolves.");
                }
                VoltToggle("Team Check", &m_config.aimTeamCheck);
                VoltToggle("Visible Check", &m_config.aimVisCheck);
                VoltToggle("Health Check", &m_config.aimHealthCheck);
                VoltToggle("Sticky Aim", &m_config.aimSticky);
                VoltSliderFloat("Distance", &m_config.aimMaxDistance, 20.0f, 3000.0f, "%.0f");
                VoltSliderFloat("Sensitivity", &m_config.aimSensitivity, 0.05f, 1.50f, "%.2f");
                partCombo("Hit Part", &m_config.aimTargetPart);
                {
                    static const char* const kAimTypes[] = {"Mouse", "Memory"};
                    int aimType = m_config.aimMode == 1 ? 1 : 0;
                    // aimMode 2 is Silent Aim's own Enabled switch; selecting an Aim Type while
                    // silent aim is armed must not turn it off behind the user's back.
                    if (MatchaCombo("Aim Type", kAimTypes, 2, &aimType) && m_config.aimMode != 2) {
                        m_config.aimMode = aimType;
                    }
                }
                ToggleHelp("Rage Method", &m_config.rageMethod);
                {
                    // The reference always shows the Type dropdown under Rage Method, even when
                    // the switch is off.
                    static const char* const kRageTypes[] = {"Camera Teleport",
                                                             "Character Teleport"};
                    int rage = std::clamp(m_config.rageType, 0, 1);
                    if (MatchaCombo("Type", kRageTypes, 2, &rage)) m_config.rageType = rage;
                }
                if (m_config.rageMethod) {
                    WarnNote("Rage Method has no resolved write path on this build; it stays idle.");
                }
                // Kept from our build (not in the reference video): humanizer + quick aim test.
                if (ImGui::Button("Humanizer / Aim Test...", ImVec2(-1.0f, 0.0f))) {
                    m_aimTestOpen = true;
                }
                EndPanel();

                BeginPanel("##aim_misc_card", "Misc");
                VoltToggle("Resolver", &m_config.aimResolver);
                EndPanel();
                break;
            }
            case 1: {  // Prediction
                BeginPanel("##aim_predict_card", "");
                ToggleHelp("Enabled", &m_config.aimPredictOn);
                VoltSliderFloat("X (Division)", &m_config.aimPredictX, 0.0f, 10.0f, "%.2f");
                VoltSliderFloat("Y (Division)", &m_config.aimPredictY, 0.0f, 10.0f, "%.2f");
                EndPanel();
                BeginPanel("##aim_predict_misc_card", "Misc");
                VoltToggle("Resolver", &m_config.aimPredictResolver);
                EndPanel();
                break;
            }
            case 2: {  // Smoothness
                BeginPanel("##aim_smooth_card", "");
                // Reference order: the two division sliders, then Enabled, then Resolver.
                VoltSliderFloat("Smoothness X (Division)", &m_config.aimSmooth, 1.0f, 20.0f,
                                "%.1f");
                VoltSliderFloat("Smoothness Y (Division)", &m_config.aimSmoothY, 1.0f, 20.0f,
                                "%.1f");
                ToggleHelp("Enabled", &m_config.aimSmoothOn);
                VoltToggle("Resolver", &m_config.aimSmoothResolver);
                EndPanel();
                break;
            }
            default: {  // FOV
                BeginPanel("##aim_fov_card", "FOV");
                ToggleSwatch("Enabled", &m_config.aimFovCircle, &m_config.aimFovColor,
                             &m_config.aimFovColor2);
                VoltToggle("Glow", &m_config.aimFovGlow);
                VoltToggle("Filled", &m_config.aimFovFilled);
                VoltSliderFloat("Size", &m_config.aimFov, 20.0f, 1000.0f, "%.0f");
                {
                    static const char* const kStyles[] = {"Smooth"};
                    int style = 0;
                    MatchaCombo("Style", kStyles, 1, &style);
                }
                EndPanel();

                BeginPanel("##aim_fov_misc_card", "Misc");
                VoltToggle("Resolver", &m_config.aimFovResolver);
                EndPanel();
                break;
            }
        }
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##combat_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        static const char* const kRightTabs[] = {"Silent Aim", "Prediction", "FOV"};
        SubTabBar(kRightTabs, 3, &m_combatSub[1]);
        switch (m_combatSub[1]) {
            case 0: {  // Silent Aim + Trigger Bot
                BeginPanel("##silent_card", "");
                bool silent = m_config.aimMode == 2;
                if (MatchaToggleKey("Enabled", &silent, m_config.aimKey)) {
                    m_config.aimMode = silent ? 2 : 0;
                }
                if (silent && !canRead) {
                    ImGui::TextColored(kWarn,
                                       "Silent aim armed: writes stay idle until the game chain "
                                       "resolves.");
                }
                VoltToggle("Team Check", &m_config.silentTeamCheck);
                VoltToggle("Visible Check", &m_config.silentVisCheck);
                VoltToggle("Health Check", &m_config.silentHealthCheck);
                VoltToggle("Sticky Aim", &m_config.silentSticky);
                VoltToggle("Hit Chance", &m_config.silentHitChanceOn);
                if (m_config.silentHitChanceOn) {
                    // Matcha's Hit Chance block: the share of shots that stay exactly on the picked
                    // part, and the degree range a deviated shot is turned by.
                    VoltSliderFloat("Chance", &m_config.silentHitChance, 0.0f, 100.0f, "%.0f");
                    VoltSliderFloat("Min Spread", &m_config.silentSpreadMin, 0.0f, 10.0f, "%.1f");
                    VoltSliderFloat("Max Spread", &m_config.silentSpreadMax, 0.0f, 20.0f, "%.1f");
                }
                VoltSliderFloat("Distance", &m_config.silentDistance, 20.0f, 3000.0f, "%.0f");
                partCombo("Hit Part", &m_config.aimTargetPart);
                if (m_config.aimTargetPart == 9) {
                    // The four weights the weighted picker draws from; only meaningful for
                    // "Part Percentage".
                    VoltSliderFloat("Head %", &m_config.silentPartChance[0], 0.0f, 100.0f, "%.0f");
                    VoltSliderFloat("Body %", &m_config.silentPartChance[1], 0.0f, 100.0f, "%.0f");
                    VoltSliderFloat("Legs %", &m_config.silentPartChance[2], 0.0f, 100.0f, "%.0f");
                    VoltSliderFloat("Arms %", &m_config.silentPartChance[3], 0.0f, 100.0f, "%.0f");
                }
                {
                    static const char* const kMethods[] = {"Legacy", "Experimental", "Redirection",
                                                           "Magic-Bullet"};
                    int method = std::clamp(m_config.silentMethod, 0, 3);
                    if (MatchaCombo("Method", kMethods, 4, &method)) m_config.silentMethod = method;
                }
                EndPanel();

                BeginPanel("##trigger_card", "Trigger Bot");
                MatchaToggleKey("Enabled", &m_config.triggerEnabled, m_config.triggerKey);
                VoltToggle("Visible Check", &m_config.triggerVisCheck);
                VoltToggle("Team Check", &m_config.triggerTeamCheck);
                VoltSliderFloat("HitboxMul", &m_config.triggerHitboxMul, 0.25f, 8.0f, "%.2f");
                {
                    float delay = static_cast<float>(m_config.triggerDelayMs);
                    if (VoltSliderFloat("Delay (ms)", &delay, 0.0f, 500.0f, "%.0f")) {
                        m_config.triggerDelayMs =
                            static_cast<int>(std::lround(std::clamp(delay, 0.0f, 500.0f)));
                    }
                    float release = static_cast<float>(m_config.triggerReleaseMs);
                    if (VoltSliderFloat("Release (ms)", &release, 0.0f, 500.0f, "%.0f")) {
                        m_config.triggerReleaseMs =
                            static_cast<int>(std::lround(std::clamp(release, 0.0f, 500.0f)));
                    }
                }
                EndPanel();
                break;
            }
            case 1: {  // Silent aim Prediction
                BeginPanel("##silent_predict_card", "");
                ToggleHelp("Enabled", &m_config.silentPredictOn);
                VoltSliderFloat("X (Division)", &m_config.silentPredictX, 0.0f, 10.0f, "%.2f");
                VoltSliderFloat("Y (Division)", &m_config.silentPredictY, 0.0f, 10.0f, "%.2f");
                EndPanel();
                break;
            }
            default: {  // Silent aim FOV ring
                BeginPanel("##silent_fov_card", "FOV");
                ToggleSwatch("Enabled", &m_config.silentFovOn, &m_config.silentFovColor);
                VoltToggle("Glow", &m_config.silentFovGlow);
                VoltToggle("Filled", &m_config.silentFovFilled);
                VoltSliderFloat("Size", &m_config.silentFov, 20.0f, 1000.0f, "%.0f");
                {
                    static const char* const kStyles[] = {"Smooth"};
                    int style = std::clamp(m_config.silentFovStyle, 0, 0);
                    MatchaCombo("Style", kStyles, 1, &style);
                }
                EndPanel();
                break;
            }
        }
    }
    ImGui::EndChild();
}

// Visuals tab (reference recording): left column ESP / Crosshair / Misc / Flags; right column
// Indicators / OOF Arrow / Radar.
void App::DrawVisualsPanel() {
    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.5f, 220.0f);

    ImGui::BeginChild("##vis_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        static const char* const kLeftTabs[] = {"ESP", "Crosshair", "Misc", "Flags"};
        SubTabBar(kLeftTabs, 4, &m_visualsSub[0]);
        switch (m_visualsSub[0]) {
            case 0: {  // ESP
                BeginPanel("##box_card", "Box");
                ToggleSwatch("Enabled", &m_config.espBoxes, &m_config.espColorBox,
                             &m_config.espColorFill);
                VoltToggle("Fill Box", &m_config.espBoxFill);
                {
                    static const char* const kBoxTypes[] = {"2D", "Corners", "3D"};
                    int style = std::clamp(m_config.espBoxStyle, 0, 2);
                    if (MatchaCombo("Box Type", kBoxTypes, 3, &style)) m_config.espBoxStyle = style;
                }
                VoltSliderFloat("Thickness", &m_config.espBoxThickness, 0.5f, 4.0f, "%.1f");
                if (m_config.espBoxStyle == 1) {
                    VoltSliderFloat("Corner Length", &m_config.espCornerLength, 0.05f, 0.5f,
                                    "%.2f");
                }
                EndPanel();

                BeginPanel("##name_card", "Name");
                ToggleSwatch("Enabled", &m_config.espNames, &m_config.espColorName);
                {
                    static const char* const kNameTypes[] = {"Name"};
                    int type = 0;
                    MatchaCombo("Type", kNameTypes, 1, &type);
                }
                EndPanel();

                BeginPanel("##health_card", "Health");
                ToggleSwatch("Health Bar", &m_config.espHealth, &m_config.espColorHealth,
                             &m_config.espColorHealthText);
                VoltToggle("Health Based", &m_config.espHealthBased);
                VoltToggle("Health Text", &m_config.espHealthText);
                {
                    static const char* const kTextPos[] = {"On Healthbar", "Above the name",
                                                           "Under the box", "Right of the box"};
                    static const int kPosIndex[] = {3, 0, 1, 2};
                    int sel = 0;
                    for (int i = 0; i < 4; ++i) {
                        if (kPosIndex[i] == m_config.espHealthTextPos) sel = i;
                    }
                    if (MatchaCombo("Text Pos", kTextPos, 4, &sel)) {
                        m_config.espHealthTextPos = kPosIndex[sel];
                    }
                }
                EndPanel();

                BeginPanel("##chams_card", "Chams");
                {
                    static const char* const kModes[] = {"Engine", "Overlay"};
                    int mode = std::clamp(m_config.espChamsMode, 0, 1);
                    if (MatchaCombo("Mode", kModes, 2, &mode)) m_config.espChamsMode = mode;
                }
                VoltToggle("Enabled", &m_config.espChams);
                {
                    // The video's Effect list: Solid, Wireframe, Glow, Outline. Each draws the
                    // character's real part boxes (Primitive.Size/Rotation), not one big box.
                    static const char* const kEffects[] = {"Solid", "Wireframe", "Glow", "Outline"};
                    int effect = std::clamp(m_config.espChamsEffect, 0, 3);
                    if (MatchaCombo("Effect", kEffects, 4, &effect)) m_config.espChamsEffect = effect;
                }
                {
                    // Reference dropdown order: Black, Red, Green, Yellow, Blue, Magenta, Cyan,
                    // White. The nearest entry to espColorChams is preselected, so a colour set
                    // from the swatch still shows up here.
                    static const char* const kColors[] = {"Black", "Red", "Green", "Yellow",
                                                          "Blue", "Magenta", "Cyan", "White"};
                    static const int kColorValues[] = {0x0A0A0A, 0xE84E4E, 0x2ECC71, 0xF1C40F,
                                                       0x3B82F6, 0xFF40C8, 0x22D3EE, 0xFFFFFF};
                    int color = 7;
                    int bestDistance = 0x7FFFFFFF;
                    for (int i = 0; i < 8; ++i) {
                        const int dr = ((kColorValues[i] >> 16) & 0xFF) - ((m_config.espColorChams >> 16) & 0xFF);
                        const int dg = ((kColorValues[i] >> 8) & 0xFF) - ((m_config.espColorChams >> 8) & 0xFF);
                        const int db = (kColorValues[i] & 0xFF) - (m_config.espColorChams & 0xFF);
                        const int d = dr * dr + dg * dg + db * db;
                        if (d < bestDistance) {
                            bestDistance = d;
                            color = i;
                        }
                    }
                    if (MatchaCombo("Color", kColors, 8, &color)) {
                        m_config.espChamsColorName = color;
                        m_config.espColorChams = kColorValues[color];
                    }
                }
                VoltSliderFloat("Opacity", &m_config.espChamsOpacity, 0.0f, 1.0f, "%.2f");
                EndPanel();

                BeginPanel("##skeleton_card", "Skeleton");
                {
                    static const char* const kStyles[] = {"Lines", "Joints", "Wireframe"};
                    int style = std::clamp(m_config.espSkeletonStyle, 0, 2);
                    if (MatchaCombo("Style", kStyles, 3, &style)) m_config.espSkeletonStyle = style;
                }
                VoltToggle("Head Ring", &m_config.espSkeletonHead);
                VoltSliderFloat("Thickness", &m_config.espSkeletonThickness, 0.5f, 4.0f,
                                "%.1f");
                EndPanel();

                BeginPanel("##tracer_card", "Tracer");
                ToggleSwatch("Enabled", &m_config.espTracers, &m_config.espColorTracer);
                {
                    static const char* const kOrigins[] = {"Top", "Middle", "Bottom", "Mouse"};
                    int origin = std::clamp(m_config.espTracerOrigin, 0, 3);
                    if (MatchaCombo("Origin", kOrigins, 4, &origin)) {
                        m_config.espTracerOrigin = origin;
                    }
                }
                VoltSliderFloat("Thickness", &m_config.espTracerThickness, 0.5f, 4.0f, "%.1f");
                EndPanel();
                break;
            }
            case 1: {  // Crosshair
                BeginPanel("##crosshair_card", "Crosshair");
                ToggleSwatch("Enable", &m_config.crosshairEnabled, &m_config.crosshairColor);
                {
                    static const char* const kStyles[] = {"Cross", "Dot", "Ring", "Spin"};
                    int style = std::clamp(m_config.crosshairStyle, 0, 3);
                    if (MatchaCombo("Style", kStyles, 4, &style)) m_config.crosshairStyle = style;
                }
                if (m_config.crosshairStyle == 3) {
                    VoltSliderFloat("Rotation Speed", &m_config.crosshairRotationSpeed, -10.0f,
                                    10.0f, "%.2f");
                }
                VoltToggle("Follow Target", &m_config.crosshairFollowTarget);
                if (m_config.crosshairStyle != 1) {
                    VoltSliderFloat("Length", &m_config.crosshairSize, 1.0f, 100.0f, "%.2f");
                    VoltSliderFloat("Gap", &m_config.crosshairGap, 0.0f, 100.0f, "%.2f");
                    VoltSliderFloat("Thickness", &m_config.crosshairThickness, 0.1f, 6.0f, "%.2f");
                }
                if (m_config.crosshairStyle == 3) {
                    float segments = static_cast<float>(std::clamp(m_config.crosshairSegments, 3, 24));
                    if (VoltSliderFloat("Segments", &segments, 3.0f, 24.0f, "%.0f")) {
                        m_config.crosshairSegments =
                            static_cast<int>(std::lround(std::clamp(segments, 3.0f, 24.0f)));
                    }
                }
                ToggleSwatch("Outline", &m_config.crosshairOutlineOn, &m_config.crosshairOutlineColor);
                ToggleSwatch("Center Dot", &m_config.crosshairDot, &m_config.crosshairDotColor);
                EndPanel();
                break;
            }
            case 2: {  // Misc: ESP master switch + element styling + world scan state
                BeginPanel("##esp_master_card", "ESP");
                MatchaToggleKey("Enabled", &m_config.espEnabled, m_config.espKey);
                VoltToggle("Team Check", &m_config.espTeamCheck);
                VoltToggle("Visible Check", &m_config.espVisCheck);
                VoltToggle("Self ESP", &m_config.espSelf);
                VoltSliderFloat("Max Distance", &m_config.espMaxDistance, 20.0f, 3000.0f, "%.0f");
                EndPanel();

                BeginPanel("##esp_style_card", "Style");
                VoltToggle("Outline", &m_config.espOutline);
                VoltToggle("Glow", &m_config.espGlow);
                VoltToggle("Text Background", &m_config.espTextBackground);
                VoltToggle("Text Gradient", &m_config.espTextGradient);
                if (m_config.espTextGradient) ColorRow("Gradient End", &m_config.espColorName2);
                VoltToggle("Team Colours", &m_config.espTeamColors);
                if (m_config.espVisCheck) {
                    ColorRow("Visible", &m_config.espColorVisible);
                    ColorRow("Behind Wall", &m_config.espColorHidden);
                }
                ColorRow("Skeleton", &m_config.espColorSkeleton);
                ColorRow("Fill", &m_config.espColorFill);
                if (m_config.espBoxFill) {
                    VoltSliderFloat("Fill Opacity", &m_config.espFillOpacity, 0.0f, 1.0f, "%.2f");
                }
                EndPanel();
                break;
            }
            default: {  // Flags
                BeginPanel("##flags_card", "Flags");
                VoltToggle("Display Team", &m_config.espTeamColors);
                VoltToggle("Damage Reticles", &m_config.hitmarkerEnabled);
                EndPanel();
                BeginPanel("##flags_box_card", "Box");
                VoltToggle("Enabled", &m_config.espFlagBox);
                EndPanel();
                BeginPanel("##flags_name_card", "Name");
                VoltToggle("Enabled", &m_config.espFlagName);
                EndPanel();
                break;
            }
        }
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##vis_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        static const char* const kRightTabs[] = {"Indicators", "OOF Arrow", "Radar"};
        SubTabBar(kRightTabs, 3, &m_visualsSub[1]);
        switch (m_visualsSub[1]) {
            case 0: {  // Indicators
                BeginPanel("##indicators_card", "Indicators");
                ToggleSwatch("Distance", &m_config.espDistance, &m_config.espColorDistance);
                ToggleSwatch("Equipped Item", &m_config.espEquippedItem,
                             &m_config.espColorEquippedItem);
                ToggleSwatch("Skeleton", &m_config.espSkeleton, &m_config.espColorSkeleton);
                ToggleSwatch("Head Dot", &m_config.espHeadDot, &m_config.espColorHeadDot);
                ToggleSwatch("Head Dot Glow", &m_config.espHeadDotGlow,
                             &m_config.espColorHeadDotGlow);
                ToggleSwatch("Profile Picture", &m_config.espProfilePicture,
                             &m_config.espColorProfilePicture);
                if (m_config.espHeadDot) {
                    VoltSliderFloat("Head Dot Size", &m_config.espHeadDotSize, 1.0f, 8.0f, "%.1f");
                }
                {
                    static const char* const kUnits[] = {"Meters", "Studs"};
                    int unit = std::clamp(m_config.espDistanceUnit, 0, 1);
                    if (MatchaCombo("Distance Unit", kUnits, 2, &unit)) m_config.espDistanceUnit = unit;
                }
                EndPanel();
                break;
            }
            case 1: {  // Out-of-FOV arrows
                BeginPanel("##oof_card", "OOF Arrow");
                VoltToggle("Enabled", &m_config.espOffscreenArrows);
                VoltSliderFloat("Radius", &m_config.espOofRadius, 10.0f, 800.0f, "%.0f");
                VoltSliderFloat("Arrow Size", &m_config.espOofSize, 1.0f, 40.0f, "%.2f");
                EndPanel();
                break;
            }
            default: {  // Radar
                BeginPanel("##radar_card", "Radar");
                VoltToggle("Enabled", &m_config.radarEnabled);
                {
                    static const char* const kTypes[] = {"2D"};
                    int type = 0;
                    MatchaCombo("Type", kTypes, 1, &type);
                }
                EndPanel();
                break;
            }
        }
    }
    ImGui::EndChild();
}

// Configs tab (reference recording): Search Configs, five action buttons, Config Name, Open Folder
// and Tooltip, Create Config and Download, then the saved-config list.
void App::DrawConfigsPanel() {
    const std::filesystem::path directory = Config::DefaultPath().parent_path() / L"configs";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);

    std::string stem;
    for (const char* p = m_configName; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (std::isalnum(c) || c == '_' || c == '-' || c == ' ') stem.push_back(static_cast<char>(c));
    }
    const bool named = !stem.empty();
    const std::filesystem::path target = named ? directory / (stem + ".ini") : std::filesystem::path();

    BeginPanel("##configs_card", "Configs");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##config_search", "Search Configs", m_configFilter,
                             static_cast<size_t>(sizeof(m_configFilter)));
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    const float bw = (ImGui::GetContentRegionAvail().x - 24.0f) / 5.0f;
    if (ImGui::Button("Share w/ Link", ImVec2(bw, 0.0f))) {
        const std::string link = named ? Narrow(target.wstring()) : std::string("(no config name)");
        ImGui::SetClipboardText(link.c_str());
        m_toast = "Copied config path to clipboard";
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!named);
    if (ImGui::Button("Load", ImVec2(bw, 0.0f))) {
        std::error_code existsEc;
        if (std::filesystem::is_regular_file(target, existsEc)) {
            m_config.Load(target);
            m_toast = "Loaded config \"" + stem + "\"";
            LogLine("Loaded config " + stem);
        } else {
            m_toast = "No saved config named \"" + stem + "\"";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save", ImVec2(bw, 0.0f))) {
        m_config.Save(target);
        m_toast = "Saved config \"" + stem + "\"";
        LogLine("Saved config " + stem);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Refresh", ImVec2(bw, 0.0f))) {
        m_toast = "Config list refreshed";
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!named);
    if (ImGui::Button("Delete", ImVec2(bw, 0.0f))) {
        std::error_code removeEc;
        if (std::filesystem::remove(target, removeEc) && !removeEc) {
            m_toast = "Deleted config \"" + stem + "\"";
        } else {
            m_toast = "Nothing deleted";
        }
    }
    ImGui::EndDisabled();

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##config_name", "Config Name", m_configName,
                             static_cast<size_t>(sizeof(m_configName)));
    if (ImGui::Button("Open Folder", ImVec2(130.0f, 0.0f))) {
        ShellExecuteW(nullptr, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    VoltToggle("Tooltip", &m_config.configTooltip);
    if (ImGui::Button("Create Config", ImVec2(130.0f, 0.0f))) {
        if (named) {
            m_config.Save(target);
            m_toast = "Created config \"" + stem + "\"";
            LogLine("Created config " + stem);
        } else {
            m_toast = "Type a Config Name first";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Download", ImVec2(110.0f, 0.0f))) {
        m_toast = "No config share service configured";
    }
    if (!named && m_configName[0] != '\0') {
        ImGui::TextColored(kWarn, "That name has no usable characters.");
    }
    if (!m_toast.empty()) ImGui::TextWrapped("%s", m_toast.c_str());
    ImGui::TextDisabled("Saved as configs\\<name>.ini next to mocha.ini");
    EndPanel();

    BeginPanel("##configs_list", "Saved Configs");
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) break;
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc) || entryEc) continue;
        if (entry.path().extension() == L".ini") {
            names.push_back(Narrow(entry.path().stem().wstring()));
        }
    }
    std::sort(names.begin(), names.end());
    if (names.empty()) {
        ImGui::TextDisabled("No saved configs yet.");
    } else {
        bool anyShown = false;
        for (const std::string& name : names) {
            if (m_configFilter[0] != '\0') {
                std::string lowerName = name;
                std::string lowerFilter = m_configFilter;
                std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                std::transform(lowerFilter.begin(), lowerFilter.end(), lowerFilter.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lowerName.find(lowerFilter) == std::string::npos) continue;
            }
            anyShown = true;
            ImGui::PushID(name.c_str());
            const bool selected = name == std::string(m_configName);
            if (ImGui::Selectable(name.c_str(), selected)) {
                std::snprintf(m_configName, sizeof(m_configName), "%s", name.c_str());
            }
            ImGui::PopID();
        }
        if (!anyShown) ImGui::TextDisabled("No config matches that search.");
    }
    EndPanel();
}

void App::DrawPlayersPanel() {
    BeginPanel("##players_panel", "PLAYERS");
    m_players.DrawContent(m_game, m_friends);
    EndPanel();
}

// Options tab (Matcha): Theme (menu key, preset, palette tokens, window dressing), HUD, Binds,
// Update and Diagnostics cards. The reference General / User Interface / Session cards need
// fields this build does not have (streamproof, vsync, FPS setter, session IDs) and are not shown
// (docs/reference/MATCHA_VIDEO_2026-12-19.md section 13).
// Options tab (reference recording): Theme, General, User Interface, Session, UI Elements.
void App::DrawSettingsPanel() {
    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.5f, 240.0f);

    ImGui::BeginChild("##options_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##theme_panel", "Theme");
        KeyRow("Menu Key", m_config.menuKey);
        ColorRow("Accent Color", &m_config.uiAccent);
        {
            CoreTheme& theme = ThemeDocument();
            const int presetCount = theme.PresetCount();
            std::vector<std::string> presetStore;
            for (int index = 0; index < presetCount; ++index) {
                presetStore.push_back(theme.PresetName(index));
            }
            std::vector<const char*> presetNames;
            for (const std::string& name : presetStore) presetNames.push_back(name.c_str());
            int preset = presetCount > 0 ? std::clamp(m_config.uiThemePreset, -1, presetCount - 1) : -1;
            if (preset < 0 || presetCount <= 0) {
                static const char* const kCustom[] = {"Custom"};
                int zero = 0;
                MatchaCombo("Preset", kCustom, 1, &zero);
            } else if (MatchaCombo("Preset", presetNames.data(), presetCount, &preset)) {
                if (theme.ApplyPreset(preset)) {
                    ApplyTokensToConfig(theme, m_config);
                    m_config.uiThemePreset = preset;
                }
            }
        }
        EndPanel();

        BeginPanel("##general_panel", "General");
        if (VoltToggle("Streamproof", &m_config.optStreamproof)) {
            if (m_overlay.Window() != nullptr) {
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
                SetWindowDisplayAffinity(m_overlay.Window(),
                                         m_config.optStreamproof ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
            }
        }
        ToggleHelp("Vertical Sync", &m_config.optVSync);
        ToggleHelp("Auto Rescan Game", &m_config.optAutoRescan);
        VoltToggle("InGame Input Detection", &m_config.optIngameInput);
        ToggleHelp("Set Roblox FPS", &m_config.optSetRobloxFps);
        VoltSliderInt("FPS", &m_config.optRobloxFps, 1, 1000, "%.0f");
        ToggleHelp("Raycast Enable", &m_config.optRaycast);
        VoltSliderInt("Raycast update (ms)", &m_config.optRaycastMs, 100, 10000, "%.0f");
        ToggleHelp("Allow Unsafe LuaU", &m_config.optUnsafeLuau);
        ToggleHelp("Hybrid Mode", &m_config.optHybrid);
        {
            static const char* const kUsage[] = {"Low", "Mid", "High"};
            int usage = std::clamp(m_config.optUsage, 0, 2);
            if (MatchaCombo("Usage", kUsage, 3, &usage)) m_config.optUsage = usage;
        }
        EndPanel();

        BeginPanel("##ui_panel", "User Interface");
        {
            static const char* const kStyles[] = {"Classic", "Compact", "Blur", "Glass"};
            int style = std::clamp(m_config.uiStyle, 0, 3);
            if (MatchaCombo("Style", kStyles, 4, &style)) m_config.uiStyle = style;
        }
        VoltToggle("Dark Background", &m_config.uiDarkBackground);
        VoltToggle("Snow Effect", &m_config.uiSnow);
        VoltToggle("Blur", &m_config.uiBlur);
        VoltToggle("Glass", &m_config.uiGlass);
        EndPanel();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##options_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##session_panel", "Session");
        const GameStatus& game = m_game.Status();
        {
            std::string accountName = Narrow(m_config.userDisplayName);
            if (accountName.empty()) {
                for (const Entity& entity : m_game.Entities()) {
                    if (entity.isLocal && !entity.name.empty()) {
                        accountName = entity.name;
                        break;
                    }
                }
            }
            if (accountName.empty()) accountName = "guest";
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const float w = ImGui::GetContentRegionAvail().x;
            draw->AddCircleFilled(ImVec2(pos.x + w * 0.5f - 18.0f, pos.y + 14.0f), 12.0f,
                                  ImGui::GetColorU32(kAccentSoft));
            draw->AddRectFilled(ImVec2(pos.x + w * 0.5f - 34.0f, pos.y + 34.0f),
                                ImVec2(pos.x + w * 0.5f + 34.0f, pos.y + 50.0f),
                                IM_COL32(0x44, 0x14, 0x41, 255), 8.0f);
            draw->AddText(ImVec2(pos.x + w * 0.5f - 12.0f, pos.y + 37.0f),
                          ImGui::GetColorU32(kAccentBright), "Pro");
            draw->AddText(ImVec2(pos.x + w * 0.5f, pos.y + 5.0f),
                          ImGui::GetColorU32(kTextBright), accountName.c_str());
            ImGui::Dummy(ImVec2(w, 58.0f));
        }
        Row("Game ID", kTextSecondary, game.placeKnown ? std::to_string(game.gameId).c_str() : "-");
        Row("Place ID", kTextSecondary, game.placeKnown ? std::to_string(game.placeId).c_str() : "-");
        Row("Place Version", kTextSecondary,
            game.placeKnown ? std::to_string(game.placeVersion).c_str() : "-");
        {
            const float bw = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
            const bool canRejoin = game.resolved && game.placeKnown;
            ImGui::BeginDisabled(!canRejoin);
            if (ImGui::Button("Rejoin", ImVec2(bw, 0.0f))) {
                // Roblox's own deep link for the current place (same scheme the client's
                // launcher installs for the roblox:// protocol handler).
                const std::wstring url = L"roblox://placeId=" + std::to_wstring(game.placeId);
                ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                m_hopStatus = "Rejoin link opened for place " + std::to_string(game.placeId);
                m_hopStatusTime = m_elapsed;
                LogLine(m_hopStatus);
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!canRejoin || m_presence.HopWorking());
            if (ImGui::Button("Server Hop", ImVec2(bw, 0.0f))) {
                // Public server list from games.roblox.com, fetched on the presence worker; the
                // picked job id is launched as roblox://experiences/start?placeId=..&gameInstanceId=..
                m_hopPlaceId = static_cast<long long>(game.placeId);
                m_presence.RequestServerHop(m_hopPlaceId);
                m_hopStatus = "Fetching a public server for place " + std::to_string(game.placeId) + "...";
                m_hopStatusTime = m_elapsed;
                LogLine(m_hopStatus);
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
        }
        if (!m_hopStatus.empty()) {
            const bool working = m_presence.HopWorking();
            ImGui::TextWrapped("%s", m_hopStatus.c_str());
            (void)working;
        }
        if (ImGui::Button("Rescan", ImVec2(-1.0f, 0.0f))) Rescan();
        if (ImGui::Button("Eject", ImVec2(-1.0f, 0.0f))) {
            m_quit = true;
        }
        KeyRow("Eject Bind", m_config.ejectKey);
        EndPanel();

        // Online presence: how many people run Mocha right now, from the heartbeat endpoint.
        BeginPanel("##online_panel", "Online");
        {
            const int users = m_presence.Online();
            Row("Mocha users", users >= 0 ? kGood : kWarn,
                users >= 0 ? std::to_string(users).c_str() : "--");
            Row("Presence", users >= 0 ? kGood : kWarn, m_presence.Status().c_str());
            static char urlBuffer[256] = "";
            static std::string urlShown;
            if (urlShown != m_config.presenceUrl) {
                std::snprintf(urlBuffer, sizeof(urlBuffer), "%s", m_config.presenceUrl.c_str());
                urlShown = m_config.presenceUrl;
            }
            ImGui::SetNextItemWidth(-72.0f);
            ImGui::InputTextWithHint("##presence_url", "presence endpoint URL (blank = off)",
                                     urlBuffer, sizeof(urlBuffer));
            ImGui::SameLine();
            if (ImGui::Button("Apply", ImVec2(-1.0f, 0.0f))) {
                m_config.presenceUrl = urlBuffer;
                urlShown = m_config.presenceUrl;
                m_toast = m_config.presenceUrl.empty() ? "Presence endpoint cleared"
                                                       : "Presence endpoint set";
            }
            ImGui::TextWrapped(
                "POST {\"id\",\"version\",\"uptime\"} to the endpoint; it answers {\"online\": N}.");
        }
        EndPanel();

        BeginPanel("##ui_elements_panel", "UI Elements");
        VoltToggle("Watermark", &m_config.hudEnabled);
        {
            static const char* const kStyles[] = {"Single Row", "Two Row"};
            int style = std::clamp(m_config.watermarkStyle, 0, 1);
            if (MatchaCombo("Watermark Style", kStyles, 2, &style)) m_config.watermarkStyle = style;
        }
        ToggleHelp("View Explorer", &m_config.uiViewExplorer);
        VoltSliderInt("Explorer update (ms)", &m_config.explorerUpdateMs, 50, 10000, "%.0f");
        ToggleHelp("Keybind List", &m_config.hudKeybindList);
        ToggleHelp("Notification Sound", &m_config.hudNotificationSound);
        ToggleHelp("Music Overlay", &m_config.hudMusicOverlay);
        VoltToggle("Keystroke", &m_config.hudKeystroke);
        VoltToggle("Lag Notifier", &m_config.hudLagNotifier);
        VoltToggle("Array List", &m_config.hudArrayList);
        EndPanel();
    }
    ImGui::EndChild();
}

// Character tab (reference recording): Hitbox Extender / Target Hovering / Desync on the left;
// Movement / Exploit on the right.
void App::DrawCharacterPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canUse =
        target.CanWrite() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.5f, 220.0f);

    ImGui::BeginChild("##char_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##hitbox_panel", "Hitbox Extender");
        bool hitbox = m_config.hitboxEnabled;
        if (MatchaToggleKey("Enabled", &hitbox, m_config.hitboxKey)) {
            if (!hitbox || canUse) m_config.hitboxEnabled = hitbox;
        }
        VoltToggle("Visualize Hitbox", &m_config.hitboxVisualize);
        VoltToggle("Team Check", &m_config.hitboxTeamCheck);
        VoltToggle("Health Check", &m_config.hitboxHealthCheck);
        VoltSliderFloat("Hitbox Size", &m_config.hitboxSize, 0.0f, 100.0f, "%.0f");
        {
            static const char* const kTypes[] = {"Old", "New"};
            int type = std::clamp(m_config.hitboxType, 0, 1);
            if (MatchaCombo("Type", kTypes, 2, &type)) m_config.hitboxType = type;
        }
        Row("Parts held", kGood, Fmt("%d", m_exploits.HitboxParts()).c_str());
        EndPanel();

        BeginPanel("##hover_panel", "Target Hovering");
        bool hover = m_config.hoverEnabled;
        if (MatchaToggleKey("Enabled", &hover, m_config.hoverKey)) m_config.hoverEnabled = hover;
        ToggleSwatch("Display Circle", &m_config.hoverCircle, &m_config.hoverCircleColor);
        {
            static const char* const kHoverMethods[] = {"Closest To Mouse"};
            int method = 0;
            MatchaCombo("Target Method", kHoverMethods, 1, &method);
        }
        VoltSliderFloat("Radius", &m_config.hoverRadius, 1.0f, 100.0f, "%.2f");
        VoltSliderFloat("Speed", &m_config.hoverSpeed, 0.5f, 20.0f, "%.2f");
        EndPanel();

        BeginPanel("##desync_panel", "Desync");
        MatchaToggleKey("Enabled", &m_config.desyncEnabled, m_config.desyncKey);
        VoltToggle("Remove Walk Animation", &m_config.desyncNoWalkAnim);
        VoltToggle("Display Server Position", &m_config.desyncShowServer);
        VoltToggle("Reset on Desync Off", &m_config.desyncResetOnOff);
        VoltToggle("Use Tick", &m_config.desyncUseTick);
        VoltSliderInt("Desync Interval", &m_config.desyncInterval, 1, 100, "%.0f");
        WarnNote("Desync has no resolved write path on this build; controls are stored only.");
        EndPanel();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##char_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##movement_panel", "Movement");
        {
            bool noclip = m_config.noclipEnabled;
            if (MatchaToggleKey("No-Clip", &noclip, m_config.noclipKey)) {
                if (!noclip || canUse) m_config.noclipEnabled = noclip;
            }
        }
        ToggleHelp("Inf Jump", &m_config.infJump);
        KeyRow("Click TP", m_config.clickTpKey);
        {
            bool speed = m_config.speedEnabled;
            if (MatchaToggleKey("Speed", &speed, m_config.speedKey)) {
                if (!speed || canUse) m_config.speedEnabled = speed;
            }
        }
        {
            static const char* const kSpeedMethods[] = {"Velocity", "Position", "Slippery"};
            int method = std::clamp(m_config.speedMethod, 0, 2);
            if (MatchaCombo("Speed Method", kSpeedMethods, 3, &method)) m_config.speedMethod = method;
        }
        VoltSliderFloat("Speed Amount", &m_config.speedValue, 1.0f, 500.0f, "%.0f");
        {
            bool fly = m_config.flyEnabled;
            if (MatchaToggleKey("Flight", &fly, m_config.flyKey)) {
                if (!fly || canUse) m_config.flyEnabled = fly;
            }
        }
        {
            static const char* const kFlyMethods[] = {"Velocity", "Position"};
            int method = std::clamp(m_config.flyMethod, 0, 1);
            if (MatchaCombo("Fly Method", kFlyMethods, 2, &method)) m_config.flyMethod = method;
        }
        VoltSliderFloat("Fly Amount", &m_config.flySpeed, 10.0f, 5000.0f, "%.0f");
        {
            bool jump = m_config.jumpEnabled;
            if (MatchaToggleKey("Jump", &jump, m_config.jumpKey)) {
                if (!jump || canUse) m_config.jumpEnabled = jump;
            }
        }
        VoltSliderFloat("Jump Power", &m_config.jumpPower, 10.0f, 500.0f, "%.0f");
        VoltToggle("Float", &m_config.jumpFloat);
        VoltSliderFloat("Height", &m_config.jumpHeight, 0.0f, 100.0f, "%.0f");
        EndPanel();

        BeginPanel("##exploit_panel", "Exploit");
        MatchaToggleKey("Timer Manipulation", &m_config.explodeEnabled, m_config.explodeKey);
        {
            static const char* const kMethods[] = {"Steps"};
            int method = 0;
            MatchaCombo("Method", kMethods, 1, &method);
        }
        VoltSliderFloat("Multiply", &m_config.explodeMultiply, 0.01f, 10.0f, "%.2f");
        WarnNote("Timer Manipulation has no resolved field on this build; controls are stored "
                 "only.");
        EndPanel();
    }
    ImGui::EndChild();
}

// World tab (reference recording): Camera Modification + Waypoint on the left; Freecam + World
// Lighting on the right.
void App::DrawWorldPanel() {
    const TargetStatus& target = m_target.Status();
    const GameStatus& game = m_game.Status();
    const bool canUse =
        target.CanWrite() && (game.buildMatches || m_config.allowOtherBuild) && game.resolved;

    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.5f, 220.0f);

    ImGui::BeginChild("##world_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##camera_panel", "Camera Modification");
        ToggleHelp("Camera Field Of View", &m_config.worldFovEnabled);
        VoltSliderFloat("Amount", &m_config.worldFov, 20.0f, 120.0f, "%.0f");
        EndPanel();

        BeginPanel("##waypoint_panel", "Waypoint");
        bool changed = false;
        m_waypoints.DrawList(m_game, m_config, changed);
        if (changed) m_config.Save(Config::DefaultPath());
        EndPanel();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##world_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##freecam_panel", "Freecam");
        MatchaToggleKey("Enabled", &m_config.freecamEnabled, m_config.freecamKey);
        MatchaToggleKey("Teleport on click", &m_config.freecamTeleportClick,
                        m_config.freecamTeleportKey);
        VoltToggle("Lock Character Position", &m_config.freecamLockCharacter);
        VoltSliderFloat("Speed", &m_config.freecamSpeed, 0.1f, 10.0f, "%.2f");
        if (m_freecam.Active()) {
            ImGui::TextColored(kGood, "Active: camera detached. WASD / Space / Ctrl move, mouse looks.");
        } else if (m_config.freecamEnabled) {
            WarnNote(m_freecam.Note().c_str());
        } else {
            ImGui::TextColored(kTextMuted, "WASD / Space / Ctrl move the detached camera; mouse looks.");
        }
        EndPanel();

        BeginPanel("##world_lighting_panel", "World Lighting");
        ToggleSwatch("Ambience", &m_config.worldAmbientEnabled, &m_config.worldAmbientColor);
        ToggleSwatch("Custom Fog", &m_config.worldFogEnabled, &m_config.worldFogColor);
        VoltSliderFloat("Distance", &m_config.worldFogDistance, 0.0f, 5000.0f, "%.0f");
        VoltToggle("Glow", &m_config.worldGlowEnabled);
        if (m_config.worldGlowEnabled) {
            WarnNote("Glow has no resolved write field on this build; the toggle is stored only.");
        }
        VoltToggle("Custom Exposure", &m_config.worldExposureEnabled);
        VoltSliderFloat("Exposure Compensation", &m_config.worldExposure, -5.0f, 5.0f, "%.2f");
        VoltToggle("Custom Brightness", &m_config.worldBrightnessEnabled);
        VoltSliderFloat("Brightness", &m_config.worldBrightness, 0.0f, 8.0f, "%.2f");
        VoltToggle("Custom Time", &m_config.worldClockEnabled);
        VoltSliderFloat("Clock Time", &m_config.worldClockTime, 0.0f, 24.0f, "%.2f");
        EndPanel();
    }
    ImGui::EndChild();
}

// NPC tab (reference recording): NPCs [n] list with Search NPC and Refresh, Use Enabled / Auto
// toggles, empty-state text. NPCs are tracked characters without a Players-service rig (no bones);
// that classifier is ours, not read from the game.
void App::DrawNpcPanel() {
    const std::vector<Entity>& entities = m_game.Entities();
    struct NpcRow {
        std::string name;
        float health;
        float maxHealth;
        float distance;
        bool alive;
    };
    std::vector<NpcRow> npcs;
    Vec3 origin = m_game.Status().cameraPosition;
    for (const Entity& entity : entities) {
        if (!entity.valid || entity.isLocal || !entity.bones.empty()) continue;
        const Vec3 d = entity.center - origin;
        const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (!std::isfinite(dist)) continue;
        npcs.push_back({entity.name.empty() ? "NPC" : entity.name, entity.health, entity.maxHealth,
                        dist, entity.health > 0.0f});
    }
    std::string filter = m_npcSearch;
    std::transform(filter.begin(), filter.end(), filter.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::vector<const NpcRow*> shown;
    for (const NpcRow& row : npcs) {
        if (!filter.empty()) {
            std::string lower = row.name;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(filter) == std::string::npos) continue;
        }
        shown.push_back(&row);
    }

    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.60f, 260.0f);

    ImGui::BeginChild("##npc_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel(Fmt("##npc_list_card_%d", static_cast<int>(npcs.size())).c_str(),
                   Fmt("NPCs [%d]", static_cast<int>(npcs.size())).c_str());
        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 84.0f, 80.0f));
        ImGui::InputTextWithHint("##npc_search", "Search NPC", m_npcSearch, sizeof(m_npcSearch));
        ImGui::SameLine();
        if (ImGui::Button("Refresh", ImVec2(70.0f, 0.0f))) {
            m_game.Refresh();
        }
        ImGui::TextColored(kTextSecondary, "Name");
        ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - 60.0f, 0.0f));
        ImGui::TextColored(kTextSecondary, "Status");
        ImGui::BeginChild("##npc_list", ImVec2(0.0f, 240.0f), ImGuiChildFlags_Borders);
        if (shown.empty()) {
            ImGui::TextColored(kTextMuted, "No NPCs in this game");
        } else {
            for (const NpcRow* row : shown) {
                ImGui::PushID(row);
                ImGui::TextUnformatted(row->name.c_str());
                ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - 70.0f, 0.0f));
                ImGui::TextColored(row->alive ? kGood : kBad, "%s %.0fm",
                                   row->alive ? "Alive" : "Dead", row->distance);
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        EndPanel();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##npc_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##npc_options", "NPC");
        VoltToggle("Use Enabled", &m_config.npcUseEnabled);
        VoltToggle("Auto", &m_config.npcAuto);
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x);
        ImGui::TextColored(kTextMuted, "NPCs are tracked characters with no Players-service rig.");
        ImGui::PopTextWrapPos();
        EndPanel();
    }
    ImGui::EndChild();
}

// Teams tab (reference recording): Teams [n] list with Search team..., Use Custom Teams / Auto
// Detect Allied Team, Team / Status table, Editor and Quick Actions cards.
void App::DrawTeamsPanel() {
    const GameStatus& status = m_game.Status();
    struct TeamRow {
        unsigned long long id;
        int members;
        bool ally;
    };
    std::vector<TeamRow> teams;
    if (status.localTeamKnown && status.localTeam != 0) {
        for (const Entity& entity : m_game.Entities()) {
            if (!entity.valid || !entity.teamKnown || entity.team == 0) continue;
            bool found = false;
            for (TeamRow& row : teams) {
                if (row.id == entity.team) {
                    ++row.members;
                    found = true;
                    break;
                }
            }
            if (!found) {
                teams.push_back({static_cast<unsigned long long>(entity.team), 1,
                                 entity.team == status.localTeam});
            }
        }
    }
    std::sort(teams.begin(), teams.end(),
              [](const TeamRow& a, const TeamRow& b) { return a.id < b.id; });
    std::string filter = m_teamSearch;
    std::transform(filter.begin(), filter.end(), filter.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::vector<const TeamRow*> shown;
    for (const TeamRow& row : teams) {
        const std::string label = Fmt("Team %llu", row.id);
        if (!filter.empty()) {
            std::string lower = label;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.find(filter) == std::string::npos) continue;
        }
        shown.push_back(&row);
    }

    static unsigned long long selectedTeam = 0;
    const float gap = 10.0f;
    const float total = ImGui::GetContentRegionAvail().x;
    const float colWidth = std::max((total - gap) * 0.52f, 240.0f);

    ImGui::BeginChild("##teams_left", ImVec2(colWidth, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##teams_list_card", Fmt("Teams [%d]", static_cast<int>(teams.size())).c_str());
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##team_search", "Search team...", m_teamSearch,
                                 sizeof(m_teamSearch));
        ImGui::TextColored(kTextSecondary, "Team");
        ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - 80.0f, 0.0f));
        ImGui::TextColored(kTextSecondary, "Status");
        ImGui::BeginChild("##team_list", ImVec2(0.0f, 200.0f), ImGuiChildFlags_Borders);
        if (shown.empty()) {
            ImGui::TextColored(kTextMuted, "No teams in this game");
        } else {
            for (const TeamRow* row : shown) {
                const std::string label = Fmt("Team %llu (%d)", row->id, row->members);
                if (ImGui::Selectable(label.c_str(), selectedTeam == row->id)) {
                    selectedTeam = row->id;
                }
                ImGui::SameLine(std::max(ImGui::GetContentRegionAvail().x - 48.0f, 0.0f));
                ImGui::TextColored(row->ally ? kGood : kBad, row->ally ? "Ally" : "Enemy");
            }
        }
        ImGui::EndChild();
        VoltToggle("Use Custom Teams", &m_config.teamsCustom);
        VoltToggle("Auto Detect Allied Team", &m_config.teamsAutoAllied);
        EndPanel();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##teams_right", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    {
        BeginPanel("##teams_editor_card", "Editor");
        if (selectedTeam == 0) {
            ImGui::TextColored(kTextMuted, "Select a team to edit");
        } else {
            ImGui::Text("Team %llu", selectedTeam);
            ImGui::TextDisabled("Custom team overrides are stored; the aim/ESP filters still use "
                                "the in-game team id.");
        }
        EndPanel();

        BeginPanel("##teams_quick_card", "Quick Actions");
        const float bw = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
        if (ImGui::Button("All Enemy", ImVec2(bw, 0.0f))) {
            m_config.teamsCustom = true;
            m_toast = "All teams marked enemy (custom list)";
        }
        ImGui::SameLine();
        if (ImGui::Button("All Ally", ImVec2(bw, 0.0f))) {
            m_config.teamsCustom = true;
            m_toast = "All teams marked ally (custom list)";
        }
        if (ImGui::Button("Reset to Default", ImVec2(-1.0f, 0.0f))) {
            m_config.teamsCustom = false;
            m_toast = "Team list reset to default";
        }
        EndPanel();
    }
    ImGui::EndChild();
}

void App::CopyDiagnostics() {
    const std::string path =
        (Config::DefaultPath().parent_path() / "mocha_diagnostics.txt").string();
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
        if (game.placeKnown) {
            report << "place        : placeId " << game.placeId << " gameId " << game.gameId
                   << " creatorId " << game.creatorId << " version " << game.placeVersion << "\n";
        } else {
            report << "place        : not resolved\n";
        }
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
            if (shown >= 24) break;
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
            {
                // Root primitive velocity (Primitive+0xE0) and the head aim point, so the silent
                // prediction can be checked against the diag without a separate probe.
                Vec3 velocity{};
                if (entity.rootPrimitive != 0 &&
                    m_game.Read(entity.rootPrimitive + RbxOffsets::PrimitiveVelocity, velocity) &&
                    parts::Finite(velocity)) {
                    report << Fmt(" vel=%.2f,%.2f,%.2f", velocity.x, velocity.y, velocity.z);
                }
                const Vec3 head = parts::PointFor(entity, 0);
                if (parts::Finite(head)) {
                    report << Fmt(" head=%.2f,%.2f,%.2f", head.x, head.y, head.z);
                }
            }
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
    report << "aimbot       : " << ((m_config.aimEnabled || m_config.aimMode == 2) ? "on" : "off")
           << " state "
           << AimStateName() << " fov " << Fmt("%.0f", m_config.aimFov) << " smooth "
           << Fmt("%.1f", m_config.aimSmooth) << " max " << Fmt("%.0f", m_config.aimMaxDistance)
           << "\n";
    // Silent aim: the note names the field it resolved (or why it refused to write), which is the
    // one thing that cannot be told from the outside when the pin does nothing.
    report << "silent       : " << m_aimbot.SilentNote() << " | windows "
           << m_aimbot.SilentWindows() << "\n";
    // Rotation target (silent method 4): Matcha's write resolves the camera's "Part" child's
    // primitive. Report the live lookup plus what the camera's children are called so one run
    // says whether this client has such a child and, if not, what the children actually are.
    {
        std::string rotationNote;
        const uintptr_t primitive = m_game.CameraBasisPrimitive(&rotationNote);
        report << "rot target   : ";
        if (primitive != 0) {
            Vec3 position{};
            m_game.ReadVec3(primitive + RbxOffsets::PrimitivePosition, position);
            report << "camera \"Part\" primitive 0x" << std::hex << primitive << std::dec
                   << " pos " << Fmt("%.1f %.1f %.1f", position.x, position.y, position.z)
                   << " -> block +0x" << std::hex << RbxOffsets::PrimitiveRotation << std::dec
                   << "\n";
        } else {
            report << "none - " << rotationNote << "\n";
        }
    }
    // Rotation target discovery. Matcha resolves one instance by the name "Part" and writes its
    // primitive; which object that is in this game cannot be read out of its image, and rotating the
    // wrong one either does nothing or turns the view. Listing the local character's parts by name
    // (with the primitive and its position) shows in one run whether a part named "Part" exists at
    // all, and which part the aim point would need to belong to.
    {
        const uintptr_t model = m_game.LocalModel();
        if (model != 0) {
            const std::vector<uintptr_t> limbs = m_game.ModelPartPrimitives(model, 3);
            report << "local parts  : " << limbs.size();
            bool sawPart = false;
            for (uintptr_t primitive : limbs) {
                std::string name;
                if (!m_game.PrimitivePartName(primitive, name)) name = "?";
                if (name == "Part") sawPart = true;
            }
            report << (sawPart ? " (a part is literally named Part)" : " (no part named Part)") << "\n";
            for (uintptr_t primitive : limbs) {
                std::string name;
                if (!m_game.PrimitivePartName(primitive, name)) name = "?";
                Vec3 position{};
                m_game.ReadVec3(primitive + RbxOffsets::PrimitivePosition, position);
                report << "  part " << name << " primitive 0x" << std::hex << primitive << std::dec
                       << " pos " << Fmt("%.1f %.1f %.1f", position.x, position.y, position.z)
                       << "\n";
            }
        }
    }
    report << "reads        : " << m_game.ReadCallCount() << " total, "
           << Fmt("%.0f", m_performance.ReadsPerSecond()) << "/s\n";
    report << "writes       : " << m_game.WriteCount() << " total, "
           << m_game.WriteRefusedCount() << " refused (object changed), mouse service "
           << (m_game.MouseServiceIsLive() ? "live" : "not live") << "\n";
    report << "frame cap    : " << m_config.overlayFps << " fps\n";
    report << "core         : mocha_core " << ill_core_version()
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
