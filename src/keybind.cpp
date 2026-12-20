#include "keybind.hpp"

#include <windows.h>

#include "mocha_core.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

constexpr int kMaxVirtualKey = 0xFE;  // highest code GetAsyncKeyState documents
constexpr int kKeyCount = 0x100;

// Chip layout, in pixels. Presentation heuristics, not game data.
constexpr float kMinChipWidth = 24.0f;
constexpr float kChipTextPadding = 4.0f;
constexpr float kChipRounding = 4.0f;
constexpr int kStaleCaptureFrames = 2;  // undrawn frames before a capture is abandoned

// Volt palette from src/app.cpp, so the chip sits in the menu without linking to it.
constexpr ImU32 kChipBg = IM_COL32(0x14, 0x14, 0x14, 0xFF);
constexpr ImU32 kChipHoverBg = IM_COL32(0x22, 0x22, 0x22, 0xFF);
constexpr ImU32 kChipBorder = IM_COL32(0x36, 0x36, 0x36, 0xFF);
constexpr ImU32 kChipText = IM_COL32(0xCC, 0xCC, 0xCC, 0xFF);
constexpr ImU32 kChipHoverText = IM_COL32(0xE5, 0xE5, 0xE5, 0xFF);
constexpr ImU32 kCaptureBg = IM_COL32(0x2A, 0x22, 0x12, 0xFF);
constexpr ImU32 kCaptureBorder = IM_COL32(0xE2, 0xAD, 0x09, 0xFF);
constexpr ImU32 kCaptureText = IM_COL32(0xE2, 0xAD, 0x09, 0xFF);

// The keyboard snapshot lives in the Rust core (core/src/keys.rs): one GetAsyncKeyState pass per
// frame instead of one syscall per key per caller. The handle is created on first use and kept
// for the process lifetime, so no code path has to carry it around.
IllKeys* Keys() {
    static IllKeys* keys = ill_keys_new();
    return keys;
}

// One poll per drawn frame. Without an ImGui context (the --diag path) every caller samples,
// which is the same cost as the old GetAsyncKeyState-per-call and is not on a draw path.
void PollKeys() {
    static unsigned lastFrame = 0;
    static bool polled = false;
    IllKeys* keys = Keys();
    if (keys == nullptr) return;

    if (ImGui::GetCurrentContext() == nullptr) {
        ill_keys_poll(keys);
        return;
    }
    const unsigned frame = static_cast<unsigned>(ImGui::GetFrameCount());
    if (polled && frame == lastFrame) return;
    lastFrame = frame;
    polled = true;

    // Losing focus is the case where the stored state stops matching the keyboard: drop it so the
    // poll below records state instead of producing a press that never started.
    if (ImGui::GetIO().AppFocusLost) ill_keys_reset(keys);
    ill_keys_poll(keys);
}

// A capture needs its own edge table so binding a key does not consume the edge the app's hotkey
// poll wants for the same key.
bool g_scanPrev[kKeyCount] = {};

const int* g_captureTarget = nullptr;  // address of the field being rebound
int g_captureFrame = 0;                // last frame the capturing row drew itself
bool g_ignoreMouse = false;            // swallow the click that opened the capture

bool IsMouseKey(int vk) {
    return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
           vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
}

bool AnyMouseDown() {
    return keys::Down(VK_LBUTTON) || keys::Down(VK_RBUTTON) || keys::Down(VK_MBUTTON) ||
           keys::Down(VK_XBUTTON1) || keys::Down(VK_XBUTTON2);
}

void EndCapture() {
    g_captureTarget = nullptr;
    g_ignoreMouse = false;
}

void BeginCapture(const int* target) {
    g_captureTarget = target;
    g_ignoreMouse = true;  // the button that clicked the chip is still held
    g_captureFrame = ImGui::GetFrameCount();
    // Only a key pressed after this point binds, so nothing held at click time can bind.
    for (int vk = 1; vk <= kMaxVirtualKey; ++vk) {
        g_scanPrev[vk] = keys::Down(vk);
    }
}

// Edge against the capture's own snapshot, so binding a key does not consume the edge the
// app's hotkey poll (Pressed) wants for the same key.
bool ScanEdge(int vk) {
    const bool down = keys::Down(vk);
    const bool edge = down && !g_scanPrev[vk];
    g_scanPrev[vk] = down;
    return edge;
}

// Chip text in the reference recording's style: short, lowercase ("xbutton1", "rmb", "pgdn",
// "f10"). Never used for hotkey logic, only for what the chip prints.
const char* ChipName(int vk) {
    switch (vk) {
        case VK_LBUTTON: return "lmb";
        case VK_RBUTTON: return "rmb";
        case VK_MBUTTON: return "mmb";
        case VK_XBUTTON1: return "xbutton1";
        case VK_XBUTTON2: return "xbutton2";
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "control";
        case VK_MENU: case VK_LMENU: case VK_RMENU: return "alt";
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "shift";
        case VK_PRIOR: return "pgup";
        case VK_NEXT: return "pgdn";
        case VK_INSERT: return "insert";
        case VK_DELETE: return "del";
        case VK_OEM_3: return "tilde";
        default: break;
    }
    static char buffer[32] = {};
    const char* base = keys::Name(vk);
    std::size_t length = 0;
    for (; base[length] != '\0' && length + 1 < sizeof(buffer); ++length) {
        const char c = base[length];
        buffer[length] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    buffer[length] = '\0';
    return buffer;
}

}  // namespace

