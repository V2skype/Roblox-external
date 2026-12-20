#include "ui.hpp"

#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace LoaderUi {
namespace {

// Same palette as the overlay's menu, measured off the reference recording.
const ImVec4 kWindowBg(0x18 / 255.0f, 0x17 / 255.0f, 0x1D / 255.0f, 1.0f);
const ImVec4 kPanelBg(0x21 / 255.0f, 0x20 / 255.0f, 0x25 / 255.0f, 1.0f);
const ImVec4 kPanelHover(0x27 / 255.0f, 0x26 / 255.0f, 0x2C / 255.0f, 1.0f);
const ImVec4 kBorder(0x2D / 255.0f, 0x2C / 255.0f, 0x31 / 255.0f, 1.0f);
const ImVec4 kBorderStrong(0x37 / 255.0f, 0x36 / 255.0f, 0x3C / 255.0f, 1.0f);
const ImVec4 kAccent(0xB6 / 255.0f, 0x07 / 255.0f, 0xAE / 255.0f, 1.0f);
const ImVec4 kAccentBright(0xD3 / 255.0f, 0x1A / 255.0f, 0xCB / 255.0f, 1.0f);
const ImVec4 kTextPrimary(0xE6 / 255.0f, 0xE5 / 255.0f, 0xEA / 255.0f, 1.0f);
const ImVec4 kTextMuted(0x8A / 255.0f, 0x89 / 255.0f, 0x8F / 255.0f, 1.0f);
const ImVec4 kTextFaint(0x5E / 255.0f, 0x5D / 255.0f, 0x64 / 255.0f, 1.0f);
const ImVec4 kOk(0x3E / 255.0f, 0xC1 / 255.0f, 0x76 / 255.0f, 1.0f);
const ImVec4 kBad(0xE5 / 255.0f, 0x4B / 255.0f, 0x4B / 255.0f, 1.0f);
const ImVec4 kWarn(0xE0 / 255.0f, 0xA8 / 255.0f, 0x30 / 255.0f, 1.0f);

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 0)), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                            size, nullptr, nullptr);
    }
    return out;
}

// The Mocha cup mark, drawn the same way the overlay HUD draws it, so the loader and the in-game
// pill carry the same glyph without depending on a texture.
void DrawEmblem(ImDrawList* draw, ImVec2 center, float radius, ImU32 line, ImU32 fill) {
    (void)fill;
    const float r = std::max(radius, 3.0f);
    const float stroke = std::max(r * 0.085f, 1.1f);
    auto P = [&](float u, float v) {
        return ImVec2(center.x + (u - 0.5f) * 2.0f * r, center.y + (v - 0.5f) * 2.0f * r);
    };

    draw->PathClear();
    draw->PathLineTo(P(0.235f, 0.420f));
    draw->PathLineTo(P(0.255f, 0.660f));
    draw->PathBezierCubicCurveTo(P(0.275f, 0.790f), P(0.645f, 0.790f), P(0.665f, 0.660f));
    draw->PathLineTo(P(0.685f, 0.420f));
    draw->PathStroke(line, 0, stroke);
    draw->AddLine(P(0.235f, 0.420f), P(0.685f, 0.420f), line, stroke);

    draw->PathClear();
    draw->PathArcTo(P(0.700f, 0.545f), 0.105f * 2.0f * r, -1.361f, 1.361f, 16);
    draw->PathStroke(line, 0, stroke);

    const float steamX[2] = {0.385f, 0.535f};
    for (float sx : steamX) {
        draw->PathClear();
        for (int step = 0; step <= 16; ++step) {
            const float t = static_cast<float>(step) / 16.0f;
            const float y = 0.340f - t * 0.230f;
            const float x = sx + 0.026f * std::sin(t * 6.2831853f);
            draw->PathLineTo(P(x, y));
        }
        draw->PathStroke(line, 0, stroke);
    }
}

void SectionLabel(const char* text) {
    ImGui::Spacing();
    ImGui::TextColored(kTextFaint, "%s", text);
}

