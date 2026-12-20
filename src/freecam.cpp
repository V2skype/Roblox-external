#include "freecam.hpp"

#include "offsets_roblox.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

// Our own tuning, not game values: 1.0 on the Speed slider moves 32 studs/s, and mouse look rotates
// 0.0022 rad per raw mouse count. The reference UI exposes no sensitivity control for freecam.
constexpr float kBaseSpeedStuds = 32.0f;
constexpr float kRadiansPerPixel = 0.0022f;
constexpr float kMaxPitch = 1.5533f;  // 89 degrees
constexpr float kPi = 3.14159265f;
constexpr float kTwoPi = 6.2831853f;

bool Finite(float value) { return std::isfinite(value); }

bool ValidPoint(const Vec3& point) {
    return Finite(point.x) && Finite(point.y) && Finite(point.z) &&
           std::fabs(point.x) <= 1.0e6f && std::fabs(point.y) <= 1.0e6f &&
           std::fabs(point.z) <= 1.0e6f;
}

// Row-major rotation with the columns as the CFrame axes: col0 = right, col1 = up, col2 = -look.
// Each column must be unit length and mutually orthogonal; a page of garbage fails here before
// the freecam ever writes a CFrame.
bool ValidRotation(const float* m) {
    for (int i = 0; i < 12; ++i) {
        if (!Finite(m[i])) return false;
    }
    const float col[3][3] = {{m[0], m[3], m[6]}, {m[1], m[4], m[7]}, {m[2], m[5], m[8]}};
    float len[3]{};
    for (int c = 0; c < 3; ++c) {
        len[c] = std::sqrt(col[c][0] * col[c][0] + col[c][1] * col[c][1] +
                           col[c][2] * col[c][2]);
        if (!Finite(len[c]) || std::fabs(len[c] - 1.0f) > 0.05f) return false;
    }
    for (int a = 0; a < 3; ++a) {
        for (int b = a + 1; b < 3; ++b) {
            const float dot = col[a][0] * col[b][0] + col[a][1] * col[b][1] +
                              col[a][2] * col[b][2];
            if (!Finite(dot) || std::fabs(dot) > 0.05f) return false;
        }
    }
    return true;
}

// CFrame from yaw (about world +Y) and pitch (up positive), matching the live convention:
//   right = ( cos yaw, 0,         -sin yaw )
//   up    = ( sin yaw sin pitch, cos pitch, cos yaw sin pitch )
//   -look = ( sin yaw cos pitch, -sin pitch, cos yaw cos pitch )
// Measured with _probe/probe_camera_rotation.py: a yaw of +90 degrees at Camera+0xC0 made the
// view right = (0, 0, -1) and the forward = (-1, 0, 0).
void ComposeFrame(float yaw, float pitch, const Vec3& position, float out[12]) {
    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);
    out[0] = cy;
    out[1] = sy * sp;
    out[2] = sy * cp;
    out[3] = 0.0f;
    out[4] = cp;
    out[5] = -sp;
    out[6] = -sy;
    out[7] = cy * sp;
    out[8] = cy * cp;
    out[9] = position.x;
    out[10] = position.y;
    out[11] = position.z;
}

}  // namespace

Freecam::Freecam() : m_worker(&Freecam::Worker, this) {}

Freecam::~Freecam() {
    m_stop.store(true, std::memory_order_relaxed);
    if (m_worker.joinable()) m_worker.join();
}

