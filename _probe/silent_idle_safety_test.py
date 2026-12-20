"""Live safety test: Silent Aim -> Magic-Bullet armed while no opponent exists (Roblox home
screen / loading). The viewport field must stay at its rest value, the write journal must show
no silent-aim writes, and a clean close must leave the field untouched.

    python _probe/silent_idle_safety_test.py
"""
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import silent_live_arm_test2 as t2  # noqa: E402

u32 = t2.u32
wt = t2.wt


def main():
    live = t2.Live()
    cam = live.camera()
    before = live.field(cam)
    dims = live.dims(cam)
    io = live.input_object()
    print(f"pid {live.pid} camera {hex(cam)} dims {dims} field {before[:2] if before else None} mouse {live.mouse_pos(io)}")
    if not before:
        print("viewport field unreadable")
        return 1

    original = t2.INI.read_text(encoding="utf-8", errors="replace") if t2.INI.exists() else ""
    if t2.INI.exists() and not t2.BACKUP.exists():
        t2.shutil.copyfile(t2.INI, t2.BACKUP)

    test_ini = original
    for key, value in [
        ("aim_enabled", "0"), ("aim_mode", "2"),
        ("silent_method", "3"), ("silent_key_mode", "2"),
        ("silent_team_check", "0"), ("silent_vis_check", "0"), ("silent_health_check", "0"),
        ("silent_sticky", "0"), ("silent_hit_chance_on", "0"), ("silent_predict_on", "0"),
        ("silent_distance", "3000"), ("silent_fov_on", "1"), ("silent_fov", "300"),
        ("aim_target_part", "0"), ("silent_skip_projectiles", "1"),
    ]:
        test_ini = t2.set_key(test_ini, key, value)

    app = None
    try:
        t2.INI.write_text(test_ini, encoding="utf-8")
        if t2.JOURNAL.exists():
            t2.JOURNAL.unlink()
        app = t2.subprocess.Popen([str(t2.EXE)])
        time.sleep(4.5)
        overlay_hwnd = t2.find_overlay_window(app.pid)
        print(f"overlay pid {app.pid} hwnd {overlay_hwnd} alive={app.poll() is None}")
        t2.force_foreground(live.hwnd)
        time.sleep(0.6)

        seen = set()
        for _ in range(10):
            f = live.field(live.camera())
            if f:
                seen.add(f[:2])
            time.sleep(0.2)
        print("field values while armed:", sorted(seen))

        time.sleep(2.5)
        if t2.JOURNAL.exists():
            jtext = t2.JOURNAL.read_text(encoding="utf-8", errors="replace")
            lines = [l.strip() for l in jtext.splitlines() if "silent" in l.lower()]
            print(f"journal silent entries: {len(lines)}")
            for l in lines[:5]:
                print("   ", l)
            if not lines:
                print("journal head:", " | ".join(l.strip() for l in jtext.splitlines()[:5]))
        else:
            print("no write journal written (no writes at all)")

        if overlay_hwnd:
            u32.PostMessageW(wt.HWND(overlay_hwnd), 0x0010, 0, 0)
        try:
            app.wait(timeout=5)
            print("overlay exited with code", app.returncode)
        except Exception:
            print("overlay did not exit on WM_CLOSE; terminating")
            app.terminate()
            app = None
            time.sleep(0.5)
        app = None
        time.sleep(0.4)
        after = live.field(live.camera())
        print("field after exit:", after[:2] if after else None,
              "unchanged" if after and after[:2] == before[:2] else "CHANGED")
        return 0
    finally:
        if app is not None:
            app.terminate()
            try:
                app.wait(timeout=4)
            except Exception:
                app.kill()
        cur = live.field(live.camera())
        if cur and cur[:2] != before[:2]:
            live.wr(cam + t2.CAM_VP_PAIR, before[2])
            print("safety restore written")
        if original:
            t2.INI.write_text(original, encoding="utf-8")
        if u32.IsWindow(live.hwnd):
            t2.force_foreground(live.hwnd)


if __name__ == "__main__":
    sys.exit(main())
