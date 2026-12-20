# Read-only live ESP check: turns ESP on in the runtime ini, runs mocha.exe against the running
# Roblox client, brings the client to the foreground for ~2 s, captures the client rect, then
# kills mocha.exe and restores the ini. ESP only reads memory; nothing is written to the game.
import ctypes
import ctypes.wintypes as wt
import shutil
import subprocess
import sys
import time
from pathlib import Path

from PIL import ImageGrab

ROOT = Path(__file__).resolve().parent.parent
EXE_DIR = ROOT / "build-verify" / "Release"
INI = EXE_DIR / "roblox_external.ini"
BACKUP = ROOT / "_probe" / "roblox_external.ini.esp_backup"
OUT = ROOT / "evidence" / "esp_live_test.png"

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.SetForegroundWindow.argtypes = [wt.HWND]
user32.ShowWindow.argtypes = [wt.HWND, ctypes.c_int]
user32.GetForegroundWindow.restype = wt.HWND
EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [EnumProc, wt.LPARAM]

out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq RobloxPlayerBeta.exe", "/FO", "CSV", "/NH"],
                     capture_output=True, text=True).stdout
pids = []
for line in out.splitlines():
    parts = [p.strip('"') for p in line.split('","')]
    if len(parts) >= 2 and parts[0] == "RobloxPlayerBeta.exe":
        pids.append(int(parts[1]))
if not pids:
    print("RobloxPlayerBeta.exe not running")
    sys.exit(1)
pid = pids[0]

# Main client window: the largest visible top-level window owned by that pid.
best = (0, None)
def on_window(hwnd, _):
    global best
    if not user32.IsWindowVisible(hwnd):
        return True
    owner = wt.DWORD(0)
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
    if owner.value != pid:
        return True
    r = wt.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(r)):
        return True
    area = (r.right - r.left) * (r.bottom - r.top)
    if area > best[0]:
        best = (area, (hwnd, (r.left, r.top, r.right, r.bottom)))
    return True
user32.EnumWindows(EnumProc(on_window), 0)
if best[1] is None:
    print("no visible Roblox window")
    sys.exit(1)
hwnd, rect = best[1]
print("roblox window", hex(hwnd), rect)

shutil.copyfile(INI, BACKUP)
text = INI.read_text(encoding="utf-8", errors="ignore")
lines = []
for line in text.splitlines():
    if line.startswith("esp_enabled="):
        line = "esp_enabled=1"
    elif line.startswith("esp_tracers="):
        line = "esp_tracers=1"
    elif line.startswith("esp_chams="):
        line = "esp_chams=0"
    lines.append(line)
INI.write_text("\n".join(lines) + "\n", encoding="utf-8", errors="ignore")

prev = user32.GetForegroundWindow()
proc = subprocess.Popen([str(EXE_DIR / "mocha.exe")])
try:
    time.sleep(3.5)
    user32.ShowWindow(hwnd, 9)
    user32.SetForegroundWindow(hwnd)
    time.sleep(1.5)
    img = ImageGrab.grab(bbox=rect)
    img.save(OUT)
    print("saved", OUT, img.size, "foreground now", hex(user32.GetForegroundWindow()),
          "roblox", hex(hwnd))
finally:
    proc.terminate()
    try:
        proc.wait(timeout=3)
    except Exception:
        proc.kill()
    shutil.copyfile(BACKUP, INI)
    if prev:
        user32.SetForegroundWindow(prev)
