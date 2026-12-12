#pragma once

#include "aim.hpp"
#include "aimtest.hpp"
#include "autoclicker.hpp"
#include "config.hpp"
#include "exploits.hpp"
#include "figure.hpp"
#include "hover.hpp"
#include "friends.hpp"
#include "game.hpp"
#include "hitsound.hpp"
#include "kernel.hpp"
#include "hitmarker.hpp"
#include "jump.hpp"
#include "movement.hpp"
#include "notifications.hpp"
#include "overlay.hpp"
#include "performance.hpp"
#include "playerlist.hpp"
#include "target.hpp"
#include "trigger.hpp"
#include "updater.hpp"
#include "watermark.hpp"
#include "waypoints.hpp"

#include <windows.h>

#include <chrono>
#include <string>

class App {
public:
    bool Init(HINSTANCE instance);
    // Everything except the window and the D3D device: config, friends, waypoints and the
    // target/game binding. Shared by the overlay and the `--diag` mode.
    bool InitCore();
    int Run();

    // Runs the refresh path for `seconds` without drawing and writes the same diagnostics
    // report the STATUS tab button produces. Used by `roblox_external.exe --diag <file>`
    // so the live state can be inspected without clicking through the menu.
    bool DumpState(const std::string& path, float seconds);

    const std::wstring& LastError() const { return m_error; }

    // UI preview: draw the menu and HUD over the desktop without a client, so the interface can be
    // reviewed on its own. Nothing reads or writes game memory differently; the client checks
    // still run, they just do not gate visibility or exit the loop.
    void SetUiPreview(bool enable) { m_preview = enable; }

    // Kernel mode comes from the loader's --mode flag. When true, InitCore refuses to start unless
    // the driver answers the ping, so a kernel launch can never silently fall back to user mode.
    void SetMemoryMode(bool kernel) { m_kernelMode = kernel; }

private:
    void DrawUi();

    bool m_kernelMode = false;
    KernelMemory m_kernel;
    // ILLUMINATI HUD shell: top-left info pill, active-bind list and the quick-launch dock.
    // Drawn every frame, menu open or not, on the background draw list.
    void DrawHud();
    void DrawStatusPanel();
    void DrawSettingsPanel();
    void DrawOptionsPanel();
    void DrawMovementPanel();
    void DrawCharacterPanel();
    void DrawWorldPanel();
    void DrawEspPanel();
    void DrawAimbotPanel();
    void DrawVisualsPanel();
    // Bottom-right character figure, drawn on the background list so the menu always stays on
    // top. A no-op while the image is missing, disabled, or limited to an open menu.
    void DrawFigure(ImDrawList* draw, float width, float height);
    // Engraved ILLUMINATI seal used by the top pill and the window title. 0 when the asset is
    // missing, in which case the vector mark is drawn instead.
    ImTextureID SealTexture();
    void DrawPlayersPanel();
    void CopyDiagnostics();
    bool WriteDiagnostics(const std::string& path);
    std::string BuildDiagnostics();
    void ApplyClickThrough();
    // Writes the Game write journal next to the ini when the client process ends, so a client
    // crash can be attributed to the feature that was writing at that moment.
    void DumpWriteJournalOnExit();
    // Writes the same journal next to the ini every few seconds while the client is tracked, so a
    // hard kill of this process (or of the client, before the disappear handler runs) still leaves
    // the last writes on disk.
    void SnapshotWriteJournal();

    Overlay m_overlay;
    Target m_target;
    Game m_game;
    Movement m_movement;
    Jump m_jump;
    Aimbot m_aimbot;
    Hover m_hover;
    AimTest m_aimTest;
    Exploits m_exploits;
    Trigger m_trigger;
    HitSound m_hitsound;
    HitMarker m_hitmarker;
    Notifications m_notifications;
    Performance m_performance;
    PlayerList m_players;
    Waypoints m_waypoints;
    AutoClicker m_clicker;
    Watermark m_watermark;
    Figure m_figure;
    Figure m_seal;
    Friends m_friends;
    Updater m_updater;
    Config m_config;

    int m_tab = 0;
    // Sub-page inside each top tab. Index is the tab, value is the page; every group starts on 0.
    int m_subTab[8] = {};
    bool m_menuOpen = false;
    bool m_menuKeyDown = false;
    // Dock bounds from the last HUD frame, in client coordinates. Used to let the dock take
    // clicks while the rest of the overlay stays click-through with the menu closed.
    ImVec2 m_dockMin{};
    ImVec2 m_dockMax{};
    bool m_dockHover = false;
    bool m_preview = false;
    bool m_speedKeyDown = false;
    bool m_flyKeyDown = false;
    bool m_jumpKeyDown = false;
    bool m_espKeyDown = false;
    bool m_quit = false;
    bool m_targetSeen = false;
    float m_fps = 0.0f;
    double m_elapsed = 0.0;
    double m_lastTargetRefresh = -1.0;
    // Snapshot cadence for write_journal.live.txt (see SnapshotWriteJournal).
    double m_lastJournalSnapshot = -1.0;
    unsigned m_lastJournalCursor = 0;
    std::chrono::steady_clock::time_point m_lastFrame{};
    std::chrono::steady_clock::time_point m_targetLastSeen{};
    std::wstring m_error;
    std::string m_toast;
};
