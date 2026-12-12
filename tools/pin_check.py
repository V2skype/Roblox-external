"""Focused live check of the silent-aim pin.

Puts the Roblox window in the foreground, starts the overlay, lets it run for a few
seconds without touching the mouse buttons, then closes it and reports whether the pin
was written while the button was up (that is the fix: the field has to hold the target
before the press, not from the press onwards).
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time

u32 = ctypes.WinDLL("user32")
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE_DIR = os.path.join(ROOT, "build", "Release")
JOURNAL = os.path.join(EXE_DIR, "write_journal.live.txt")


def pid_of(name):
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def windows(pid):
    found = []
    def cb(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            n = u32.GetWindowTextLengthW(hwnd)
            title = ctypes.create_unicode_buffer(n + 1)
            u32.GetWindowTextW(hwnd, title, n + 1)
            rect = wt.RECT()
            u32.GetClientRect(hwnd, ctypes.byref(rect))
            found.append((hwnd, title.value, rect.right - rect.left, rect.bottom - rect.top))
        return True
    u32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def main():
    pid = pid_of("RobloxPlayerBeta.exe")
    if not pid:
        print("player not running")
        return 1
    wins = [w for w in windows(pid) if w[2] > 200 and w[3] > 200]
    if not wins:
        print("no game window")
        return 1
    hwnd, title, w, h = wins[0]
    print(f"game window 0x{hwnd:X} {w}x{h} \"{title}\"")
    u32.SetForegroundWindow(hwnd)
    time.sleep(0.4)

    def silent_count():
        if not os.path.exists(JOURNAL):
            return 0
        with open(JOURNAL, "r", encoding="utf-8", errors="replace") as f:
            return sum(1 for line in f if "silent-aim" in line)

    before = silent_count()
    proc = subprocess.Popen([os.path.join(EXE_DIR, "roblox_external.exe")], cwd=EXE_DIR)
    # The overlay is created after we focused the game, so focus can land on it again. Put the
    # game back in front once it is up, otherwise the aim correctly refuses to act.
    time.sleep(1.5)
    u32.SetForegroundWindow(hwnd)
    time.sleep(0.3)
    print(f"game refocused, foreground 0x{u32.GetForegroundWindow():X} (game 0x{hwnd:X})")
    print("letting it run 6 s with no clicks")
    time.sleep(6.0)

    # Close only the overlay, not the game.
    closed = False
    for h2, t2, cw, ch in windows(proc.pid):
        u32.PostMessageW(h2, 0x0010, 0, 0)
        closed = True
    if not closed:
        print("no overlay window to close")
    try:
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        print("overlay did not exit, terminating")
        proc.terminate()
    time.sleep(0.5)

    after = silent_count()
    silent = []
    with open(JOURNAL, "r", encoding="utf-8", errors="replace") as f:
        silent = [line.strip() for line in f if "silent-aim" in line]
    print(f"silent-aim writes: {before} before, {after} now")
    for line in silent[:5]:
        print(" ", line)
    if silent:
        print("  ...")
        print(" ", silent[-1])
    else:
        diag = os.path.join(EXE_DIR, "roblox_external_diagnostics.txt")
        if os.path.exists(diag):
            with open(diag, "r", encoding="utf-8", errors="replace") as f:
                for line in f:
                    if line.startswith("silent") or line.startswith("aimbot"):
                        print("  diag:", line.strip())
    return 0 if silent else 2


if __name__ == "__main__":
    sys.exit(main())
