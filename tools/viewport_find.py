"""Locate the camera's packed int16 viewport field.

Published externals (Foulz C#, Nexus, PSG) redirect the shot by writing
`Camera + Viewport` with

    x = (short)((dims.x - targetScreenX) * 2)
    y = (short)((dims.y - targetScreenY) * 2)

and restoring `(dims.x, dims.y)`. That means the field moves by MINUS TWICE the
cursor delta when the cursor moves. This probe moves the cursor and reports every
4-byte slot in the camera block that reacts that way, so the offset is measured on
the running build instead of assumed.

    python tools/viewport_find.py <camera_address> [block_bytes] [input_object_address]

The cursor is first placed inside the Roblox window: the client ignores mouse
movement while another window is under the cursor, which would make an empty
result meaningless. The known-live mouse field is printed on both reads so a
run where the client saw nothing is visibly inconclusive.
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
import sys
import time

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]


def pid_of(name="RobloxPlayerBeta.exe"):
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def signed16(v):
    return v - 0x10000 if v & 0x8000 else v


def pairs(block):
    """offset -> (x, y) as signed int16 for every 4-byte aligned slot."""
    out = {}
    for off in range(0, len(block) - 3, 4):
        word = struct.unpack_from("<I", block, off)[0]
        out[off] = (signed16(word & 0xFFFF), signed16((word >> 16) & 0xFFFF))
    return out


def game_window_rect(pid):
    """Largest visible top-level window owned by `pid`: (hwnd, rect)."""
    best = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def visitor(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value != pid or not u32.IsWindowVisible(hwnd):
            return True
        r = wt.RECT()
        u32.GetClientRect(hwnd, ctypes.byref(r))
        w, hgt = r.right - r.left, r.bottom - r.top
        if w > 400 and hgt > 300:
            origin = wt.POINT(0, 0)
            u32.ClientToScreen(hwnd, ctypes.byref(origin))
            best.append((w * hgt, hwnd, origin.x, origin.y, origin.x + w, origin.y + hgt))
        return True

    u32.EnumWindows(visitor, 0)
    if not best:
        return None, None
    area, hwnd, left, top, right, bottom = max(best, key=lambda e: e[0])
    return hwnd, (left, top, right, bottom)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    camera = int(sys.argv[1], 0)
    size = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x800
    input_object = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0

    pid = pid_of()
    if not pid:
        print("player not running")
        return 1
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print("OpenProcess failed")
        return 1

    def read(addr, n):
        buf = ctypes.create_string_buffer(n)
        got = ctypes.c_size_t()
        ok = k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, n, ctypes.byref(got))
        return buf.raw if ok and got.value == n else None

    hwnd, rect = game_window_rect(pid)
    if rect:
        left, top, right, bottom = rect
        cx, cy = (left + right) // 2, (top + bottom) // 2
        print(f"window 0x{hwnd:X} rect {left},{top} {right - left}x{bottom - top}")
        u32.ShowWindow(hwnd, 9)  # SW_RESTORE
        u32.SetForegroundWindow(hwnd)
        u32.SetFocus(hwnd)
        time.sleep(0.6)
        print("foreground now: 0x%X" % u32.GetForegroundWindow())
        u32.SetCursorPos(cx, cy)
        time.sleep(0.6)

    pt = wt.POINT()
    u32.GetCursorPos(ctypes.byref(pt))
    start = (pt.x, pt.y)
    before = read(camera, size)
    if not before:
        print(f"camera 0x{camera:X} unreadable")
        return 1
    print(f"camera 0x{camera:X}  cursor {start[0]},{start[1]}  block 0x{size:X}")

    if input_object:
        raw = read(input_object + 0xBC, 8)
        if raw:
            print("mouse field at rest: %.1f, %.1f" % struct.unpack("<ff", raw))

    dx, dy = 60, 40
    u32.SetCursorPos(start[0] + dx, start[1] + dy)
    time.sleep(0.5)
    after = read(camera, size)
    if input_object:
        raw = read(input_object + 0xBC, 8)
        if raw:
            print("mouse field after move: %.1f, %.1f" % struct.unpack("<ff", raw))
    u32.SetCursorPos(start[0], start[1])
    if not after:
        print("second read failed")
        return 1

    pa, pb = pairs(before), pairs(after)
    print(f"\nslots that moved by ({-2 * dx}, {-2 * dy}) - the viewport encoding:")
    found = []
    for off in range(0, size - 3, 4):
        (x0, y0), (x1, y1) = pa[off], pb[off]
        if (x1 - x0, y1 - y0) == (-2 * dx, -2 * dy):
            found.append(off)
            print(f"  +0x{off:03X}  {x0},{y0} -> {x1},{y1}")
    if not found:
        print("  none")

    print("\nslots that moved by the raw delta (plain cursor copy), for reference:")
    for off in range(0, size - 3, 4):
        (x0, y0), (x1, y1) = pa[off], pb[off]
        if (x1 - x0, y1 - y0) == (dx, dy):
            print(f"  +0x{off:03X}  {x0},{y0} -> {x1},{y1}")

    print("\nslots that moved at all:")
    for off in range(0, size - 3, 4):
        if pa[off] != pb[off]:
            print(f"  +0x{off:03X}  {pa[off]} -> {pb[off]}"
                  f"  delta {tuple(b - a for a, b in zip(pa[off], pb[off]))}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
