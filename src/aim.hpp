#pragma once

#include "config.hpp"
#include "events.hpp"
#include "game.hpp"
#include "humanizer.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class Friends;

// Aim assist with three output paths:
//
//  * mode 0, mouse: external cursor movement. The only thing that changes is the real mouse
//    position, so the game reacts exactly as it would to a hand.
//  * mode 2, silent: no cursor movement at all. The aimed camera frame is written by a worker
//    thread around each click (see SilentShot below), so the shot leaves on the target while the
//    view is not held there.
//  * mode 1, camera: writes the Camera's CFrame in the target's direction. Verified on this
//    build only for the combination CameraType=6 (Scriptable) + CameraSubject cleared: with the
//    script camera detached the engine stops rewriting the CFrame, and the renderer consumes the
//    written rotation (the view visibly turned in a live screenshot test). The original CFrame,
//    CameraType and CameraSubject are saved on engage and written back on release.
//
// Both modes share one target-selection pass (FOV, sticky, team and health filters), are
// revalidated every tick (focus, held key, target alive, finite projection) and leave nothing
// held on stop.
//
// The ease styles are defined here, not lifted from a reference base: their numbers are our own
// and are named, so a mismatch with any other tool is expected and harmless.
class Aimbot {
public:
    Aimbot() = default;
    ~Aimbot();

    void SetFriends(const Friends* friends) { m_friends = friends; }

    void Tick(Game& game, const Config& config, HWND window, bool running);

    // Restores the camera and joins the writer thread. Must be called before the Game it was
    // ticked with goes away.
    void Shutdown(Game& game);

    // Named ease style for the panel. Style 0 is "off" and means a plain 1/smooth step.
    static const char* EaseName(int style);

    // Mouse-mode path planner. Exposed for the panel's path preview and its response / accuracy
    // readout; it is the same object that produced the cursor movement in game.
    const Humanizer& PathPlanner() const { return m_humanizer; }

    // Aimed shot windows silent mode has applied since start-up (one per click that passed the
    // chance roll and got its rotation written).
    unsigned long SilentWindows() const { return m_silentWindows.load(std::memory_order_relaxed); }

    // Short human-readable result of the last silent write attempt, shown in the panel so a
    // rejected offset is visible instead of silent.
    const char* SilentNote() const { return m_silentNote.c_str(); }

    // A silent-aim hit observed on the pinned target: the health drop the reference silent loop
    // watches for, carrying the two world points a bullet tracer draws between.
    struct SilentHit {
        HitEvent event;
        Vec3 origin;  // camera world position when the drop was seen
        Vec3 point;   // world-space aim point of the pinned target
    };
    // Removes the oldest silent hit. Returns false when none is queued; the app drains the queue
    // every frame so the hit sound, hit marker and tracer all see the same event.
    bool PopSilentHit(SilentHit& out);

    // Result of the last target-selection pass: which entity was chosen and at what cursor
    // distance, or the nearest enemy that was rejected and why (FOV, team, no projection). Kept
    // across ticks that return early (not foreground, panel open) so an alt-tab does not erase
    // the last in-game result.
    const char* SearchNote() const { return m_searchNote.c_str(); }

    // Screen point of the target kept on the last tick (client pixels). False when there was no
    // target, so the crosshair can follow the aim point without ever assuming one exists.
    bool TargetScreenPoint(float& x, float& y) const {
        if (!m_targetScreenValid) return false;
        x = m_targetScreenX;
        y = m_targetScreenY;
        return true;
    }

private:
    struct Track {
        Vec3 lastPosition;
        double lastTime = -1.0;
        Vec3 velocity;      // studs per second, clamped
        Vec3 prevVelocity;  // previous smoothed sample, only for the acceleration term
        Vec3 accel;         // studs per second squared, clamped
        bool hasVelocity = false;
    };

    // Everything the writer thread needs, guarded by `mutex`. The thread only ever writes the
    // CFrame block; the type/subject changes and the restore happen on the caller's thread.
    struct CameraWrite {
        std::mutex mutex;
        bool active = false;
        uintptr_t address = 0;
        float frame[12]{};  // 9 rotation floats (row-major, columns right/up/back) + position
    };

