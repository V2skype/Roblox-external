#pragma once

#include "aim.hpp"
#include "aimtest.hpp"
#include "autoclicker.hpp"
#include "bullettracer.hpp"
#include "config.hpp"
#include "exploits.hpp"
#include "figure.hpp"
#include "freecam.hpp"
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
#include "presence.hpp"
#include "syscall.hpp"
#include "target.hpp"
#include "trigger.hpp"
#include "updater.hpp"
#include "watermark.hpp"
#include "waypoints.hpp"

#include <windows.h>

#include <chrono>
#include <deque>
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
    void SetUiPreview(bool enable) {
        m_preview = enable;
        if (enable) m_espPreviewOpen = true;  // --preview screenshots include the ESP preview drawer
    }

    // Kernel mode comes from the loader's --mode flag. When true, InitCore refuses to start unless
    // the driver answers the ping, so a kernel launch can never silently fall back to user mode.
    void SetMemoryMode(bool kernel) { m_kernelMode = kernel; }

private:
    void DrawUi();

    bool m_kernelMode = false;
    KernelMemory m_kernel;
    // Direct-syscall transport for the same reads and writes (kernel > syscalls > Win32).
    DirectSyscall m_syscalls;
    // MOCHA HUD shell: top-left info pill, active-bind list and the quick-launch dock.
    // Drawn every frame, menu open or not, on the background draw list.
    void DrawHud();
    void DrawStatusPanel();
    void DrawSettingsPanel();
    void DrawOptionsPanel();
    void DrawCharacterPanel();
    // Matcha-layout pages (docs/reference/MATCHA_VIDEO_2026-12-19.md).
    void DrawCombatPanel();
    void DrawVisualsPanel();
    void DrawWorldPanel();
    void DrawConfigsPanel();
    void DrawNpcPanel();
    void DrawTeamsPanel();
    void DrawDressingPanel();
    void DrawAimAdvancedPage();
    // Floating drawers opened from the 10-icon top utility bar.
    void DrawTopBarDrawers(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    void DrawExplorerWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    void DrawRemoteSpyWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    void DrawOutputWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    void DrawLuauWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    void DrawMusicWindow(const ImVec2& menuPos, float menuWidth, const ImVec2& display);
    // Humanizer + Quick Aim Test, kept as a floating window so the Combat tab keeps the exact
    // four sub-tabs the reference video shows.
    void DrawAimTestWindow(const ImVec2& display);
    // Appends one line to the output drawer (timestamped when drawn).
    void LogLine(const std::string& text);
    // Bottom-right character figure, drawn on the background list so the menu always stays on
    // top. A no-op while the image is missing, disabled, or limited to an open menu.
    void DrawFigure(ImDrawList* draw, float width, float height);
    // Engraved MOCHA mark used by the top pill and the window title. 0 when the asset is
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
    // Forces every cached game fact to be read again (the Session card's Rescan button): target
    // handle, module, game chain, entity list and the runtime offset table.
    void Rescan();

    Overlay m_overlay;
    Target m_target;
    Game m_game;
    Movement m_movement;
    Freecam m_freecam;
    Jump m_jump;
    Aimbot m_aimbot;
    Hover m_hover;
    AimTest m_aimTest;
    Exploits m_exploits;
    Trigger m_trigger;
    HitSound m_hitsound;
    HitMarker m_hitmarker;
    BulletTracers m_tracers;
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
    Presence m_presence;
    Config m_config;
    // Presence endpoint the worker was last configured with, and the cached local preview skin so
    // the ESP Preview drawer does not walk the character's children every frame.
    std::string m_presenceUrlApplied;
    double m_lastLocalPreviewRead = -1.0;
    AvatarColors m_previewColors;
    AvatarRig m_previewRig = AvatarRig::Unknown;
    std::string m_previewTool;
    // Server hop launched from the Session card is reported on the card until dismissed.
    std::string m_hopStatus;
    double m_hopStatusTime = 0.0;
    long long m_hopPlaceId = 0;

    // Top tab: 0 Combat, 1 Visuals, 2 World, 3 Character, 4 Options, 5 Configs, 6 NPC, 7 Teams.
    int m_tab = 0;
    // Search fields on the Configs tab.
    char m_configFilter[48] = "";
    // Sub-page inside a column of the two-column tabs: Combat and Visuals each own a pair.
    int m_combatSub[2] = {};
    int m_visualsSub[2] = {};
    bool m_espPreviewOpen = false;
    bool m_playerListOpen = false;
    bool m_explorerOpen = false;
    bool m_remoteSpyOpen = false;
    bool m_outputOpen = false;
    bool m_luauOpen = false;
    bool m_musicOpen = false;
    bool m_aimTestOpen = false;
    // Drawer state.
    char m_explorerSearch[64] = "";
    bool m_explorerPause = false;
    char m_outputFilter[64] = "";
    char m_remoteSpyFilter[64] = "";
    bool m_remoteSpyRecording = false;
    char m_luauFilter[64] = "";
    char m_luauScript[8192] = "-- untitled.lua\n";
    int m_luauTab = 0;
    char m_npcSearch[64] = "";
    char m_teamSearch[64] = "";
    std::deque<std::string> m_log;
    char m_configName[64] = "";
    bool m_menuOpen = false;
    bool m_menuKeyDown = false;
    // Dock bounds from the last HUD frame, in client coordinates. Used to let the dock take
    // clicks while the rest of the overlay stays click-through with the menu closed.
    ImVec2 m_dockMin{};
    ImVec2 m_dockMax{};
    bool m_dockHover = false;
    // Labels and colour cache for the top-left watermark and the top-right array list.
    std::string m_hudUser;
    float m_hudFpsMin = 0.0f;
    float m_hudFpsMax = 0.0f;
    double m_hudFpsSum = 0.0;
    int m_hudFpsFrames = 0;
    double m_hudLastSample = 0.0;
    // Session / streamproof state applied from Options.
    bool m_streamproofApplied = false;
    bool m_preview = false;
    bool m_speedKeyDown = false;
    bool m_flyKeyDown = false;
    bool m_jumpKeyDown = false;
    bool m_espKeyDown = false;
    bool m_freecamKeyDown = false;
    bool m_freecamTpKeyDown = false;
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
