#include "hover.hpp"

#include "parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

bool ClientSize(HWND window, float& width, float& height) {
    RECT rectangle{};
    if (window == nullptr || !GetClientRect(window, &rectangle)) return false;
    width = static_cast<float>(rectangle.right - rectangle.left);
    height = static_cast<float>(rectangle.bottom - rectangle.top);
    return width > 1.0f && height > 1.0f;
}

// Cursor position in client pixels. Screenshot/DPI aware the same way the aimbot's copy is:
// ScreenToClient works in physical pixels for a per-monitor-v2 process.
bool CursorInClient(HWND window, float& x, float& y) {
    POINT point{};
    if (!GetCursorPos(&point)) return false;
    if (!ScreenToClient(window, &point)) return false;
    x = static_cast<float>(point.x);
    y = static_cast<float>(point.y);
    return true;
}

}  // namespace

void Hover::Tick(Game& game, const Config& config, HWND window, bool running, bool menuOpen) {
    m_hasTarget = false;

    if (!config.hoverEnabled) {
        m_state = "off";
        return;
    }
    if (!running || menuOpen) {
        m_state = "paused";
        return;
    }
    if (!config.aimEnabled || (GetAsyncKeyState(config.aimKey) & 0x8000) == 0) {
        // The aimbot is not holding the cursor; hovering may drive it.
    } else {
        m_state = "aimbot holding";
        return;
    }
    if (window == nullptr || GetForegroundWindow() != window) {
        m_state = "game not foreground";
        return;
    }
    const GameStatus& status = game.Status();
    if (!status.resolved || !status.viewUsable) {
        m_state = "waiting for view matrix";
        return;
    }

    float width = 0.0f;
    float height = 0.0f;
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    if (!ClientSize(window, width, height) || !CursorInClient(window, cursorX, cursorY)) {
        m_state = "no client rect";
        return;
    }
    if (cursorX < 0.0f || cursorY < 0.0f || cursorX > width || cursorY > height) {
        m_state = "cursor outside";
        return;
    }

    const float radius = std::clamp(config.hoverRadius, 2.0f, 400.0f);
    const float speed = std::clamp(config.hoverSpeed, 0.5f, 40.0f);

    const Entity* best = nullptr;
    float bestScreenX = 0.0f;
    float bestScreenY = 0.0f;
    float bestDistance = radius;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid || entity.isLocal) continue;
        if (entity.health <= 0.0f) continue;
        if (config.aimTeamCheck && entity.teamKnown && status.localTeamKnown &&
            entity.team == status.localTeam) {
            continue;
        }
        const Vec3 point = parts::PointFor(entity, config.aimTargetPart);
        if (!parts::Finite(point)) continue;
        float sx = 0.0f;
        float sy = 0.0f;
        if (!game.WorldToScreen(point, width, height, sx, sy)) continue;
        if (!std::isfinite(sx) || !std::isfinite(sy)) continue;
        const float distance = std::hypot(sx - cursorX, sy - cursorY);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = &entity;
            bestScreenX = sx;
            bestScreenY = sy;
        }
    }

    if (best == nullptr) {
        m_state = "no target in radius";
        return;
    }

    m_hasTarget = true;
    m_screenX = bestScreenX;
    m_screenY = bestScreenY;

    const float deltaX = bestScreenX - cursorX;
    const float deltaY = bestScreenY - cursorY;
    const float remaining = std::hypot(deltaX, deltaY);
    if (remaining <= 1.5f) {
        m_state = "on target";
        return;
    }

    // Walk a fixed number of pixels along the line to the target. Relative movement is what the
    // game sees for a hand on a raw-input mouse; an absolute SetCursorPos jump would be a teleport.
    const float travel = std::min(speed, remaining);
    const float scale = travel / remaining;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(std::lround(deltaX * scale));
    input.mi.dy = static_cast<LONG>(std::lround(deltaY * scale));
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    if (input.mi.dx == 0 && input.mi.dy == 0) {
        m_state = "on target";
        return;
    }
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        m_state = "SendInput rejected";
        return;
    }

    static char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "hovering %s (%.0f px)", best->name.c_str(),
                  bestDistance);
    m_state = buffer;
}