    // State saved when camera aim engages, restored when it stops.
    struct CameraSession {
        bool open = false;
        uintptr_t address = 0;
        bool typeKnown = false;
        unsigned char type = 0;
        bool subjectKnown = false;
        uint64_t subject = 0;
        bool frameKnown = false;
        float frame[12]{};
        Vec3 origin;         // camera position held for the whole session
        Vec3 look{0.0f, 0.0f, -1.0f};  // eased view direction, advanced once per tick
        bool lookValid = false;
    };

    void UpdateTracks(const Game& game, double now);
    // point + v*t (+ 0.5*a*t*t). `percentXZ` scales the horizontal components of v and a,
    // `percentY` the vertical one; `horizon` is in seconds and capped at 2 s, the same cap
    // Matrix's motionHistory.Predict uses.
    Vec3 PredictPoint(const Vec3& point, uintptr_t model, float percentXZ, float percentY,
                      float horizon, bool useAccel) const;
    float Ease(int style, float t) const;

    // Camera aim. Returns false when the write path is unavailable; `out` holds a short reason.
    bool CameraStep(Game& game, const Config& config, const Vec3& point, const Vec3& fallbackOrigin);
    void CameraRelease(Game& game);
    void CameraWriterLoop();

    // Silent aim. Output paths, named after the reference client's Method dropdown:
    //   * Legacy: MouseService.InputObject.MousePosition at the dumped offset only. The camera and
    //     the cursor are never touched, so the view does not move. If the dumped offset does not
    //     hold the cursor, this method refuses and says so.
    //   * Experimental: the same field, located at runtime (dumped offset first, then a scan of the
    //     object for the pair that holds the cursor).
    //
    // Both mouse-position methods leave the write to the writer thread: on the fire-button edge it
    // bursts the target's screen point into the field and holds it for the click window (~120 ms),
    // then writes the real cursor back. The field feeds the input path the view uses, so a value
    // left in it between clicks would drag the camera.
    //   * Redirection: writes the aimed camera CFrame for 12 ms around the click. The view visibly
    //     turns, so it is not silent; it is the only path that does not need MouseService.
    //   * Forced Magic-Bullet: the camera's packed int16 viewport point (Camera+0x284 on this
    //     build), encoded as 2*(dims - targetScreen) and held by the writer while the target is
    //     armed, restored to the saved pair when the aim stands down. This is the published
    //     Viewport silent-aim field (Foulz, Nexus); hit registration is verified in game, not here.
    // `cursorX`/`cursorY` are the player's real cursor in client pixels. They are what the
    // MousePosition field is checked against before anything is written: a field that does not
    // hold the cursor is not MousePosition on this build, and writing screen points into it is
    // both useless and the most likely way to corrupt the service.
    // `allowScan` is the Experimental method: when the dumped MousePosition offset does not hold the
    // cursor, the service object is scanned for the pair that does. Legacy passes false and writes
    // the dumped offset or nothing.
    bool SilentArm(Game& game, float width, float height, float cursorX, float cursorY,
                   const Vec3& point, int chance, bool allowScan);
    // Forced Magic-Bullet: the camera's viewport point, the other published place the client
    // reads a shot point from. Same identity discipline as SilentArm - the field must read as the
    // viewport size (or the cursor-shaped encoding of the live cursor) before anything is written.
    bool SilentViewportArm(Game& game, float width, float height, float cursorX, float cursorY,
                           const Vec3& point, int chance);
    bool SilentCameraShot(Game& game, const Vec3& point);