const char* keys::Name(int vk) {
    // Names come from the Rust core so the chip text and the state machine share one table; a
    // 32-byte buffer fits the longest name ("PRINTSCREEN" is 11).
    static char buffer[32] = {};
    if (ill_keys_name(vk, buffer, static_cast<int>(sizeof(buffer))) < 0) return "UNKNOWN";
    return buffer;
}

bool keys::Down(int vk) {
    if (vk < 1 || vk > kMaxVirtualKey) return false;
    PollKeys();
    return ill_keys_down(Keys(), vk) != 0;
}

bool keys::Pressed(int vk) {
    if (vk < 1 || vk > kMaxVirtualKey) return false;
    PollKeys();
    // Edge consumption, focus-loss handling and the previous-state table all live in the Rust
    // core now; one caller per frame takes the press.
    return ill_keys_pressed(Keys(), vk) != 0;
}

bool keys::Capturing() {
    if (g_captureTarget == nullptr) return false;
    if (ImGui::GetCurrentContext() != nullptr &&
        ImGui::GetFrameCount() - g_captureFrame > kStaleCaptureFrames) {
        // The panel that owned the capture went away; do not keep swallowing hotkeys.
        EndCapture();
        return false;
    }
    return true;
}

bool keys::Capture(const char* label, int& vk, float width) {
    if (label == nullptr) label = "";

    ImGui::PushID(label);
    ImGui::PushID(static_cast<const void*>(&vk));

    // Another row's capture cannot outlive its row either.
    if (g_captureTarget != nullptr && g_captureTarget != &vk &&
        ImGui::GetFrameCount() - g_captureFrame > kStaleCaptureFrames) {
        EndCapture();
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImGuiStyle& style = ImGui::GetStyle();

    const ImVec2 rowPos = ImGui::GetCursorScreenPos();
    const float rowWidth = std::max(ImGui::GetContentRegionAvail().x, kMinChipWidth);
    const float chipHeight = std::max(ImGui::GetFrameHeight(), 22.0f);

    float chipWidth = width;
    if (!(chipWidth >= kMinChipWidth)) chipWidth = kMinChipWidth;  // also rejects NaN
    if (chipWidth > rowWidth) chipWidth = rowWidth;

    const ImVec2 chipPos(rowPos.x + rowWidth - chipWidth, rowPos.y);
    const ImVec2 chipMax(chipPos.x + chipWidth, chipPos.y + chipHeight);

    draw->AddText(ImVec2(rowPos.x, chipPos.y + (chipHeight - ImGui::GetTextLineHeight()) * 0.5f),
                  ImGui::GetColorU32(ImGuiCol_Text), label);

    ImGui::SetCursorScreenPos(chipPos);
    const bool clicked =
        ImGui::InvisibleButton("##chip", ImVec2(chipWidth, chipHeight), ImGuiButtonFlags_MouseButtonLeft);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = (g_captureTarget == &vk);

    bool changed = false;

    if (clicked) {
        if (active) {
            EndCapture();
        } else {
            BeginCapture(&vk);
        }
    } else if (g_captureTarget == &vk) {
        g_captureFrame = ImGui::GetFrameCount();

        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !hovered) {
            // A click aimed at another control: abort instead of binding MOUSE1 to it.
            EndCapture();
        } else {
            if (g_ignoreMouse && !AnyMouseDown()) g_ignoreMouse = false;

            int bound = 0;
            bool cancelled = false;
            for (int code = 1; code <= kMaxVirtualKey; ++code) {
                if (!ScanEdge(code)) continue;
                if (code == VK_ESCAPE) {
                    cancelled = true;
                    break;
                }
                if (g_ignoreMouse && IsMouseKey(code)) continue;
                bound = code;
                break;
            }

            if (cancelled) {
                EndCapture();
            } else if (bound != 0) {
                changed = (vk != bound);
                vk = bound;
                EndCapture();
            }
        }
    }

    const bool capturing = (g_captureTarget == &vk);
    ImU32 fill = kChipBg;
    ImU32 border = kChipBorder;
    ImU32 textColor = kChipText;
    if (capturing) {
        fill = kCaptureBg;
        border = kCaptureBorder;
        textColor = kCaptureText;
    } else if (hovered) {
        fill = kChipHoverBg;
        textColor = kChipHoverText;
    }

    draw->AddRectFilled(chipPos, chipMax, fill, kChipRounding);
    draw->AddRect(chipPos, chipMax, border, kChipRounding, 0, 1.0f);

    const char* text = capturing ? "press a key" : ChipName(vk);
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    float textX = chipPos.x + (chipWidth - textSize.x) * 0.5f;
    if (textX < chipPos.x + kChipTextPadding) textX = chipPos.x + kChipTextPadding;
    const ImVec2 textPos(textX, chipPos.y + (chipHeight - textSize.y) * 0.5f);

    if (capturing) {
        // Slow pulse, so the row reads as waiting for input without a second label.
        const float phase = std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f) * 0.5f + 0.5f;
        const ImU32 alpha = static_cast<ImU32>(165.0f + 90.0f * phase);
        textColor = (textColor & ~static_cast<ImU32>(IM_COL32_A_MASK)) | (alpha << IM_COL32_A_SHIFT);
    }

    draw->PushClipRect(chipPos, chipMax, true);
    draw->AddText(textPos, textColor, text);
    draw->PopClipRect();

    if (hovered && !capturing) {
        ImGui::SetTooltip("Click, then press a key. Esc cancels.");
    }

    ImGui::SetCursorScreenPos(ImVec2(rowPos.x, rowPos.y + chipHeight + style.ItemSpacing.y));

    ImGui::PopID();
    ImGui::PopID();
    return changed;
}
