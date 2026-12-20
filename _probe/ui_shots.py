"""Preview UI capture helper: launches mocha.exe --preview, clicks at given screen points and
saves screenshots. Used only for visual review of the overlay; it never touches the game."""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time
from PIL import ImageGrab

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build-verify", "Release", "mocha.exe")
WORKDIR = os.path.join(ROOT, "build-verify", "Release")
OUT = os.path.join(ROOT, "evidence")

user32 = ctypes.windll.user32


def find_overlay():
    """Returns (left, top, right, bottom) of the MochaOverlay window, or None."""
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(hwnd, lparam):
        cls = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(hwnd, cls, 64)
        if cls.value == "MochaOverlay":
            rect = wt.RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(rect))
            found.append((rect.left, rect.top, rect.right, rect.bottom))
        return True

    user32.EnumWindows(cb, 0)
    return found


def click(x, y):
    user32.SetCursorPos(int(x), int(y))
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, 0)  # left down
    time.sleep(0.05)
    user32.mouse_event(0x0004, 0, 0, 0, 0)  # left up
    time.sleep(0.35)


def shot(name, box=None):
    img = ImageGrab.grab(all_screens=True)
    if box:
        img = img.crop(box)
    path = os.path.join(OUT, name)
    img.save(path)
    print("saved", path, img.size)


def main():
    proc = subprocess.Popen([EXE, "--preview"], cwd=WORKDIR)
    time.sleep(4.0)
    wins = find_overlay()
    print("overlay windows:", wins)
    shot("mocha_hud_new_full.png")
    script = sys.argv[1] if len(sys.argv) > 1 else ""
    if script == "hud":
        # Just capture the top-left HUD crop from the overlay's own rect.
        if wins:
            l, t, r, b = wins[-1]
            shot("mocha_hud_new_topleft.png", (l, t, min(l + 900, r), min(t + 220, b)))
    elif script == "tabs":
        if wins:
            l, t, r, b = wins[-1]
            shot("mocha_tabs_full.png", (l, t, r, b))
    try:
        proc.terminate()
    except Exception:
        pass
    time.sleep(0.5)


if __name__ == "__main__":
    main()
