#include "trigger.hpp"

#include "offsets_roblox.hpp"
#include "parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr float kMinFovPx = 0.5f;

bool ClientPoint(HWND window, float& x, float& y) {
    POINT cursor{};
    if (!GetCursorPos(&cursor) || !ScreenToClient(window, &cursor)) return false;
    x = static_cast<float>(cursor.x);
    y = static_cast<float>(cursor.y);
    return true;
}

bool ClientSize(HWND window, float& width, float& height) {
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client)) return false;
    width = static_cast<float>(client.right - client.left);
    height = static_cast<float>(client.bottom - client.top);
    return width >= 64.0f && height >= 64.0f;
}

}  // namespace

void Trigger::StandDown(const char* reason) {
    m_state = reason;
    m_targetKey = 0;
    m_targetSince = 0.0;
}

void Trigger::Tick(Game& game, const Config& config, HWND window, bool running, double now,
                   const Friends& friends) {
    if (!config.triggerEnabled) {
        StandDown("disabled");
        return;
    }
    if (!running || !game.Status().resolved || !game.Status().viewUsable) {
        StandDown("waiting for chain");
        return;
    }
    if (window == nullptr || GetForegroundWindow() != window) {
        StandDown("game not foreground");
        return;
    }
    if ((GetAsyncKeyState(config.triggerKey) & 0x8000) == 0) {
        StandDown("key up");
        return;
    }

    float width = 0.0f;
    float height = 0.0f;
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    if (!ClientSize(window, width, height) || !ClientPoint(window, cursorX, cursorY)) {
        StandDown("no client rect");
        return;
    }

    const GameStatus& status = game.Status();
    const float fovPx = std::max(config.triggerFovPx, kMinFovPx);
    const float range = std::max(config.triggerRange, 1.0f);

    const Entity* best = nullptr;
    float bestDistance = 0.0f;

    for (const Entity& entity : game.Entities()) {
        if (!entity.valid || game.IsSelf(entity) || entity.model == 0) continue;
        if (!(entity.health > 0.0f) || !(entity.maxHealth > 0.0f)) continue;
        if (config.triggerTeamCheck && status.localTeamKnown && status.localTeam != 0 &&
            entity.teamKnown && entity.team != 0 && entity.team == status.localTeam) {
            continue;
        }
        if (config.triggerKnockCheck && entity.humanoid != 0) {
            unsigned char platformStand = 0;
            if (game.Read(entity.humanoid + RbxOffsets::HumanoidPlatformStand, platformStand) &&
                platformStand != 0) {
                continue;
            }
        }
        if (!entity.name.empty() && friends.IsFriend(entity.name)) continue;

        const Vec3 point = parts::PointFor(entity, config.triggerTargetPart);
        if (!parts::Finite(point)) continue;

        const Vec3 delta = point - status.cameraPosition;
        const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (!std::isfinite(distance) || distance > range) continue;

        float screenX = 0.0f;
        float screenY = 0.0f;
        if (!game.WorldToScreen(point, width, height, screenX, screenY)) continue;
        if (!std::isfinite(screenX) || !std::isfinite(screenY)) continue;

        const float cursorDistance = std::hypot(screenX - cursorX, screenY - cursorY);
        if (cursorDistance > fovPx) continue;

        if (best == nullptr || cursorDistance < bestDistance) {
            best = &entity;
            bestDistance = cursorDistance;
        }
    }

    if (best == nullptr) {
        StandDown("no target under cursor");
        return;
    }

    if (m_targetKey != best->model) {
        m_targetKey = best->model;
        m_targetSince = now;
    }

    const double delay = std::max(0, config.triggerDelayMs) / 1000.0;
    const double cooldown = std::max(0, config.triggerCooldownMs) / 1000.0;

    if (now - m_targetSince < delay) {
        m_state = "delay";
        return;
    }
    if (m_hasClicked && now - m_lastClick < cooldown) {
        m_state = "cooldown";
        return;
    }

    INPUT inputs[2]{};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (SendInput(2, inputs, sizeof(INPUT)) != 2) {
        m_state = "SendInput rejected";
        return;
    }

    m_lastClick = now;
    m_hasClicked = true;

    static char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "fired at %s (%.0f px)", best->name.c_str(), bestDistance);
    m_state = buffer;
}