LRESULT CALLBACK Freecam::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return TRUE;
    }
    if (msg == WM_INPUT) {
        Freecam* self = reinterpret_cast<Freecam*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self != nullptr) {
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, nullptr, &size,
                            sizeof(RAWINPUTHEADER));
            if (size > 0 && size <= sizeof(RAWINPUT)) {
                RAWINPUT raw{};
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size,
                                    sizeof(RAWINPUTHEADER)) == size &&
                    raw.header.dwType == RIM_TYPEMOUSE &&
                    (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                    self->m_mouseDx.fetch_add(static_cast<long>(raw.data.mouse.lLastX),
                                              std::memory_order_relaxed);
                    self->m_mouseDy.fetch_add(static_cast<long>(raw.data.mouse.lLastY),
                                              std::memory_order_relaxed);
                }
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void Freecam::Worker() {
    // Message-only window for raw mouse input. RIDEV_INPUTSINK delivers WM_INPUT while any other
    // window (including Roblox with a locked cursor) has focus; it does not stop those windows
    // from receiving their own input.
    const wchar_t* className = L"MochaFreecamRawInput";
    WNDCLASSEXW existing{};
    existing.cbSize = sizeof(existing);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Freecam::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = className;
    if (!GetClassInfoExW(wc.hInstance, className, &existing)) RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, className, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                wc.hInstance, this);
    if (hwnd != nullptr) {
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01;
        rid.usUsage = 0x02;
        rid.dwFlags = RIDEV_INPUTSINK;
        rid.hwndTarget = hwnd;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }
    m_hwnd.store(hwnd);

    float lastWritten[12]{};
    bool haveLast = false;
    ULONGLONG lastWrite = 0;
    while (!m_stop.load(std::memory_order_relaxed)) {
        if (hwnd != nullptr) {
            MSG msg{};
            while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        uintptr_t address = 0;
        float frame[12]{};
        bool active = false;
        {
            std::lock_guard<std::mutex> lock(m_shared.mutex);
            active = m_shared.active;
            address = m_shared.address;
            std::memcpy(frame, m_shared.frame, sizeof(frame));
        }
        Game* game = m_game.load(std::memory_order_relaxed);
        if (active && address != 0 && game != nullptr) {
            const ULONGLONG nowTick = GetTickCount64();
            const bool same = haveLast && std::memcmp(lastWritten, frame, sizeof(frame)) == 0;
            // Re-assert on change, and every 5 ms while unchanged, so the camera script cannot
            // leave the view on its own camera for a frame.
            if (!same || nowTick - lastWrite >= 5) {
                if (game->WriteTagged(Game::WriteTag::Freecam, address, frame, sizeof(frame))) {
                    std::memcpy(lastWritten, frame, sizeof(lastWritten));
                    haveLast = true;
                    lastWrite = nowTick;
                } else {
                    haveLast = false;
                }
            }
        } else {
            haveLast = false;
        }
        Sleep(active ? 1 : 25);
    }
    if (hwnd != nullptr) DestroyWindow(hwnd);
    m_hwnd.store(nullptr);
}

void Freecam::DrainMouse(long& dx, long& dy) {
    dx = m_mouseDx.exchange(0, std::memory_order_relaxed);
    dy = m_mouseDy.exchange(0, std::memory_order_relaxed);
}

void Freecam::Publish(const Frame& frame) {
    std::lock_guard<std::mutex> lock(m_shared.mutex);
    if (!m_active) {
        m_shared.active = false;
        m_shared.address = 0;
        return;
    }
    m_shared.address = m_camera + RbxOffsets::CameraRotation;
    std::memcpy(m_shared.frame, frame.m, sizeof(m_shared.frame));
    m_shared.active = true;
}