// One selectable mode card. Drawn by hand rather than as a checkbox so the whole card is the hit
// target and the accent border reads clearly at a glance.
bool ModeCard(const char* id, const char* title, const char* tag, const char* body, bool selected,
              bool enabled, const ImVec2& size) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered() && enabled;
    const bool clicked = ImGui::IsItemClicked() && enabled;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 max(origin.x + size.x, origin.y + size.y);
    const ImU32 bg = ImGui::GetColorU32(selected ? kPanelHover : (hovered ? kPanelHover : kPanelBg));
    const ImU32 border = ImGui::GetColorU32(selected ? kAccent : (hovered ? kBorderStrong : kBorder));
    draw->AddRectFilled(origin, max, bg, 8.0f);
    draw->AddRect(origin, max, border, 8.0f, 0, selected ? 1.6f : 1.0f);

    const ImU32 titleColor =
        ImGui::GetColorU32(enabled ? (selected ? kTextPrimary : kTextMuted) : kTextFaint);
    draw->AddText(ImVec2(origin.x + 14.0f, origin.y + 12.0f), titleColor, title);

    const ImVec2 titleSize = ImGui::CalcTextSize(title);
    draw->AddText(ImVec2(origin.x + 22.0f + titleSize.x, origin.y + 13.0f),
                  ImGui::GetColorU32(enabled ? kTextFaint : ImVec4(0.30f, 0.29f, 0.32f, 1.0f)), tag);

    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.92f,
                  ImVec2(origin.x + 14.0f, origin.y + 38.0f),
                  ImGui::GetColorU32(enabled ? kTextMuted : kTextFaint), body, nullptr,
                  size.x - 28.0f);

    if (selected) {
        draw->AddCircleFilled(ImVec2(max.x - 14.0f, origin.y + 14.0f), 3.5f,
                              ImGui::GetColorU32(kAccentBright));
    }
    if (!enabled) {
        draw->AddText(ImVec2(origin.x + 14.0f, max.y - 20.0f),
                      ImGui::GetColorU32(ImVec4(0.42f, 0.41f, 0.45f, 1.0f)),
                      "requires the driver");
    }
    return clicked;
}

void StatusDot(ImVec4 color) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    draw->AddCircleFilled(ImVec2(pos.x + 4.0f, pos.y + ImGui::GetTextLineHeight() * 0.5f), 3.5f,
                          ImGui::GetColorU32(color));
    ImGui::Dummy(ImVec2(14.0f, ImGui::GetTextLineHeight()));
    ImGui::SameLine();
}

bool AccentButton(const char* label, const ImVec2& size, bool enabled) {
    if (!enabled) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.45f);
        ImGui::PushStyleColor(ImGuiCol_Button, kPanelBg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kPanelBg);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, kPanelBg);
        ImGui::PushStyleColor(ImGuiCol_Text, kTextFaint);
        ImGui::Button(label, size);
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();
        return false;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccentBright);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return pressed;
}

void Probe(State& state) {
    state.probe = Loader::Driver::Probe();
    state.probeAttempted = true;
}

void Launch(State& state) {
    if (state.runningPid != 0) {
        state.status = L"overlay already running (pid " + std::to_wstring(state.runningPid) +
                       L"); close it before launching another";
        state.statusBad = true;
        return;
    }
    if (!state.overlayPresent) {
        state.status = L"mocha.exe is not next to the loader";
        state.statusBad = true;
        return;
    }
    if (state.mode == Loader::Mode::Kernel && !state.probe.present) {
        state.status = L"kernel mode needs the driver: " + state.probe.message;
        state.statusBad = true;
        return;
    }

    const Loader::SpawnResult spawn = Loader::SpawnOverlay(state.mode);
    state.status = spawn.message;
    state.statusBad = !spawn.ok;
    if (spawn.ok && spawn.pid != 0) {
        state.launched = true;
        state.runningPid = spawn.pid;
    }
}

}  // namespace

void ApplyTheme() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(18.0f, 16.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 9.0f);
    style.ItemInnerSpacing = ImVec2(7.0f, 6.0f);
    style.WindowRounding = 0.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.ScrollbarSize = 8.0f;
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 1.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = kTextPrimary;
    colors[ImGuiCol_TextDisabled] = kTextFaint;
    colors[ImGuiCol_WindowBg] = kWindowBg;
    colors[ImGuiCol_ChildBg] = kPanelBg;
    colors[ImGuiCol_PopupBg] = kPanelBg;
    colors[ImGuiCol_Border] = kBorder;
    colors[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_FrameBg] = ImVec4(0x1C / 255.0f, 0x1B / 255.0f, 0x22 / 255.0f, 1.0f);
    colors[ImGuiCol_FrameBgHovered] = kPanelHover;
    colors[ImGuiCol_FrameBgActive] = kBorderStrong;
    colors[ImGuiCol_Button] = kPanelBg;
    colors[ImGuiCol_ButtonHovered] = kPanelHover;
    colors[ImGuiCol_ButtonActive] = kBorderStrong;
    colors[ImGuiCol_Header] = kPanelHover;
    colors[ImGuiCol_HeaderHovered] = kBorderStrong;
    colors[ImGuiCol_HeaderActive] = kAccent;
    colors[ImGuiCol_CheckMark] = kAccentBright;
    colors[ImGuiCol_SliderGrab] = kAccent;
    colors[ImGuiCol_SliderGrabActive] = kAccentBright;
    colors[ImGuiCol_Separator] = kBorder;
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = kBorderStrong;
}