    // Matcha's own write, at last resolved statically out of its image: it does not touch the mouse
    // or the camera at all. It reads `BasePart.Primitive` and writes a 36-byte basis at
    // `Primitive.Rotation` (`0xB0`), i.e. `dest = ReadPtr(part + 0x178) + 0xB0` in its own terms.
    //
    // `primitive` is the camera's "Part" child's Primitive, resolved by
    // `Game::CameraBasisPrimitive`: that is the destination Matcha's consumer shape names. The
    // caller falls back to the camera CFrame click write when the camera has no such child, so
    // this function never receives a 0 it would have to turn into an address.
    //
    // Writes the 36-byte rotation block of that primitive, so the part's -Z faces the aim point.
    // The three columns are a real orthonormal frame:
    //     back  = normalize(partPosition - aimPoint)
    //     right = normalize(cross(worldUp, back))
    //     up    = cross(back, right)
    // Matcha's consumer stores the same direction in the same column, but its other two columns are
    // built from a register the image zeroes and the constant 0.01f; that product is not a rotation
    // matrix and writing it into a CFrame slot rolled the rendered view on the live client.
    //
    // The 36 bytes are saved before the first write and put back on disarm, so a pin that ends, a
    // target that dies or a place change cannot leave a rotated part behind.
    bool SilentBasis(Game& game, const Config& config, const Entity& target, const Vec3& point,
                     uintptr_t primitive);

    // Deviates the silent aim point by the rolled spread cone (Matcha's Hit Chance block).
    // Returns the point unchanged when the chance roll says the shot is clean.
    Vec3 ApplySilentSpread(const Vec3& point, const Vec3& origin, const Config& config, double now);
    // Watches the pinned target's Humanoid.Health for a drop and queues one SilentHit per drop,
    // the same health-delta trigger the reference silent loop uses for its hit sound and tracer.
    // A new target, a heal/respawn or a gap longer than 0.5 s resets the baseline instead of
    // reporting the difference as damage.
    void ObserveSilentHealth(const Game& game, const Entity& target, const Vec3& point, double now);
    void ResetSilentHealth() {
        m_silentHealthModel = 0;
        m_silentHealth = 0.0f;
        m_silentHealthAt = -1.0;
    }
    // Stops pinning and puts the real mouse position back. Safe to call when not armed.
    void SilentDisarm(Game& game, bool writeBack);
    void SilentWriterLoop();

    // One roll against a percentage: true means this shot gets aimed.
    static bool RollChancePercent(int chance);

    // Matcha's four keybind modes for silent aim (0 toggle, 1 hold, 2 always, 3 click) evaluated
    // for this tick. Edge detection lives here, so the caller only sees "is silent aim allowed to
    // pin right now". Mode 3 arms a 150 ms window on the press edge - long enough for the writer
    // thread to burst the shot, short enough to be one shot instead of a held pin.
    bool SilentKeyActive(const Config& config);
    static const char* SilentKeyIdleText(int mode);

    const Friends* m_friends = nullptr;
    Humanizer m_humanizer;
    std::unordered_map<uintptr_t, Track> m_tracks;
    double m_lastTrackUpdate = -1.0;

    // Sticky target survives between ticks. The model address is only used as a key, never read.
    uintptr_t m_stickyModel = 0;

    // Weighted part (aimTargetPart 9): one roll per model, held while that model is around so the
    // aim point does not jump between a head and a knee every frame. Bounded like m_tracks; the
    // whole map is dropped when no target is left, which is also when a new engagement starts.
    std::unordered_map<uintptr_t, int> m_weightedParts;

    // Target screen point from the last tick, for the crosshair's follow mode.
    float m_targetScreenX = 0.0f;
    float m_targetScreenY = 0.0f;
    bool m_targetScreenValid = false;

    // One tick of settle time before the first cursor move on a new target, so a fast flick across
    // a crowd does not start pulling on the entity it happened to pass over.
    uintptr_t m_armedModel = 0;
    double m_armedSince = 0.0;

    // Silent aim bookkeeping. The writer thread re-pins `value` at ~1 kHz while `active`.
    // `restore` is the real mouse position captured when the pin was armed; it is what a failed
    // chance roll writes back for that one click.
    struct SilentWrite {
        std::mutex mutex;
        bool active = false;
        uintptr_t base = 0;     // object the field belongs to (MouseService, its InputObject, camera)
        uintptr_t address = 0;  // base + offset, the exact bytes written
        bool camera = false;    // the base is the camera object, not MouseService / its InputObject
        int kind = 0;           // 0 = two floats, 1 = packed uint16 pair
        float value[2]{};
        float restore[2]{};
        int chance = 100;
    };

