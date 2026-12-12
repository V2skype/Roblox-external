#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

#include "illuminati_core.h"

// Token indices, mirroring core/src/theme.rs. Everything that paints the menu resolves its colour
// through CoreTheme::Rgb()/Color() instead of a literal, so a preset file or a colour picker really
// changes the whole menu and not just the accent.
namespace ThemeToken {
constexpr int Background = 0;
constexpr int Panel = 1;
constexpr int Field = 2;
constexpr int Border = 3;
constexpr int BorderStrong = 4;
constexpr int Accent = 5;
constexpr int Text = 6;
constexpr int Muted = 7;
constexpr int Count = 8;
}  // namespace ThemeToken

// RAII owner of the Rust theme document. The palette itself (tokens, presets, derived accent and
// preset files) lives in the Rust core; this class is the typed front door for it.
class CoreTheme {
public:
    CoreTheme();
    ~CoreTheme();
    CoreTheme(const CoreTheme&) = delete;
    CoreTheme& operator=(const CoreTheme&) = delete;

    // False when the Rust core refused to create a document. The menu then falls back to the
    // measured defaults in app.cpp rather than drawing with uninitialised colours.
    bool Valid() const { return m_theme != nullptr; }

    // 0xRRGGBB, or `fallback` when the core cannot answer.
    uint32_t Rgb(int index, uint32_t fallback = 0) const;
    bool Set(int index, uint32_t rgb);
    int TokenCount() const;
    int PresetCount() const;

    // "" when the index is out of range or the name does not fit the buffer.
    std::string TokenName(int index) const;
    std::string PresetName(int index) const;

    bool ApplyPreset(int index);
    uint32_t AccentBright() const;
    uint32_t AccentSoft() const;

    // Preset files. Paths are UTF-8, as the ABI documents.
    bool Save(const std::filesystem::path& path) const;
    // Token count applied, or -1.
    int Load(const std::filesystem::path& path);

private:
    IllTheme* m_theme = nullptr;
};

// Colour arithmetic owned by the core, so the overlay never re-implements channel maths.
// Both fall back to the input colour when the call is refused, which keeps a bad value from
// turning into black.
uint32_t ThemeMix(uint32_t from, uint32_t to, float amount);
uint32_t ThemeLighten(uint32_t rgb, float amount);
uint32_t ThemeDarken(uint32_t rgb, float amount);
