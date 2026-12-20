"""Read-only: does Camera+0x284 follow the cursor, and how does it encode it?

Brings the Roblox window to the foreground, moves the cursor to a few points inside
its client rect and reads, after each move:
  Camera+0x284  packed int16 pair      (our Magic-Bullet write target)
  Camera+0x2C4  float Vector2          (claimed viewport size)
  InputObject+0xBC float Vector2       (the mouse position field)
Nothing is written to the game. Usage:
    python _probe/camera_viewport_probe.py <camera> <input_object> [hwnd]
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]


def pid_of(name="RobloxPlayerBeta.exe"):
    import subprocess
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    camera = int(sys.argv[1], 0)
    input_object = int(sys.argv[2], 0)
    hwnd = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0
    pid = pid_of()
    if not pid:
        print("RobloxPlayerBeta.exe not running")
        return 1
    h = k32.OpenProcess(0x0410, False, pid)
    if not h:
        print("OpenProcess failed")
        return 1

    def read(addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t()
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
            return None
        return buf.raw

    def signed16(v):
        return v - 0x10000 if v & 0x8000 else v

    class RECT(ctypes.Structure):
        _fields_ = [("l", wt.LONG), ("t", wt.LONG), ("r", wt.LONG), ("b", wt.LONG)]

    rect = RECT()
    u32.GetClientRect(wt.HWND(hwnd), ctypes.byref(rect))
    origin = wt.POINT(0, 0)
    u32.ClientToScreen(wt.HWND(hwnd), ctypes.byref(origin))
    width, height = rect.r - rect.l, rect.b - rect.t
    print(f"client {width}x{height} at ({origin.x},{origin.y})")

    prev_fg = u32.GetForegroundWindow()
    old = wt.POINT()
    u32.GetCursorPos(ctypes.byref(old))
    # Real mouse-move events (absolute, virtual-desktop normalised) so the client receives
    # WM_MOUSEMOVE; a bare SetCursorPos can leave a background window's input stale.
    user32 = u32
    user32.mouse_event.argtypes = [wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_size_t]
    screen_w = u32.GetSystemMetrics(0)
    screen_h = u32.GetSystemMetrics(1)

    def real_move(x, y):
        nx = int(x * 65535 / max(screen_w - 1, 1))
        ny = int(y * 65535 / max(screen_h - 1, 1))
        user32.mouse_event(0x0001 | 0x8000, nx, ny, 0, 0)  # MOUSEEVENTF_MOVE|ABSOLUTE

    def force_foreground(target):
        # Attach to the current foreground thread so Windows' foreground lock lets us switch.
        fg = u32.GetForegroundWindow()
        fg_tid = u32.GetWindowThreadProcessId(fg, None) if fg else 0
        cur_tid = k32.GetCurrentThreadId()
        attached = False
        if fg_tid and fg_tid != cur_tid:
            attached = bool(u32.AttachThreadInput(cur_tid, fg_tid, True))
        u32.ShowWindow(wt.HWND(target), 9)
        u32.BringWindowToTop(wt.HWND(target))
        u32.SetForegroundWindow(wt.HWND(target))
        u32.SetFocus(wt.HWND(target))
        if attached:
            u32.AttachThreadInput(cur_tid, fg_tid, False)

    try:
        force_foreground(hwnd)
        time.sleep(0.5)
        fg = u32.GetForegroundWindow()
        print(f"foreground now {fg} (wanted {hwnd})")
        pts = [(width // 2, height // 2), (width // 4, height // 4), (width * 3 // 4, height * 3 // 4),
               (width // 2 + 200, height // 2 - 120), (width // 2, height // 2)]
        print(f"{'cursor':>12} | {'cam+0x284':>16} | {'2*(W-c),2*(H-c)':>18} | {'cam+0x2C4':>16} | {'input+0xBC':>16}")
        for (cx, cy) in pts:
            real_move(origin.x + cx, origin.y + cy)
            time.sleep(0.3)
            real = wt.POINT()
            u32.GetCursorPos(ctypes.byref(real))
            raw = read(camera + 0x284, 4)
            dims = read(camera + 0x2C4, 8)
            mouse = read(input_object + 0xBC, 8)
            if raw is None or dims is None or mouse is None:
                print(f"({cx},{cy}) read failed")
                continue
            word = struct.unpack("<I", raw)[0]
            vx = signed16(word & 0xFFFF)
            vy = signed16((word >> 16) & 0xFFFF)
            fx, fy = struct.unpack("<ff", dims)
            mx, my = struct.unpack("<ff", mouse)
            rcx = real.x - origin.x
            rcy = real.y - origin.y
            fmt = (2 * (fx - rcx), 2 * (fy - rcy))
            print(f"({cx:4d},{cy:4d}) | {vx:6d},{vy:6d}      | {fmt[0]:7.0f},{fmt[1]:7.0f}    | "
                  f"{fx:6.0f},{fy:6.0f}  | {mx:6.0f},{my:6.0f}  (real {rcx},{rcy})")
    finally:
        real_move(old.x, old.y)
        if prev_fg:
            u32.SwitchToThisWindow(wt.HWND(prev_fg), True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