bool Freecam::Activate(Game& game, double now) {
    const GameStatus& status = game.Status();
    if (!status.resolved || status.camera == 0) {
        m_note = "camera not resolved";
        return false;
    }
    if (!game.CanWrite()) {
        m_note = "no write access";
        return false;
    }
    const uintptr_t camera = status.camera;

    Frame live;
    if (!game.ReadBytes(camera + RbxOffsets::CameraRotation, live.m, sizeof(live.m))) {
        m_note = "camera CFrame unreadable";
        return false;
    }
    if (!ValidRotation(live.m)) {
        m_note = "camera rotation not orthonormal";
        return false;
    }
    const Vec3 position{live.m[9], live.m[10], live.m[11]};
    if (!ValidPoint(position)) {
        m_note = "camera position implausible";
        return false;
    }
    unsigned char type = 0;
    if (!game.Read(camera + RbxOffsets::CameraType, type) || type > 8) {
        m_note = "unexpected CameraType";
        return false;
    }
    uint64_t subject = 0;
    if (!game.Read(camera + RbxOffsets::CameraSubject, subject)) {
        m_note = "CameraSubject unreadable";
        return false;
    }
    if (subject != 0 && (subject < 0x10000ull || subject > 0x00007FFFFFFFFFFFull ||
                         (subject & 0xF) != 0)) {
        m_note = "CameraSubject implausible";
        return false;
    }

    // Detach the game's camera controller: CameraType 6 (Scriptable) with no subject. Both writes
    // go through the camera-tagged gate, which re-proves the camera object is current.
    const unsigned char scriptable = 6;
    if (!game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraType, &scriptable,
                          1)) {
        m_note = "CameraType write refused";
        return false;
    }
    const uint64_t noSubject = 0;
    if (!game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraSubject, &noSubject,
                          sizeof(noSubject))) {
        game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraType, &type, 1);
        m_note = "CameraSubject write refused";
        return false;
    }

    m_camera = camera;
    m_savedFrame = live;
    m_savedType = type;
    m_savedSubject = subject;
    m_position = position;
    // The live rotation is row-major; col0 = right gives yaw, and look.y (= -m[5]) gives pitch.
    m_yaw = std::atan2(-live.m[6], live.m[0]);
    m_pitch = std::asin(std::clamp(-live.m[5], -1.0f, 1.0f));
    m_lastTick = now;
    m_lockPrimitive = 0;
    m_active = true;

    Frame frame;
    ComposeFrame(m_yaw, m_pitch, m_position, frame.m);
    Publish(frame);
    m_note = "camera detached (Scriptable)";
    return true;
}

void Freecam::Release(Game& game, bool restore) {
    {
        std::lock_guard<std::mutex> lock(m_shared.mutex);
        m_shared.active = false;
        m_shared.address = 0;
    }
    if (!m_active) return;

    const uintptr_t camera = m_camera;
    const Frame saved = m_savedFrame;
    const unsigned char savedType = m_savedType;
    const uint64_t savedSubject = m_savedSubject;
    m_active = false;
    m_camera = 0;
    m_lockPrimitive = 0;
    m_note = "off";

    if (!restore) {
        m_note = "off (camera changed)";
        return;
    }
    if (camera == 0 || game.Status().camera != camera || !game.CanWrite()) {
        m_note = "off (restore skipped: camera changed)";
        return;
    }
    // Hand the CFrame back first, then the subject, then the type, so the camera script adopts
    // the restored object in the same order it was detached.
    if (!game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraRotation, saved.m,
                          sizeof(saved.m))) {
        m_note = "off (CFrame restore refused)";
    }
    game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraSubject, &savedSubject,
                     sizeof(savedSubject));
    game.WriteTagged(Game::WriteTag::Freecam, camera + RbxOffsets::CameraType, &savedType, 1);
    if (m_note == "off") m_note = "off (restored)";
}

