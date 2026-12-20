// roblox_quick - the lean external: one panel with silent aim and ESP, nothing else.
//
// Same tested modules as the full tool (Target, Game, Aimbot's silent paths, DrawEsp, Overlay),
// wired directly instead of through App, so the whole feature set is what the panel shows:
//   * ESP: boxes / names / health / distance / skeleton from the engine's own view matrix.
//   * Silent aim: method combo (Forced Magic-Bullet, Redirection, Rotation, Legacy, Experimental),
//     FOV gate, hit chance and target part. Aim logic and all write validation live in aim.cpp.
// No movement, triggerbot, radar, world edits or config persistence.
//
// Insert toggles the panel (rebindable with the key chip in the panel). The silent-aim enable also
// has its own rebindable toggle key. While the panel is open the overlay takes clicks (no focus
// steal) and the aimbot tick is paused, so a toggle can never be flipped while a shot is being
// redirected.

#include "aim.hpp"
#include "config.hpp"
#include "esp.hpp"
#include "game.hpp"
#include "keybind.hpp"
#include "offsets_roblox.hpp"
#include "overlay.hpp"
#include "parts.hpp"
#include "syscall.hpp"
#include "target.hpp"

#include "imgui.h"

#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

namespace {

constexpr int kDefaultMenuKey = VK_INSERT;
constexpr int kDefaultAimToggleKey = VK_F2;

RECT ClientRectOnScreen(HWND window) {
    RECT client{};
    if (window == nullptr || !GetClientRect(window, &client)) return RECT{};
    POINT topLeft{client.left, client.top};
    POINT bottomRight{client.right, client.bottom};
    ClientToScreen(window, &topLeft);
    ClientToScreen(window, &bottomRight);
    return RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
}

// Same box the full tool uses when no client rect is available, so the panel is visible while
// Roblox is not in the foreground.
RECT FallbackRect() { return RECT{60, 60, 60 + 780, 60 + 640}; }

std::wstring ExeDirectory() {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return {};
    std::wstring file(path, length);
    const std::size_t slash = file.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    return file.substr(0, slash + 1);
}

// Diagnostics snapshot written next to the exe while the tool runs: the same state the panel
// shows, plus every entity with its team, health and screen position, so a silent-aim or
// team-check failure can be read from disk without a screenshot. Overwritten each pass; nothing
// is sent anywhere.
void WriteStateLog(const Config& config, const Aimbot& aim, const Game& game, bool menuOpen,
                   bool canUse, const TargetStatus& target, bool cursorKnown, float cursorX,
                   float cursorY, float clientWidth, float clientHeight) {
    static std::wstring path;
    if (path.empty()) {
        const std::wstring dir = ExeDirectory();
        if (dir.empty()) return;
        path = dir + L"quick_state.txt";
    }
    const GameStatus& status = game.Status();
    const bool foreground = IsGameForeground(target.window);
    const HWND foregroundHwnd = GetForegroundWindow();
    char foregroundClass[96]{};
    if (foregroundHwnd != nullptr) {
        GetClassNameA(foregroundHwnd, foregroundClass, sizeof(foregroundClass));
    }
    const char* stateText = menuOpen ? (config.aimEnabled ? "paused - panel open" : "disabled")
                                     : AimStateName();
    char line[1024];
    std::string text;
    std::snprintf(line, sizeof(line),
                  "aim enabled=%d menuOpen=%d canUse=%d write=%d state=\"%s\"\n"
                  "note \"%s\"\n"
                  "search \"%s\"\n"
                  "build id=\"%s\" match=%d resolved=%d chain=\"%s\"\n"
                  "window=%p foreground=%d fgWindow=%p fgClass=\"%s\"\n"
                  "cursorKnown=%d cursor=%.0f,%.0f size=%.0f x %.0f\n"
                  "method=%d fov=%.0f teamCheck=%d hitChance=%d targetPart=%d maxDist=%.0f\n"
                  "mouseService=0x%llX camera=0x%llX cameraType=%d\n"
                  "teams localKnown=%d local=0x%llX\n"
                  "entities=%d entityNote=\"%s\"\n",
                  config.aimEnabled ? 1 : 0, menuOpen ? 1 : 0, canUse ? 1 : 0,
                  target.CanWrite() ? 1 : 0, stateText, aim.SilentNote(), aim.SearchNote(),
                  status.buildId.c_str(), status.buildMatches ? 1 : 0, status.resolved ? 1 : 0,
                  status.failReason.empty() ? "ok" : status.failReason.c_str(),
                  static_cast<const void*>(target.window), foreground ? 1 : 0,
                  static_cast<const void*>(foregroundHwnd), foregroundClass,
                  cursorKnown ? 1 : 0, static_cast<double>(cursorX), static_cast<double>(cursorY),
                  static_cast<double>(clientWidth), static_cast<double>(clientHeight),
                  config.silentMethod, static_cast<double>(config.silentFov),
                  config.aimTeamCheck ? 1 : 0, config.aimHitChance, config.aimTargetPart,
                  static_cast<double>(config.aimMaxDistance),
                  static_cast<unsigned long long>(game.MouseServiceAddress()),
                  static_cast<unsigned long long>(status.camera),
                  [&] {
                      int type = -1;
                      if (status.camera != 0 && game.Read(status.camera + RbxOffsets::CameraType, type))
                          return type;
                      return -1;
                  }(),
                  status.localTeamKnown ? 1 : 0,
                  static_cast<unsigned long long>(status.localTeam),
                  static_cast<int>(game.Entities().size()),
                  status.entityNote.c_str());
    text += line;
    int listed = 0;
    for (const Entity& entity : game.Entities()) {
        if (listed >= 32) break;
        ++listed;
        float sx = 0.0f;
        float sy = 0.0f;
        const bool onScreen = game.WorldToScreen(entity.center, clientWidth, clientHeight, sx, sy);
        // The box is drawn from `center`, but silent aim aims at the head point (parts::PointFor
        // part 0: the Head bone when present, else the top of the box). Printing both tells
        // whether the aim point was outside the ring while the box was inside it.
        const Vec3 head = parts::PointFor(entity, 0);
        float hx = 0.0f;
        float hy = 0.0f;
        const bool headOnScreen = game.WorldToScreen(head, clientWidth, clientHeight, hx, hy);
        const float headDist =
            cursorKnown && headOnScreen ? std::hypot(hx - cursorX, hy - cursorY) : -1.0f;
        const bool headInFov = headOnScreen && headDist >= 0.0f && headDist <= config.silentFov;
        const bool sameTeam = status.localTeam != 0 && entity.teamKnown && entity.team == status.localTeam;
        std::snprintf(line, sizeof(line),
                      "  #%d name=\"%s\" team=0x%llX teamKnown=%d sameTeam=%d health=%.1f max=%.1f "
                      "local=%d valid=%d screen=%d,%.0f,%.0f cursorDist=%.0f centerDist=%.1f "
                      "head=%d,%.0f,%.0f headDist=%.0f inFov=%d\n",
                      listed, entity.name.c_str(), static_cast<unsigned long long>(entity.team),
                      entity.teamKnown ? 1 : 0, sameTeam ? 1 : 0,
                      static_cast<double>(entity.health), static_cast<double>(entity.maxHealth),
                      entity.isLocal ? 1 : 0, entity.valid ? 1 : 0, onScreen ? 1 : 0,
                      static_cast<double>(sx), static_cast<double>(sy),
                      cursorKnown && onScreen ? std::hypot(sx - cursorX, sy - cursorY) : -1.0,
                      std::hypot(entity.center.x - status.cameraPosition.x,
                                entity.center.y - status.cameraPosition.y,
                                entity.center.z - status.cameraPosition.z),
                      headOnScreen ? 1 : 0, static_cast<double>(hx), static_cast<double>(hy),
                      static_cast<double>(headDist), headInFov ? 1 : 0);
        text += line;
    }

    // Keep the last snapshot taken while the game was focused and the panel was closed. Alt-tab
    // (to read this file, for example) flips the live state to "game not foreground" within half
    // a second, which previously erased the only in-game evidence; this tail survives that.
    static std::string lastPlay;
    if (foreground && !menuOpen) {
        lastPlay = text;
        static std::wstring logPath;
        if (logPath.empty()) {
            const std::wstring dir = ExeDirectory();
            if (!dir.empty()) logPath = dir + L"quick_aim.log";
        }
        static bool logOpened = false;
        static std::string lastKey;
        char key[512];
        std::snprintf(key, sizeof(key), "%s|%s|%s", stateText, aim.SilentNote(), aim.SearchNote());
        if (!logPath.empty() && (lastKey != key)) {
            lastKey = key;
            std::ofstream log(logPath,
                              logOpened ? (std::ios::app | std::ios::binary)
                                        : (std::ios::trunc | std::ios::binary));
            logOpened = true;
            if (log) {
                log << "t=" << (GetTickCount64() / 1000.0) << "s state=\"" << stateText << "\" search=\""
                    << aim.SearchNote() << "\" note=\"" << aim.SilentNote() << "\" cursor="
                    << static_cast<int>(cursorX) << "," << static_cast<int>(cursorY) << "\n";
            }
        }
    }
    std::string output = text;
    if (!lastPlay.empty() && !(foreground && !menuOpen)) {
        output += "\n--- last in-game snapshot (taken while focused, panel closed) ---\n";
        output += lastPlay;
    }
    std::ofstream file(path, std::ios::trunc | std::ios::binary);
    if (file) file << output;
}

bool CursorInClient(HWND window, float& x, float& y) {
    POINT cursor{};
    if (window == nullptr || !GetCursorPos(&cursor) || !ScreenToClient(window, &cursor)) return false;
    x = static_cast<float>(cursor.x);
    y = static_cast<float>(cursor.y);
    return true;
}

const char* const kMethodNames[kSilentMethodCount] = {
    "Legacy", "Experimental", "Redirection", "Forced Magic-Bullet", "Rotation",
};

struct PartOption {
    int value;
    const char* name;
};
const PartOption kPartOptions[] = {
    {0, "Head"}, {1, "Torso"}, {2, "Root part"}, {7, "Head or torso"}, {9, "Weighted"},
};

int PartIndex(int value) {
    for (int i = 0; i < static_cast<int>(sizeof(kPartOptions) / sizeof(kPartOptions[0])); ++i) {
        if (kPartOptions[i].value == value) return i;
    }
    return 0;
}

void DrawFovRing(ImDrawList* draw, float x, float y, float radius) {
    if (!std::isfinite(radius) || radius <= 0.0f) return;
    draw->AddCircle(ImVec2(x, y), radius, IM_COL32(232, 232, 238, 110), 0, 1.2f);
}

void DrawUi(Config& config, Aimbot& aim, const Game& game, const TargetStatus& target, float fps,
            bool menuOpen, int& menuKey, int& aimToggleKey, bool& quit) {
    ImGui::SetNextWindowPos(ImVec2(60.0f, 60.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(380.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Mocha Quick", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    const GameStatus& status = game.Status();
    ImGui::Text("client   : %s", target.processFound ? "RobloxPlayerBeta running" : "not running");
    ImGui::Text("build    : %s%s", status.buildId.empty() ? "unknown" : status.buildId.c_str(),
                status.buildMatches ? " (table match)" : " (table mismatch)");
    ImGui::Text("chain    : %s",
                status.resolved ? "resolved" : (status.failReason.empty() ? "waiting" : status.failReason.c_str()));
    ImGui::Text("entities : %d", static_cast<int>(game.Entities().size()));
    // While the panel is open it takes every click, so the aimbot tick is paused on purpose;
    // saying "waiting for chain" there is wrong and reads like a failure, so name the real reason.
    const char* silentState = menuOpen ? (config.aimEnabled ? "paused - panel open" : "disabled")
                                       : AimStateName();
    ImGui::Text("silent   : %s | %lu windows", silentState, aim.SilentWindows());
    ImGui::Text("fps      : %.0f", fps);
    if (menuOpen) {
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f),
                           "Panel open: silent aim is paused. Press %s to close the panel, then play.",
                           keys::Name(menuKey));
    }
    if (aim.SilentNote()[0] != '\0') ImGui::TextWrapped("note     : %s", aim.SilentNote());

    ImGui::SeparatorText("TARGETING");
    ImGui::Checkbox("Team check (enemies only - aim + ESP)", &config.aimTeamCheck);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Drops players on the local player's team from silent aim and from the\n"
                          "ESP. A player whose team is not readable still passes, since the\n"
                          "filter cannot tell them apart.");
    }

