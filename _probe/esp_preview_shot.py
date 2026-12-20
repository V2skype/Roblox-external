"""Preview capture of the ESP Preview drawer (preview mode only; never touches the game)."""
import ctypes, ctypes.wintypes as wt, os, subprocess, time
from PIL import ImageGrab

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build-verify", "Release", "mocha.exe")
WORKDIR = os.path.join(ROOT, "build-verify", "Release")
OUT = os.path.join(ROOT, "evidence")
user32 = ctypes.windll.user32

def find_overlay():
    found = []
    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(hwnd, lparam):
        cls = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(hwnd, cls, 64)
        if cls.value == "MochaOverlay":
            r = wt.RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(r))
            found.append((r.left, r.top, r.right, r.bottom))
        return True
    user32.EnumWindows(cb, 0)
    return found

proc = subprocess.Popen([EXE, "--preview"], cwd=WORKDIR)
time.sleep(5.0)
wins = find_overlay()
print("overlay windows:", wins)
img = ImageGrab.grab(all_screens=True)
img.save(os.path.join(OUT, "esp_r15_preview_full.png"))
if wins:
    l, t, r, b = wins[-1]
    img.crop((l, t, r, b)).save(os.path.join(OUT, "esp_r15_preview.png"))
    print("saved crop", (l, t, r, b))
proc.terminate()
time.sleep(0.4)
