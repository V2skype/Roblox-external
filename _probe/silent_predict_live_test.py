"""Live check of the Matcha-style silent-aim prediction (velocity / X,Y).

Launches the overlay with Magic-Bullet armed and Prediction X=Y=1.00, places the real
cursor on a moving opponent's head, then compares the field value (Camera+0x284) it writes
against two projections of that opponent from a --diag snapshot taken while armed: the plain
head point and head + Primitive.Velocity / 1.00 (the formula Matcha's tick uses). The field
must sit on the predicted point, not the head point. Config is backed up and restored.

    python _probe/silent_predict_live_test.py
"""
import ctypes
import ctypes.wintypes as wt
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import silent_live_arm_test2 as t2  # noqa: E402

EXE_DIR = ROOT / "build-verify" / "Release"
EXE = EXE_DIR / "mocha.exe"
INI = EXE_DIR / "mocha.ini" if (EXE_DIR / "mocha.ini").exists() else EXE_DIR / "roblox_external.ini"
DIAG = ROOT / "_probe" / "diag_predict.txt"
BACKUP = ROOT / "_probe" / "roblox_external.ini.predict_backup"
u32 = t2.u32


def parse_diag2(text):
    matrix = None
    m = re.search(r"^view matrix\s*:\s*(.+)$", text, re.M)
    if m:
        matrix = [float(v) for v in m.group(1).split()]
    entities = []
    for line in text.splitlines():
        em = re.match(r"\s+(\S+)\s+local=(\d)\s+valid=1\s+hp=([\d.]+)/[\d.]+\s+center=([-\d.,]+)\s+"
                      r"half=([-\d.,]+)\s+root=([-\d.,]+)(.*)$", line)
        if not em:
            continue
        name, local, hp, center, half, root, rest = em.groups()
        vel = re.search(r"vel=([-\d.,]+)", rest)
        head = re.search(r"head=([-\d.,]+)", rest)
        entities.append({
            "name": name, "local": local == "1", "hp": float(hp),
            "center": [float(v) for v in center.split(",")],
            "half": [float(v) for v in half.split(",")],
            "vel": [float(v) for v in vel.group(1).split(",")] if vel else None,
            "head": [float(v) for v in head.group(1).split(",")] if head else None,
        })
    return matrix, entities


def cursor_client(hwnd):
    c = wt.POINT(0, 0)
    u32.GetCursorPos(ctypes.byref(c))
    u32.ScreenToClient(wt.HWND(hwnd), ctypes.byref(c))
    return c.x, c.y


def cursor_screen_of(hwnd, cx, cy):
    p = wt.POINT(int(round(cx)), int(round(cy)))
    u32.ClientToScreen(wt.HWND(hwnd), ctypes.byref(p))
    return p.x, p.y


def run_diag(seconds=1):
    subprocess.run([str(EXE), "--diag", str(DIAG), str(seconds)], capture_output=True, timeout=40)
    return DIAG.read_text(encoding="utf-8", errors="replace")