    ImGui::SeparatorText("SILENT AIM");
    ImGui::Checkbox("Enable silent aim", &config.aimEnabled);
    keys::Capture("Toggle silent aim", aimToggleKey, 110.0f);

    int method = std::clamp(config.silentMethod, 0, static_cast<int>(kSilentMethodCount) - 1);
    if (ImGui::BeginCombo("##method", kMethodNames[method])) {
        for (int i = 0; i < kSilentMethodCount; ++i) {
            if (ImGui::Selectable(kMethodNames[i], i == method)) config.silentMethod = i;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::Text("Method");

    int partAt = PartIndex(config.aimTargetPart);
    if (ImGui::BeginCombo("##part", kPartOptions[partAt].name)) {
        for (int i = 0; i < static_cast<int>(sizeof(kPartOptions) / sizeof(kPartOptions[0])); ++i) {
            if (ImGui::Selectable(kPartOptions[i].name, i == partAt)) {
                config.aimTargetPart = kPartOptions[i].value;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::Text("Target part");

    ImGui::SliderFloat("FOV radius", &config.silentFov, 20.0f, 1000.0f, "%.0f px");
    ImGui::SliderInt("Hit chance", &config.aimHitChance, 1, 100, "%d %%");
    ImGui::SliderFloat("Max distance", &config.aimMaxDistance, 50.0f, 2000.0f, "%.0f studs");
    if (config.silentMethod == kSilentRotation) {
        ImGui::Checkbox("Restore rotation on release", &config.silentBasisRestore);
    }

    ImGui::SeparatorText("ESP");
    ImGui::Checkbox("Enable ESP", &config.espEnabled);
    ImGui::Checkbox("Boxes", &config.espBoxes);
    ImGui::SameLine();
    ImGui::Checkbox("Names", &config.espNames);
    ImGui::SameLine();
    ImGui::Checkbox("Health", &config.espHealth);
    ImGui::Checkbox("Distance", &config.espDistance);
    ImGui::SameLine();
    ImGui::Checkbox("Skeleton", &config.espSkeleton);
    ImGui::SameLine();
    ImGui::Checkbox("Head dot", &config.espHeadDot);
    ImGui::SliderFloat("ESP max distance", &config.espMaxDistance, 50.0f, 3000.0f, "%.0f studs");

    ImGui::Separator();
    keys::Capture("Toggle this window", menuKey, 110.0f);
    if (ImGui::Button("Unload")) quit = true;

    ImGui::End();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) == FALSE) {
        SetProcessDPIAware();
    }
    timeBeginPeriod(1);

    Config config;
    // Fixed for this lean build: aimMode 2 is the silent path, and the silent FOV ring is the same
    // number the target gate uses (silentFov), so what the circle shows is what is searched.
    config.aimMode = 2;
    // Both features on at launch: this lean build exists only for silent aim and ESP, so a fresh
    // start should already be armed instead of waiting for a checkbox nobody noticed.
    config.aimEnabled = true;
    config.espEnabled = true;
    // Experimental (mouse-position pin, located at runtime) by default. Forced Magic-Bullet was
    // the default while Camera+0x284 looked like a cursor-derived shot point, but rbxdump on
    // version-70bb79661b974de9 showed that pair stays at the viewport size (1920, 1080) while the
    // cursor moves, i.e. it is not the cursor on this build. The MouseService/InputObject field is
    // the one that actually follows the cursor, so that is the default now.
    config.silentMethod = kSilentExperimental;
    config.silentFovOn = true;
    config.silentFov = 400.0f;
    config.aimHitChance = 100;
    config.aimMaxDistance = 400.0f;
    config.aimTargetPart = 0;
    // Enemies only at launch; the checkbox in the panel turns it off.
    config.aimTeamCheck = true;
    config.espTeamCheck = true;

    Target target;
    Game game;
    Aimbot aimbot;
    Overlay overlay;
    DirectSyscall syscalls;

    target.SetProcessName(config.processName);
    game.Bind(&target);
    std::string syscallNote;
    if (syscalls.Init(syscallNote)) game.SetSyscalls(&syscalls);
    game.EnableSyscalls(config.directSyscalls && syscalls.Ready());

    if (!overlay.Init(instance)) {
        MessageBoxW(nullptr, overlay.LastError().c_str(), L"Roblox quick", MB_OK | MB_ICONERROR);
        timeEndPeriod(1);
        return 1;
    }

    target.Refresh();
    game.Refresh();

    int menuKey = kDefaultMenuKey;
    int aimToggleKey = kDefaultAimToggleKey;
    bool menuOpen = true;  // start with the panel up so the first run needs no key press
    bool menuKeyDown = false;
    bool aimKeyDown = false;
    bool quit = false;
    bool targetSeen = false;
    double elapsed = 0.0;
    double lastTargetRefresh = -1.0;
    double lastStateLog = -1.0;
    float fps = 0.0f;
    auto last = std::chrono::steady_clock::now();
    auto targetLastSeen = last;

    while (!quit) {
        if (!overlay.BeginFrame()) break;

        const auto now = std::chrono::steady_clock::now();
        const float delta = std::chrono::duration<float>(now - last).count();
        last = now;
        elapsed += delta;
        if (delta > 0.0f) {
            const float instant = 1.0f / delta;
            fps = fps <= 0.0f ? instant : fps * 0.9f + instant * 0.1f;
        }

        game.EnableSyscalls(config.directSyscalls && syscalls.Ready());
        if (lastTargetRefresh < 0.0 || elapsed - lastTargetRefresh > 0.5) {
            target.Refresh();
            game.Refresh();
            lastTargetRefresh = elapsed;
        }
        if (game.Status().resolved) {
            game.RefreshCharacter();
            // Entities are needed while either feature is on. Bones only feed the aim point and the
            // skeleton / head dot, so a box-only ESP does not pay for those reads.
            const bool wantsEntities = config.espEnabled || config.aimEnabled;
            const bool wantsBones =
                (config.espEnabled && (config.espSkeleton || config.espHeadDot)) || config.aimEnabled;
            game.SetScanDemand(wantsEntities, wantsBones, false);
            game.TickEntities(1500, elapsed);
        }

        const TargetStatus& targetStatus = target.Status();
        const GameStatus& gameStatus = game.Status();

        if (targetStatus.processFound) {
            targetSeen = true;
            targetLastSeen = now;
        } else if (targetSeen &&
                   std::chrono::duration<float>(now - targetLastSeen).count() > 2.0f) {
            break;  // the client is gone; do not leave the overlay hanging over the desktop
        }

        const bool buildOk = gameStatus.buildMatches || config.allowOtherBuild;
        const bool canUse = targetStatus.CanWrite() && buildOk && gameStatus.resolved;

        // While a key chip is waiting for a press, the hotkeys stand down so the key being bound
        // cannot also toggle its own feature.
        const bool capturing = keys::Capturing();
        const bool menuDown = !capturing && keys::Down(menuKey);
        if (menuDown && !menuKeyDown) menuOpen = !menuOpen;
        menuKeyDown = menuDown;

        const bool aimDown = !capturing && keys::Down(aimToggleKey);
        if (aimDown && !aimKeyDown && canUse) config.aimEnabled = !config.aimEnabled;
        aimKeyDown = aimDown;

        // Same gate the full tool uses: no silent write while the panel is open or the chain is
        // not writable. Tick re-checks foreground, cursor and target validity itself.
        aimbot.Tick(game, config, targetStatus.window, canUse && !menuOpen);

        RECT rectangle{};
        if (targetStatus.window != nullptr && !IsIconic(targetStatus.window)) {
            rectangle = ClientRectOnScreen(targetStatus.window);
        }
        if (rectangle.right - rectangle.left < 100) rectangle = FallbackRect();
        const float clientWidth = static_cast<float>(rectangle.right - rectangle.left);
        const float clientHeight = static_cast<float>(rectangle.bottom - rectangle.top);

        overlay.ResizeTarget(rectangle);
        const float dpiScale = static_cast<float>(GetDpiForWindow(overlay.Window())) / 96.0f;
        overlay.SetUiScale(dpiScale * config.uiScale);

        const bool gameForeground = IsGameForeground(targetStatus.window);
        overlay.SetVisible(menuOpen || gameForeground);
        overlay.SetClickThrough(!menuOpen);

        ImDrawList* background = ImGui::GetBackgroundDrawList();
        float cursorX = 0.0f;
        float cursorY = 0.0f;
        const bool cursorKnown =
            targetStatus.window != nullptr && CursorInClient(targetStatus.window, cursorX, cursorY);
        if (gameForeground && cursorKnown && config.aimEnabled) {
            DrawFovRing(background, cursorX, cursorY, config.silentFov);
        }
        // One checkbox drives both consumers: the aim side reads aimTeamCheck in aim.cpp, the ESP
        // side reads espTeamCheck, so keep them in lockstep here.
        config.espTeamCheck = config.aimTeamCheck;
        if (config.espEnabled) DrawEsp(background, game, config, clientWidth, clientHeight);

        if (lastStateLog < 0.0 || elapsed - lastStateLog > 0.5) {
            lastStateLog = elapsed;
            WriteStateLog(config, aimbot, game, menuOpen, canUse, targetStatus, cursorKnown,
                          cursorX, cursorY, clientWidth, clientHeight);
        }

        if (menuOpen) {
            DrawUi(config, aimbot, game, targetStatus, fps, menuOpen, menuKey, aimToggleKey, quit);
        }

        overlay.EndFrame();

        const double frameSeconds = 1.0 / 180.0;
        const auto deadline =
            std::chrono::steady_clock::now() +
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

    aimbot.Shutdown(game);
    overlay.Shutdown();
    timeEndPeriod(1);
    return 0;
}
