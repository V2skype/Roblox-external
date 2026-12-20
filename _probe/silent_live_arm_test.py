"""Live silent-aim (Magic-Bullet) arming test against the running Roblox client.

Reads nothing but the camera viewport field and the overlay's own write journal. The
config is backed up and restored; the only feature enabled is Silent Aim -> Magic-Bullet
with a wide FOV ring and no hit chance. The cursor is parked on a visible target and then
moved into a corner to prove the field is written with the encoded point and restored.

    python _probe/silent_live_arm_test.py
"""
import ctypes
import ctypes.wintypes as wt
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE_DIR = ROOT / "build-verify" / "Release"
INI = EXE_DIR / "roblox_external.ini"
BACKUP = ROOT / "_probe" / "roblox_external.ini.silent_backup"
DIAG = ROOT / "_probe" / "diag_arm_test.txt"
EXE = EXE_DIR / "mocha.exe"

u32 = ctypes.WinDLL("user32", use_last_error=True)
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
u32.mouse_event.argtypes = [wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_size_t]


def pid_of(name="RobloxPlayerBeta.exe"):
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def game_window(pid):
    best = [0, 0]

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def visit(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value != pid or not u32.IsWindowVisible(hwnd):
            return True
        r = wt.RECT()
        u32.GetClientRect(hwnd, ctypes.byref(r))
        area = (r.right - r.left) * (r.bottom - r.top)
        if area > best[0]:
            best[0], best[1] = area, hwnd
        return True

    u32.EnumWindows(visit, 0)
    return best[1]


def force_foreground(hwnd):
    fg = u32.GetForegroundWindow()
    fg_tid = u32.GetWindowThreadProcessId(fg, None) if fg else 0
    cur_tid = k32.GetCurrentThreadId()
    attached = False
    if fg_tid and fg_tid != cur_tid:
        attached = bool(u32.AttachThreadInput(cur_tid, fg_tid, True))
    u32.ShowWindow(wt.HWND(hwnd), 9)
    u32.BringWindowToTop(wt.HWND(hwnd))
    u32.SetForegroundWindow(wt.HWND(hwnd))
    u32.SetFocus(wt.HWND(hwnd))
    if attached:
        u32.AttachThreadInput(cur_tid, fg_tid, False)


def move_cursor(x, y):
    vx, vy = u32.GetSystemMetrics(76), u32.GetSystemMetrics(77)
    vw, vh = u32.GetSystemMetrics(78), u32.GetSystemMetrics(79)
    nx = int((x - vx) * 65535 / max(vw - 1, 1))
    ny = int((y - vy) * 65535 / max(vh - 1, 1))
    u32.mouse_event(0x0001 | 0x8000 | 0x4000, nx, ny, 0, 0)  # MOVE|ABSOLUTE|VIRTUALDESK
    u32.SetCursorPos(int(x), int(y))


def read_field(pid, camera, off=0x284):
    h = k32.OpenProcess(0x0410, False, pid)
    buf = ctypes.create_string_buffer(4)
    got = ctypes.c_size_t()
    ok = k32.ReadProcessMemory(h, ctypes.c_void_p(camera + off), buf, 4, ctypes.byref(got))
    k32.CloseHandle(h)
    if not ok:
        return None
    word = struct.unpack("<I", buf.raw)[0]
    sx = word & 0xFFFF
    sy = (word >> 16) & 0xFFFF
    return (sx - 0x10000 if sx & 0x8000 else sx, sy - 0x10000 if sy & 0x8000 else sy)


def parse_diag(text):
    camera = 0
    m = re.search(r"^camera\s*:\s*(0x[0-9A-Fa-f]+)", text, re.M)
    if m:
        camera = int(m.group(1), 16)
    wm = re.search(r"^view matrix\s*:\s*(.+)$", text, re.M)
    matrix = [float(v) for v in wm.group(1).split()] if wm else None
    entities = []
    for line in text.splitlines():
        em = re.match(r"\s+(\S+)\s+local=(\d)\s+valid=1\s+hp=([\d.]+)/[\d.]+\s+center=([-\d.,]+)\s+half=([-\d.,]+)\s+root=([-\d.,]+)\s+screen=(.+)$", line)
        if not em:
            continue
        name, local, hp, center, half, root, screen = em.groups()
        sm = re.match(r"\(([-\d.]+),([-\d.]+)\)\.\.\(([-\d.]+),([-\d.]+)\)", screen)
        if not sm:
            continue
        cx = [float(v) for v in center.split(",")]
        box = [float(v) for v in sm.groups()]
        entities.append({"name": name, "local": local == "1", "hp": float(hp), "center": cx, "box": box})
    return camera, matrix, entities


def main():
    pid = pid_of()
    if not pid:
        print("RobloxPlayerBeta.exe not running")
        return 1
    hwnd = game_window(pid)
    if not hwnd:
        print("no game window")
        return 1

    shutil.copyfile(INI, BACKUP) if not BACKUP.exists() else None
    original = INI.read_text(encoding="utf-8", errors="replace")

    def set_key(text, key, value):
        pattern = re.compile(rf"^{re.escape(key)}=.*$", re.M)
        if pattern.search(text):
            return pattern.sub(f"{key}={value}", text)
        return text.rstrip() + f"\n{key}={value}\n"

    test_ini = original
    for key, value in [
        ("aim_enabled", "0"), ("aim_mode", "2"),
        ("silent_method", "3"), ("silent_key_mode", "2"),
        ("silent_team_check", "0"), ("silent_vis_check", "0"), ("silent_health_check", "0"),
        ("silent_sticky", "0"), ("silent_hit_chance_on", "0"), ("silent_predict_on", "0"),
        ("silent_distance", "3000"), ("silent_fov_on", "1"), ("silent_fov", "360"),
        ("aim_target_part", "0"), ("silent_skip_projectiles", "1"),
    ]:
        test_ini = set_key(test_ini, key, value)

    prev_fg = u32.GetForegroundWindow()
    prev_pt = wt.POINT()
    u32.GetCursorPos(ctypes.byref(prev_pt))

    app = None
    try:
        INI.write_text(test_ini, encoding="utf-8")
        app = subprocess.Popen([str(EXE)])
        time.sleep(3.0)

        def diag_once():
            subprocess.run([str(EXE), "--diag", str(DIAG), "1"], capture_output=True, timeout=30)
            if not DIAG.exists():
                return 0, [], []
            camera, _matrix, entities = parse_diag(DIAG.read_text(encoding="utf-8", errors="replace"))
            cand = []
            for e in entities:
                if e["local"]:
                    continue
                x0, y0, x1, y1 = e["box"]
                if x1 - x0 > 8 and y1 - y0 > 20 and 8 <= x0 and x1 <= 1912 and 8 <= y0 and y1 <= 1072 and x1 > x0:
                    bx = (x0 + x1) * 0.5
                    by = y0 + 0.10 * (y1 - y0)
                    cand.append((e["name"], bx, by, e["box"]))
            return camera, entities, cand

        def rotate_camera(dx_pixels):
            # Right-drag in the game client rotates the third-person camera.
            u32.mouse_event(0x0008, 0, 0, 0, 0)  # RIGHTDOWN
            time.sleep(0.08)
            remaining = dx_pixels
            while remaining:
                step = max(-25, min(25, remaining))
                u32.mouse_event(0x0001, step, 0, 0, 0)
                remaining -= step
                time.sleep(0.02)
            u32.mouse_event(0x0010, 0, 0, 0, 0)  # RIGHTUP
            time.sleep(0.25)

        force_foreground(hwnd)
        time.sleep(0.3)
        move_cursor(960, 540)

        camera, entities, candidates = diag_once()
        print(f"camera 0x{camera:X}, {len(entities)} entities, on-screen targets: {[(c[0], round(c[1]), round(c[2])) for c in candidates]}")
        for attempt in range(14):
            if candidates:
                break
            rotate_camera(160)
            camera, entities, candidates = diag_once()
            print(f"rotate {attempt + 1}: on-screen targets {[(c[0], round(c[1]), round(c[2])) for c in candidates]}")
        if not candidates:
            print("could not bring a target on screen")
            return 2

        # Pick the target nearest the screen centre for a stable cursor position.
        best = min(candidates, key=lambda c: (c[1] - 960) ** 2 + (c[2] - 540) ** 2)
        name, bx, by, box = best
        print(f"target {name} at ({bx:.0f},{by:.0f}) box={box}")

        before = read_field(pid, camera)
        print("field before      :", before)

        force_foreground(hwnd)
        time.sleep(0.2)
        move_cursor(bx, by)
        time.sleep(0.35)
        samples = []
        for _ in range(6):
            time.sleep(0.25)
            samples.append(read_field(pid, camera))
        print("field while aimed :", samples)
        fg = u32.GetForegroundWindow()
        print("foreground is game:", fg == hwnd)

        move_cursor(40, 1040)
        time.sleep(0.4)
        after = []
        for _ in range(4):
            time.sleep(0.25)
            after.append(read_field(pid, camera))
        print("field after leave :", after)
        for s in samples:
            if s and s != (1920, 1080):
                print(f"implied target point from field: ({1920 - s[0] / 2:.0f}, {1080 - s[1] / 2:.0f})")
                break

        journal = EXE_DIR / "write_journal.live.txt"
        if journal.exists():
            lines = journal.read_text(encoding="utf-8", errors="replace").splitlines()
            silent_lines = [l for l in lines if "silent" in l.lower()]
            print(f"journal silent entries: {len(silent_lines)}")
            for l in silent_lines[:6]:
                print("   ", l.strip())
        return 0
    finally:
        if app is not None:
            app.terminate()
            try:
                app.wait(timeout=5)
            except Exception:
                app.kill()
        INI.write_text(original, encoding="utf-8")
        move_cursor(prev_pt.x, prev_pt.y)
        if prev_fg and u32.IsWindow(prev_fg):
            force_foreground(prev_fg)


if __name__ == "__main__":
    sys.exit(main())