void Freecam::Tick(Game& game, const Config& config, const MoveKeys& keys, bool writesAllowed,
                   bool lookAllowed, bool teleportPressed, double now) {
    m_game.store(&game, std::memory_order_relaxed);

    long dx = 0;
    long dy = 0;
    DrainMouse(dx, dy);

    if (!config.freecamEnabled || !writesAllowed) {
        if (m_active) Release(game, true);
        m_lockPrimitive = 0;
        return;
    }

    const uintptr_t camera = game.Status().camera;
    if (m_active && camera != m_camera) {
        // The client replaced the camera object (respawn / place change). Never write the saved
        // state into the old pointer; drop the session and arm on the new camera below.
        Release(game, false);
    }
    if (!m_active && !Activate(game, now)) {
        m_lockPrimitive = 0;
        return;
    }
    if (!m_active) return;

    const double dt = m_lastTick < 0.0 ? 0.0 : std::clamp(now - m_lastTick, 0.0, 0.1);
    m_lastTick = now;

    if (lookAllowed) {
        if (dx != 0) m_yaw -= static_cast<float>(dx) * kRadiansPerPixel;
        if (dy != 0) {
            m_pitch = std::clamp(m_pitch - static_cast<float>(dy) * kRadiansPerPixel, -kMaxPitch,
                                 kMaxPitch);
        }
        if (m_yaw > kPi || m_yaw < -kPi) m_yaw = std::remainder(m_yaw, kTwoPi);
    }

    const float cosYaw = std::cos(m_yaw);
    const float sinYaw = std::sin(m_yaw);
    const float cosPitch = std::cos(m_pitch);
    const float sinPitch = std::sin(m_pitch);

    if (dt > 0.0 && lookAllowed) {
        const float moveForward = (keys.forward ? 1.0f : 0.0f) - (keys.back ? 1.0f : 0.0f);
        const float moveRight = (keys.right ? 1.0f : 0.0f) - (keys.left ? 1.0f : 0.0f);
        const float moveUp = (keys.up ? 1.0f : 0.0f) - (keys.down ? 1.0f : 0.0f);
        if (moveForward != 0.0f || moveRight != 0.0f || moveUp != 0.0f) {
            const Vec3 look{-sinYaw * cosPitch, sinPitch, -cosYaw * cosPitch};
            const Vec3 right{cosYaw, 0.0f, -sinYaw};
            Vec3 move{look.x * moveForward + right.x * moveRight, look.y * moveForward + moveUp,
                      look.z * moveForward + right.z * moveRight};
            const float length =
                std::sqrt(move.x * move.x + move.y * move.y + move.z * move.z);
            if (length > 1.0f) {
                move.x /= length;
                move.y /= length;
                move.z /= length;
            }
            const float speed = std::clamp(config.freecamSpeed, 0.1f, 20.0f) * kBaseSpeedStuds;
            Vec3 candidate{m_position.x + move.x * speed * static_cast<float>(dt),
                           m_position.y + move.y * speed * static_cast<float>(dt),
                           m_position.z + move.z * speed * static_cast<float>(dt)};
            if (ValidPoint(candidate)) m_position = candidate;
        }
    }

    Frame frame;
    ComposeFrame(m_yaw, m_pitch, m_position, frame.m);
    Publish(frame);

    const GameStatus& status = game.Status();
    const bool primitiveLive =
        status.flyReady && status.primitive != 0 && game.PrimitiveIsLive(status.primitive);

    // Lock Character Position: hold the root primitive where it was when the lock took effect.
    if (config.freecamLockCharacter && primitiveLive) {
        if (m_lockPrimitive != status.primitive) {
            Vec3 live{};
            if (game.Read(status.primitive + RbxOffsets::PrimitivePosition, live) &&
                ValidPoint(live)) {
                m_lockPrimitive = status.primitive;
                m_lockedPosition = live;
            }
        }
        if (m_lockPrimitive == status.primitive) {
            game.WriteTagged(Game::WriteTag::Freecam,
                             m_lockPrimitive + RbxOffsets::PrimitivePosition, &m_lockedPosition,
                             sizeof(m_lockedPosition));
        }
    } else {
        m_lockPrimitive = 0;
    }

    // Teleport on click: pressing the configured key while the camera is detached moves the local
    // character to the free camera position. (The reference label is "Teleport on click"; the
    // control is a key chip, so it is keyed, not a mouse click.)
    if (teleportPressed && lookAllowed) {
        if (!primitiveLive) {
            m_note = "teleport: no local character";
        } else {
            const Vec3 dest = m_position;
            if (game.WriteTagged(Game::WriteTag::Freecam,
                                 status.primitive + RbxOffsets::PrimitivePosition, &dest,
                                 sizeof(dest))) {
                if (m_lockPrimitive == status.primitive) m_lockedPosition = dest;
                m_note = "teleported character to camera";
            } else {
                m_note = "teleport refused (object changed)";
            }
        }
    }
}

void Freecam::Shutdown(Game& game) {
    Release(game, true);
    m_game.store(nullptr, std::memory_order_relaxed);
}