void Init(State& state) {
    state.overlayPath = Loader::OverlayPath();
    state.overlayPresent = !state.overlayPath.empty();
    state.runningPid = Loader::RunningOverlayPid();
    Probe(state);
    state.nextProbe = ImGui::GetTime() + 2.5;
}

bool Draw(State& state) {
    bool close = false;

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("##loader", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

    // ---- header -------------------------------------------------------------------------------
    {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        DrawEmblem(draw, ImVec2(origin.x + 14.0f, origin.y + 17.0f), 13.0f,
                   ImGui::GetColorU32(kAccentBright), ImGui::GetColorU32(kAccentBright));
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 1.30f,
                      ImVec2(origin.x + 38.0f, origin.y + 3.0f),
                      ImGui::GetColorU32(kTextPrimary), "MOCHA");
        draw->AddText(ImVec2(origin.x + 39.0f, origin.y + 26.0f),
                      ImGui::GetColorU32(kTextFaint), "external loader");
        ImGui::Dummy(ImVec2(0.0f, 44.0f));
        ImGui::Separator();
    }

    ImGui::TextColored(kTextMuted, "Choose how the overlay talks to the game, then launch it.");
    ImGui::Spacing();

    const float width = ImGui::GetContentRegionAvail().x;
    const float gap = 10.0f;
    const ImVec2 cardSize((width - gap) * 0.5f, 128.0f);

    // ---- mode cards --------------------------------------------------------------------------
    SectionLabel("MEMORY MODE");
    if (ModeCard("##mode_user", "USER MODE", "DEFAULT",
                 "OpenProcess + ReadProcessMemory.\nNo driver needed. Works with the same rights\n"
                 "the overlay has always used.",
                 state.mode == Loader::Mode::Usermode, true, cardSize)) {
        state.mode = Loader::Mode::Usermode;
    }
    ImGui::SameLine(0.0f, gap);
    if (ModeCard("##mode_kernel", "KERNEL MODE", "DRIVER",
                 "IOCTL to \\\\.\\Mocha for reads\nand writes; module base straight from\n"
                 "the kernel, so no target handle.\nNeeds the driver loaded.",
                 state.mode == Loader::Mode::Kernel, state.probe.present, cardSize)) {
        state.mode = Loader::Mode::Kernel;
    }

    // ---- driver state ------------------------------------------------------------------------
    SectionLabel("KERNEL DRIVER");
    StatusDot(state.probe.present ? kOk : (state.probe.error == ERROR_ACCESS_DENIED ? kWarn : kBad));
    ImGui::TextColored(state.probe.present ? kOk : kTextMuted, "%s", Narrow(state.probe.message).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Re-check")) {
        Probe(state);
        state.nextProbe = ImGui::GetTime() + 2.5;
    }

    // Driver loaded after the loader was opened: pick it up without a click.
    if (state.mode == Loader::Mode::Kernel && !state.probe.present &&
        ImGui::GetTime() >= state.nextProbe) {
        Probe(state);
        state.nextProbe = ImGui::GetTime() + 2.5;
    }

    // ---- overlay file ------------------------------------------------------------------------
    SectionLabel("OVERLAY");
    StatusDot(state.overlayPresent ? kOk : kBad);
    if (state.overlayPresent) {
        ImGui::TextColored(kTextMuted, "%s", Narrow(state.overlayPath).c_str());
    } else {
        ImGui::TextColored(kBad, "mocha.exe not found next to the loader");
    }

    // ---- footer ------------------------------------------------------------------------------
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool kernelBlocked = state.mode == Loader::Mode::Kernel && !state.probe.present;
    const bool canLaunch = state.overlayPresent && state.runningPid == 0 && !kernelBlocked;
    if (AccentButton(state.runningPid != 0 ? "Already running" : "Launch",
                     ImVec2(150.0f, 34.0f), canLaunch)) {
        Launch(state);
    }
    ImGui::SameLine();
    if (ImGui::Button("Exit", ImVec2(90.0f, 34.0f))) close = true;

    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.0f);
    ImGui::AlignTextToFramePadding();
    if (!state.status.empty()) {
        ImGui::TextColored(state.statusBad ? kBad : kOk, "%s", Narrow(state.status).c_str());
    } else if (kernelBlocked) {
        ImGui::TextColored(kWarn, "kernel mode unavailable until the driver answers");
    } else if (state.runningPid != 0) {
        ImGui::TextColored(kTextMuted, "running as pid %lu", state.runningPid);
    } else {
        ImGui::TextColored(kTextFaint, "launches with --mode %s",
                           state.mode == Loader::Mode::Kernel ? "kernel" : "usermode");
    }

    // A successful launch closes the loader: the overlay owns the screen from then on.
    if (state.launched) close = true;

    ImGui::End();
    return close;
}

}  // namespace LoaderUi