def main():
    live = t2.Live()
    print(f"pid {live.pid} hwnd {live.hwnd} base {hex(live.base)}")
    if t2.pids_of("mocha.exe"):
        print("a mocha.exe is already running; close it before running this test")
        return 1
    if INI.exists() and not BACKUP.exists():
        shutil.copyfile(INI, BACKUP)
    original = INI.read_text(encoding="utf-8", errors="replace") if INI.exists() else ""

    # Baseline: pick a moving opponent near the cursor and park the real cursor on its head.
    matrix, entities = parse_diag2(run_diag(1))
    if not matrix:
        print("no view matrix in diag; client not in game?")
        return 1
    W, H = 1920.0, 1080.0
    cx0, cy0 = cursor_client(live.hwnd)
    best = None
    for e in entities:
        if e["local"] or not e["head"] or not e["vel"]:
            continue
        p = t2.w2s(matrix, e["head"], W, H)
        if not p or not (0 <= p[0] <= W and 0 <= p[1] <= H):
            continue
        d = ((p[0] - cx0) ** 2 + (p[1] - cy0) ** 2) ** 0.5
        if best is None or d < best[0]:
            best = (d, e, p)
    if best is None:
        print("no opponent with a head/vel projecting on screen in diag")
        for e in entities:
            print("  ", e["name"], "local" if e["local"] else "", "head", e["head"], "vel", e["vel"])
        return 2
    _, target, head_screen = best
    speed = (target["vel"][0] ** 2 + target["vel"][1] ** 2 + target["vel"][2] ** 2) ** 0.5
    print(f"target {target['name']} head-screen ({head_screen[0]:.0f},{head_screen[1]:.0f}) "
          f"vel {target['vel']} speed {speed:.2f}")
    if speed < 1.0:
        print("NOTE: target is stationary; the velocity lead cannot be told apart from zero here")

    ini = original
    for key, value in [
        ("aim_enabled", "0"), ("aim_mode", "2"), ("silent_method", "3"), ("silent_key_mode", "2"),
        ("silent_team_check", "0"), ("silent_vis_check", "0"), ("silent_health_check", "0"),
        ("silent_sticky", "0"), ("silent_hit_chance_on", "0"), ("silent_predict_on", "1"),
        ("silent_predict_x", "1"), ("silent_predict_y", "1"), ("silent_distance", "3000"),
        ("silent_fov_on", "1"), ("silent_fov", "400"), ("aim_target_part", "0"),
        ("silent_skip_projectiles", "1"),
    ]:
        ini = t2.set_key(ini, key, value)

    saved_cursor = wt.POINT(0, 0)
    u32.GetCursorPos(ctypes.byref(saved_cursor))
    sx, sy = cursor_screen_of(live.hwnd, head_screen[0], head_screen[1])
    u32.SetCursorPos(sx, sy)
    app = None
    overlay_hwnd = 0
    try:
        INI.write_text(ini, encoding="utf-8")
        app = subprocess.Popen([str(EXE)])
        time.sleep(4.0)
        overlay_hwnd = t2.find_overlay_window(app.pid)
        t2.force_foreground(live.hwnd)
        time.sleep(0.6)
        print(f"overlay pid {app.pid} hwnd {overlay_hwnd} fg {u32.GetForegroundWindow() == live.hwnd}")

        for trial in range(4):
            text = run_diag(1)
            cam = live.camera()
            f = live.field(cam)
            dims = live.dims(cam) or (W, H)
            matrix, entities = parse_diag2(text)
            if not f or not matrix:
                print("  trial", trial, "no field/matrix")
                continue
            dec = (dims[0] - f[0] / 2.0, dims[1] - f[1] / 2.0)
            match_name = None
            for e in entities:
                if e["local"] or not e["head"]:
                    continue
                p = t2.w2s(matrix, e["head"], W, H)
                if not p:
                    continue
                dd = ((p[0] - dec[0]) ** 2 + (p[1] - dec[1]) ** 2) ** 0.5
                if match_name is None or dd < match_name[0]:
                    match_name = (dd, e["name"], e, p)
            dd, name, e, p_head = match_name
            pred = None
            if e.get("vel"):
                lead = [e["head"][0] + e["vel"][0] / 1.0, e["head"][1] + e["vel"][1] / 1.0,
                        e["head"][2] + e["vel"][2] / 1.0]
                pred = t2.w2s(matrix, lead, W, H)
            dp = None
            if pred:
                dp = ((pred[0] - dec[0]) ** 2 + (pred[1] - dec[1]) ** 2) ** 0.5
            print(f"  trial {trial}: field {f[:2]} -> ({dec[0]:.0f},{dec[1]:.0f})  "
                  f"nearest {name} head ({p_head[0]:.0f},{p_head[1]:.0f}) err {dd:.0f}px  "
                  f"pred ({pred[0]:.0f},{pred[1]:.0f}) err {dp:.0f}px  vel {e['vel']}")

        u32.PostMessageW(wt.HWND(overlay_hwnd), 0x0010, 0, 0) if overlay_hwnd else None
        try:
            app.wait(timeout=4)
            print("overlay exited with code", app.returncode)
        except Exception:
            app.terminate()
        app = None
        time.sleep(0.4)
        after = live.field(live.camera())
        print("field after overlay exit:", after[:2] if after else None)
        return 0
    finally:
        if app is not None:
            app.terminate()
            try:
                app.wait(timeout=4)
            except Exception:
                app.kill()
        INI.write_text(original, encoding="utf-8")
        u32.SetCursorPos(saved_cursor.x, saved_cursor.y)


if __name__ == "__main__":
    sys.exit(main())