    // State of the pin. `saved` is the pair the client held before the first write, so a release
    // restores exactly what the player's real cursor produced.
    // One spread roll, reused for ~100 ms exactly like the reference client's throttle.
    struct SpreadRoll {
        double at = -1.0;
        bool apply = false;
        float azimuth = 0.0f;    // radians around the view direction
        float magnitude = 0.0f;  // degrees away from it
    } m_spreadRoll;

    // Key state for the modes above. `m_silentKeyDown` is the previous sample, used only for the
    // press edge; `m_silentClickUntil` is the end of the one-shot window mode 3 opens.
    bool m_silentToggleOn = false;
    bool m_silentKeyDown = false;
    double m_silentClickUntil = -1.0;
    bool m_silentMouseActive = false;
    uintptr_t m_silentMouseAddress = 0;
    uintptr_t m_silentBase = 0;   // object m_silentMouseAddress belongs to
    bool m_silentCamera = false;  // that object is the camera (Forced Magic-Bullet)
    int m_silentKind = 0;         // encoding at that address: 0 floats, 1 packed pair
    float m_silentMouseSaved[2]{};

    // Rotation method: the primitive written last time and its original 36 bytes. Kept between
    // ticks so a per-frame re-write does not save the already-rotated matrix as the "original".
    uintptr_t m_basisPrimitive = 0;
    bool m_basisSaved = false;
    // Mirrors `silent_basis_restore` from the last SilentBasis call, so SilentDisarm can honour the
    // setting without a Config reference (it is called from paths that only have the Game).
    bool m_basisRestoreEnabled = true;
    unsigned char m_basisOriginal[36]{};
    // The player's real cursor in client pixels, refreshed every Tick. A click that the hit chance
    // suppresses is put back to this value rather than to the position the pin was armed from, so
    // a miss keeps shooting where the player is actually aiming at the moment of the click.
    float m_silentReal[2]{};    // Left-button edge detector for the camera-flash fallback, which is click-triggered.
    bool m_lmbWasDown = false;
    std::string m_silentNote = "idle";
    std::string m_searchNote = "idle";
    SilentWrite m_silentWrite;
    std::thread m_silentThread;
    std::atomic<bool> m_silentRun{false};
    const Game* m_silentGame = nullptr;
    // Result of the last click the writer thread saw: -1 none yet, 0 chance miss, 1 aimed.
    std::atomic<int> m_silentClickResult{-1};
    // Last time the field failed the "does it hold the cursor" check. The check is retried after a
    // short cooldown instead of being disabled for the session, because the client only refreshes
    // MousePosition while it has focus and the cursor is over the viewport.
    double m_silentMismatchAt = -1.0;
    // Byte offset inside MouseService that was shown to hold the cursor. 0 means "not resolved";
    // the dumped offset is tried first and the object is scanned only when it fails, so a build
    // whose layout moved still gets a working pin instead of writing into the wrong field.
    std::atomic<uintptr_t> m_silentOffset{0};
    uintptr_t m_silentService = 0;  // service object the offset above was resolved against
    bool m_silentScanAllowed = false;  // method the offset above was resolved under
    // Forced Magic-Bullet: camera object and offset the shot point was found at, plus the viewport
    // size the pair is encoded against (read from Camera+0x2C4, not guessed from the window).
    uintptr_t m_viewFieldCamera = 0;
    uintptr_t m_viewFieldOffset = 0;
    float m_viewDims[2]{};
    double m_viewMismatchAt = -1.0;
    std::atomic<unsigned long> m_silentWindows{0};
    HWND m_window = nullptr;  // last window Tick ran for, used to restore the real mouse position

    // Silent-aim hit confirmation (health drop on the pinned target). Bounded queue; the baseline
    // is keyed on the model address so a new target never inherits the last one's health.
    std::deque<SilentHit> m_silentHits;
    uintptr_t m_silentHealthModel = 0;
    float m_silentHealth = 0.0f;
    double m_silentHealthAt = -1.0;

    CameraWrite m_cameraWrite;
    CameraSession m_cameraSession;
    std::thread m_cameraThread;
    std::atomic<bool> m_cameraRun{false};
    const Game* m_cameraGame = nullptr;  // set when the thread starts, cleared after it joins
};

const char* AimStateName();
