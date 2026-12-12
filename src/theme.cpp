#include "theme.hpp"

#include <windows.h>

namespace {

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size,
                        nullptr, nullptr);
    return out;
}

std::string Utf8Path(const std::filesystem::path& path) { return Narrow(path.wstring()); }

}  // namespace

CoreTheme::CoreTheme() : m_theme(ill_theme_new()) {}

CoreTheme::~CoreTheme() { ill_theme_free(m_theme); }

uint32_t CoreTheme::Rgb(int index, uint32_t fallback) const {
    const int value = ill_theme_get(m_theme, index);
    return value < 0 ? fallback : static_cast<uint32_t>(value);
}

bool CoreTheme::Set(int index, uint32_t rgb) {
    return ill_theme_set(m_theme, index, static_cast<int>(rgb & 0xFFFFFFu)) == 0;
}

int CoreTheme::TokenCount() const { return ill_theme_token_count(); }

int CoreTheme::PresetCount() const { return ill_theme_preset_count(); }

std::string CoreTheme::TokenName(int index) const {
    char buffer[64]{};
    if (ill_theme_token_name(index, buffer, static_cast<int>(sizeof(buffer))) < 0) return {};
    return std::string(buffer);
}

std::string CoreTheme::PresetName(int index) const {
    char buffer[64]{};
    if (ill_theme_preset_name(index, buffer, static_cast<int>(sizeof(buffer))) < 0) return {};
    return std::string(buffer);
}

bool CoreTheme::ApplyPreset(int index) { return ill_theme_apply_preset(m_theme, index) == 0; }

uint32_t CoreTheme::AccentBright() const {
    const int value = ill_theme_accent_bright(m_theme);
    return value < 0 ? 0 : static_cast<uint32_t>(value);
}

uint32_t CoreTheme::AccentSoft() const {
    const int value = ill_theme_accent_soft(m_theme);
    return value < 0 ? 0 : static_cast<uint32_t>(value);
}

bool CoreTheme::Save(const std::filesystem::path& path) const {
    return ill_theme_save(m_theme, Utf8Path(path).c_str()) == 0;
}

int CoreTheme::Load(const std::filesystem::path& path) {
    return ill_theme_load(m_theme, Utf8Path(path).c_str());
}

uint32_t ThemeMix(uint32_t from, uint32_t to, float amount) {
    const int value = ill_theme_mix_rgb(static_cast<int>(from & 0xFFFFFFu),
                                        static_cast<int>(to & 0xFFFFFFu), amount);
    return value < 0 ? from : static_cast<uint32_t>(value);
}

uint32_t ThemeLighten(uint32_t rgb, float amount) {
    const int value = ill_theme_lighten_rgb(static_cast<int>(rgb & 0xFFFFFFu), amount);
    return value < 0 ? rgb : static_cast<uint32_t>(value);
}

uint32_t ThemeDarken(uint32_t rgb, float amount) {
    return ThemeMix(rgb, 0x000000u, amount);
}
