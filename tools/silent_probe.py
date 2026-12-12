"""Read/write probe of the Roblox mouse cursor field.

Answers one question: after an external write to InputObject+MousePosition, does the
client put its own value back, and how fast? That decides whether a pin can ever win
the frame the shot ray is computed in.

Run with the player attached to a server and the cursor over the viewport:
    python tools/silent_probe.py <mouse_service_address> [seconds]
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008

INPUT_OFFSET = 0xE8
INPUT_OFFSET2 = 0xF8
MOUSE_POSITION = 0xBC

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]


def open_process(pid):
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                        PROCESS_VM_OPERATION, False, pid)
    if not h:
        raise OSError(ctypes.get_last_error(), "OpenProcess")
    return h


def read(h, addr, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
        return None
    if got.value != size:
        return None
    return buf.raw


def write(h, addr, data):
    got = ctypes.c_size_t()
    return bool(k32.WriteProcessMemory(h, ctypes.c_void_p(addr), data, len(data),
                                       ctypes.byref(got))) and got.value == len(data)


def u64(h, addr):
    raw = read(h, addr, 8)
    return struct.unpack("<Q", raw)[0] if raw else 0


def v2(h, addr):
    raw = read(h, addr, 8)
    return struct.unpack("<ff", raw) if raw else None


WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def find_window(pid):
    found = []
    def cb(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and u32.IsWindowVisible(hwnd):
            n = u32.GetWindowTextLengthW(hwnd)
            title = ctypes.create_unicode_buffer(n + 1)
            u32.GetWindowTextW(hwnd, title, n + 1)
            if title.value.strip():
                found.append((hwnd, title.value))
        return True
    u32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def client_rect(hwnd):
    rect = wt.RECT()
    u32.GetClientRect(hwnd, ctypes.byref(rect))
    origin = wt.POINT(0, 0)
    u32.ClientToScreen(hwnd, ctypes.byref(origin))
    return origin.x, origin.y, rect.right - rect.left, rect.bottom - rect.top


def cursor_in_window(hwnd):
    pt = wt.POINT()
    u32.GetCursorPos(ctypes.byref(pt))
    ox, oy, _, _ = client_rect(hwnd)
    return (pt.x - ox, pt.y - oy)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    service = int(sys.argv[1], 0)
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 2.0

    pid = None
    import subprocess
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith('"robloxplayerbeta.exe"'):
            pid = int(line.split('","')[1])
            break
    if pid is None:
        print("RobloxPlayerBeta.exe not running")
        return 1
    h = open_process(pid)
    print(f"pid {pid} service 0x{service:X}")

    inp = u64(h, service + INPUT_OFFSET) or u64(h, service + INPUT_OFFSET2)
    print(f"input object 0x{inp:X}")
    if not inp:
        print("no input object")
        return 1
    addr = inp + MOUSE_POSITION
    print(f"field 0x{addr:X} reads {v2(h, addr)}")

    windows = find_window(pid)
    best = None
    for hwnd, title in windows:
        ox, oy, cw, ch = client_rect(hwnd)
        print(f"window 0x{hwnd:X} client {ox},{oy} {cw}x{ch} \"{title}\"")
        if cw > 200 and ch > 200 and (best is None or cw * ch > best[2] * best[3]):
            best = (hwnd, ox, oy, cw, ch)
    if best is None:
        print("no visible game window")
        return 1
    hwnd, ox, oy, cw, ch = best
    print(f"testing against hwnd 0x{hwnd:X} origin {ox},{oy} size {cw}x{ch}")

    # Identity: move the real cursor to two known client points and read the field.
    for tx, ty in ((cw * 0.35, ch * 0.45), (cw * 0.65, ch * 0.55)):
        u32.SetCursorPos(int(ox + tx), int(oy + ty))
        time.sleep(0.15)
        reading = v2(h, addr)
        print(f"  cursor client {tx:.0f},{ty:.0f} -> field {reading}")
    u32.SetForegroundWindow(hwnd)
    time.sleep(0.1)
    cx, cy = cursor_in_window(hwnd)
    print(f"cursor in client {cx},{cy}")

    real = v2(h, addr) or (float(cx), float(cy))
    print(f"field before test {real}")
    test = (real[0] + 111.0, real[1] + 77.0)
    print(f"writing test value {test} (real {real})")
    if not write(h, addr, struct.pack("<ff", *test)):
        print("write refused")
        return 1

    readback = v2(h, addr)
    print(f"readback immediately {readback}")

    # Sample until the client puts a different value back, up to `seconds`.
    start = time.perf_counter()
    deadline = start + seconds
    changes = []
    last = readback
    while time.perf_counter() < deadline:
        cur = v2(h, addr)
        if cur is not None and last is not None and (abs(cur[0] - last[0]) > 0.001 or
                                                     abs(cur[1] - last[1]) > 0.001):
            changes.append((time.perf_counter() - start, last, cur))
            last = cur
            if len(changes) >= 12:
                break
        time.sleep(0.002)
    print(f"changes seen: {len(changes)}")
    for dt, prev, cur in changes:
        print(f"  +{dt*1000:7.1f} ms  {prev[0]:8.1f},{prev[1]:8.1f} -> {cur[0]:8.1f},{cur[1]:8.1f}")
    if not changes:
        print(f"  field still holds {last} after {seconds:.1f}s: client does NOT rewrite it "
              f"unless the cursor moves")

    # Put the real value back.
    write(h, addr, struct.pack("<ff", *real))
    print(f"restored {v2(h, addr)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
