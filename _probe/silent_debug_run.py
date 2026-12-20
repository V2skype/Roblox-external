"""Debug run of the Magic-Bullet silent aim path: prints the cursor position the overlay sees,
sample of Camera+0x284 and the write journal while the overlay is running, then closes cleanly
and restores the config.

    python _probe/silent_debug_run.py [fov]
"""
import sys
import time
import ctypes
import ctypes.wintypes as wt
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import silent_live_arm_test2 as arm  # noqa: E402

u32 = arm.u32
k32 = arm.k32


def main():
    fov = float(sys.argv[1]) if len(sys.argv) > 1 else 500.0
    live = arm.Live()
    print(f"pid {live.pid} hwnd {live.hwnd}")

    original = arm.INI.read_text(encoding="utf-8", errors="replace") if arm.INI.exists() else ""
    if not arm.BACKUP.exists() and arm.INI.exists():
        arm.shutil.copyfile(arm.INI, arm.BACKUP)

    test_ini = original
    for key, value in [
        ("aim_enabled", "0"), ("aim_mode", "2"),
        ("silent_method", "3"), ("silent_key_mode", "2"),
        ("silent_team_check", "0"), ("silent_vis_check", "0"), ("silent_health_check", "0"),
        ("silent_sticky", "0"), ("silent_hit_chance_on", "0"), ("silent_predict_on", "0"),
        ("silent_distance", "3000"), ("silent_fov_on", "1"), ("silent_fov", str(int(fov))),
        ("aim_target_part", "0"), ("silent_skip_projectiles", "1"),
        ("silent_tracers", "1"), ("hitsound_enabled", "1"),
    ]:
        test_ini = arm.set_key(test_ini, key, value)

    cam = live.camera()
    before = live.field(cam)
    print("before field", before[:2] if before else None, "dims", live.dims(cam))
    app = None
    try:
        arm.INI.write_text(test_ini, encoding="utf-8")
        journal = arm.JOURNAL
        if journal.exists():
            journal.unlink()
        app = subprocess.Popen([str(arm.EXE)])
        time.sleep(3.0)
        overlay_hwnd = arm.find_overlay_window(app.pid)
        print("overlay pid", app.pid, "hwnd", overlay_hwnd)
        arm.force_foreground(live.hwnd)
        time.sleep(0.6)

        def cursor_client():
            pt = wt.POINT()
            u32.GetCursorPos(ctypes.byref(pt))
            u32.ScreenToClient(wt.HWND(live.hwnd), ctypes.byref(pt))
            return pt.x, pt.y

        for i in range(16):
            f = live.field(live.camera())
            cr = cursor_client()
            fg = u32.GetForegroundWindow()
            print(f"  t{i}: field={f[:2] if f else None} cursor_client={cr} fg_is_game={fg == live.hwnd}")
            time.sleep(0.25)

        if journal.exists():
            text = journal.read_text(encoding="utf-8", errors="replace")
            lines = text.splitlines()
            print("journal lines:", len(lines))
            for line in lines[:12]:
                print("   ", line)
        else:
            print("no journal file at", journal)

        # The app writes the journal every 5 s; wait for the next snapshot as well.
        time.sleep(3.0)
        if journal.exists():
            text = journal.read_text(encoding="utf-8", errors="replace")
            print("journal after wait:", len(text.splitlines()), "lines")

        if overlay_hwnd:
            u32.PostMessageW(wt.HWND(overlay_hwnd), 0x0010, 0, 0)
        try:
            app.wait(timeout=4)
            print("overlay exit", app.returncode)
        except Exception:
            app.terminate()
        app = None
        time.sleep(0.4)
        after = live.field(live.camera())
        print("after field", after[:2] if after else None)
    finally:
        if app is not None:
            app.terminate()
        cur = live.field(live.camera())
        if before and cur and cur[:2] != before[:2]:
            live.wr(live.camera() + arm.CAM_VP_PAIR, before[2])
            print("safety restored")
        if original:
            arm.INI.write_text(original, encoding="utf-8")


if __name__ == "__main__":
    main()
