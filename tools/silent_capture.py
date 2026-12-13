"""Capture the moment a second external spoofs the client's input point.

While nothing is spoofed, `InputObject.MousePosition` equals the real cursor in
client coordinates. This samples that pair and the real cursor every millisecond;
as soon as the field stops matching the cursor (or the camera's packed viewport
pair leaves its resting value), it dumps every field that differs from the last
aligned snapshot, so the spoofed field and its encoding are identified by
measurement instead of assumption.

Three event kinds are logged:
  DIVERGE  field != hardware cursor (client space) -> memory was written, not injected
  JUMP     field moved > threshold between two 1 ms polls
  VIEWPORT camera viewport pair left its resting value

    python tools/silent_capture.py [seconds] [outfile] [MouseService]

Read-only.
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
TH32CS_SNAPMODULE = 0x00000008

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
                ("hModule", wt.HMODULE), ("szModule", wt.WCHAR * 256),
                ("szExePath", wt.WCHAR * 260)]


def pid_of(name="RobloxPlayerBeta.exe"):
    import subprocess
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def module_base(pid):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid)
    e = MODULEENTRY32W()
    e.dwSize = ctypes.sizeof(MODULEENTRY32W)
    base = 0
    ok = k32.Module32FirstW(snap, ctypes.byref(e))
    while ok:
        if e.szModule.lower() == "robloxplayerbeta.exe":
            base = e.modBaseAddr or 0
            break
        ok = k32.Module32NextW(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return base


def read(handle, address, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(handle, ctypes.c_void_p(address), buf, size, ctypes.byref(got)):
        return None
    if got.value != size:
        return None
    return buf.raw


def q(handle, address):
    d = read(handle, address, 8)
    return None if d is None else struct.unpack("<Q", d)[0]


def offsets(path="src/offsets_roblox.hpp"):
    import re
    text = open(path, "r", encoding="utf-8", errors="ignore").read()
    out = {}
    for name in ("VisualEnginePointer", "VisualEngineFakeDataModel", "FakeDataModelRealDataModel",
                 "DataModelWorkspace", "WorkspaceCurrentCamera", "CameraViewport",
                 "CameraViewportSize", "CameraRotation", "MouseServiceInputObject",
                 "MouseServiceInputObject2", "MouseServiceMousePosition"):
        m = re.search(r"inline\s+uintptr_t\s+" + name + r"\s*=\s*(0x[0-9A-Fa-f]+)", text)
        if m:
            out[name] = int(m.group(1), 16)
    return out


def game_window(pid):
    ENUM = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    found = []

    def cb(hwnd, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value != pid:
            return True
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, cls, 256)
        if cls.value == "WINDOWSCLIENT" and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(ENUM(cb), 0)
    return found[0] if found else 0


def client_origin(hwnd):
    pt = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    return pt.x, pt.y


def cursor():
    p = wt.POINT()
    user32.GetCursorPos(ctypes.byref(p))
    return p.x, p.y


def differences(before, after, block):
    out = []
    for off in range(0, min(len(before), len(after)) - 3, 4):
        a = before[off:off + 4]
        b = after[off:off + 4]
        if a == b:
            continue
        ia, ib = struct.unpack("<I", a)[0], struct.unpack("<I", b)[0]
        fa, fb = struct.unpack("<f", a)[0], struct.unpack("<f", b)[0]
        pa, pb = struct.unpack("<hh", a), struct.unpack("<hh", b)
        out.append((block, off, ia, ib, fa, fb, pa, pb))
    return out


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 120.0
    outfile = sys.argv[2] if len(sys.argv) > 2 else "silent_capture.log"
    pid = pid_of()
    if not pid:
        print("client not running")
        return 1
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print("OpenProcess failed", ctypes.get_last_error())
        return 1
    base = module_base(pid)
    O = offsets()
    visual = q(h, base + O["VisualEnginePointer"])
    fake = q(h, visual + O["VisualEngineFakeDataModel"])
    dm = q(h, fake + O["FakeDataModelRealDataModel"])
    ws = q(h, dm + O["DataModelWorkspace"])
    cam = q(h, ws + O["WorkspaceCurrentCamera"])
    if not cam:
        print("camera did not resolve")
        return 1

    hwnd = game_window(pid)
    origin = client_origin(hwnd) if hwnd else (0, 23)
    mouse = None   # MouseService is resolved by the C++; accept one on argv[3]
    if len(sys.argv) > 3:
        mouse = int(sys.argv[3], 0)
    inp = 0
    if mouse:
        inp = q(h, mouse + O.get("MouseServiceInputObject", 0xE8)) or 0
        if not (inp and inp > 0x10000):
            inp = q(h, mouse + O.get("MouseServiceInputObject2", 0xF8)) or 0

    print(f"pid {pid} camera 0x{cam:X} input 0x{inp:X} window 0x{hwnd:X} origin {origin}")
    if not inp:
        print("no input object; pass MouseService address as the 3rd argument")
        return 1
    mousepos = O.get("MouseServiceMousePosition", 0xBC)
    viewport = O.get("CameraViewport", 0x284)
    vpsize = O.get("CameraViewportSize", 0x2C4)

    log = open(outfile, "w", encoding="utf-8", buffering=1)
    log.write(f"# start {time.strftime('%H:%M:%S')} camera 0x{cam:X} input 0x{inp:X} origin {origin}\n")
    print(f"watching for {seconds:.0f}s -> {outfile}")

    cam_size, inp_size = 0x800, 0x140
    captures = 0
    jumps = 0
    diverges = 0
    start = time.perf_counter()
    prev = None
    jump_threshold = 30.0   # px in one 1 ms poll; real mouse motion is far below this
    diverge_threshold = 6.0  # px between field and hardware cursor, in client space
    last_input_check = 0.0
    last_divergence_log = -1.0
    rotation = O.get("CameraRotation", 0xC0)
    # The field/cursor offset has a constant component (client space vs. screen,
    # window frame). Learn it from polls where both sit still; a spoof then shows
    # up as a departure from that learned offset instead of an absolute mismatch.
    stable = []
    base_x = base_y = None
    history = []

    while time.perf_counter() - start < seconds:
        now = time.perf_counter() - start
        # the client replaces InputObject on respawn/join; follow it instead of
        # watching an object that is no longer the live one
        if mouse and now - last_input_check > 0.5:
            last_input_check = now
            live = q(h, mouse + O.get("MouseServiceInputObject", 0xE8)) or 0
            if not (live and live > 0x10000):
                live = q(h, mouse + O.get("MouseServiceInputObject2", 0xF8)) or 0
            if live and live > 0x10000 and live != inp:
                log.write(f"{now:9.3f} input object moved 0x{inp:X} -> 0x{live:X}\n")
                inp = live
                prev = None
        field = read(h, inp + mousepos, 8)
        cam_data = read(h, cam, cam_size)
        inp_data = read(h, inp, inp_size)
        if not field or not cam_data or not inp_data:
            time.sleep(0.001)
            continue
        fx, fy = struct.unpack("<ff", field)
        pair = struct.unpack_from("<hh", cam_data, viewport)
        size = struct.unpack_from("<ff", cam_data, vpsize)
        viewport_bad = pair != (int(size[0]), int(size[1])) and pair != (0, 0)

        # hardware cursor in client space: while nothing is spoofed this is the
        # value the client itself writes into MousePosition
        cur = cursor()
        cx, cy = cur[0] - origin[0], cur[1] - origin[1]
        dvx, dvy = fx - cx, fy - cy
        history.append((fx, fy, cx, cy))
        if len(history) > 4:
            history.pop(0)
        if len(history) == 4:
            fxs = [p[0] for p in history]
            cxs = [p[2] for p in history]
            fys = [p[1] for p in history]
            cys = [p[3] for p in history]
            if max(fxs) - min(fxs) < 1.0 and max(cxs) - min(cxs) < 2 and \
                    max(fys) - min(fys) < 1.0 and max(cys) - min(cys) < 2:
                stable.append((dvx, dvy))
                if len(stable) > 600:
                    stable.pop(0)
                base_x = sorted(s[0] for s in stable)[len(stable) // 2]
                base_y = sorted(s[1] for s in stable)[len(stable) // 2]
        ox, oy = (dvx - base_x, dvy - base_y) if base_x is not None else (dvx, dvy)
        dist = (ox * ox + oy * oy) ** 0.5
        delta = struct.unpack_from("<ff", inp_data, 0xA0)
        rot = struct.unpack_from("<fff", cam_data, rotation)

        if prev is not None:
            dx = abs(fx - prev["x"])
            dy = abs(fy - prev["y"])
            if dx > jump_threshold or dy > jump_threshold or viewport_bad:
                jumps += 1
                log.write(f"\n{now:9.3f} JUMP field ({prev['x']:.2f},{prev['y']:.2f}) -> ({fx:.2f},{fy:.2f}) "
                          f"d=({dx:.1f},{dy:.1f}) viewport_pair={pair} size={size}\n")
                for block, o, ia, ib, fa, fb, pa, pb in (
                        differences(prev["cam"], cam_data, "camera") +
                        differences(prev["inp"], inp_data, "input")):
                    log.write(f"    {block}+0x{o:03X} int {ia}->{ib} f {fa:g}->{fb:g} i16 {pa}->{pb}\n")
                captures += 1
            # a spoofed position shows as a lasting offset from the real cursor,
            # so log one line per episode rather than every poll
            if dist > diverge_threshold and now - last_divergence_log > 0.25:
                diverges += 1
                last_divergence_log = now
                log.write(f"\n{now:9.3f} DIVERGE field ({fx:.2f},{fy:.2f}) cursor ({cx},{cy}) "
                          f"off=({dvx:+.1f},{dvy:+.1f}) base=({base_x},{base_y}) resid=({ox:+.1f},{oy:+.1f}) dist={dist:.1f} "
                          f"delta=({delta[0]:.1f},{delta[1]:.1f}) rot=({rot[0]:.4f},{rot[1]:.4f},{rot[2]:.4f}) "
                          f"viewport_pair={pair}\n")
                for block, o, ia, ib, fa, fb, pa, pb in differences(prev["cam"], cam_data, "camera"):
                    log.write(f"    {block}+0x{o:03X} int {ia}->{ib} f {fa:g}->{fb:g} i16 {pa}->{pb}\n")
        prev = {"x": fx, "y": fy, "cam": cam_data, "inp": inp_data}
        time.sleep(0.001)
        # the window can move between sessions; keep client space current
        if hwnd and int(now) % 5 == 0 and int(now) != getattr(main, "_last_origin_tick", -1):
            main._last_origin_tick = int(now)
            origin = client_origin(hwnd)

    log.write(f"# end jumps {jumps} diverges {diverges} captures {captures}\n")
    log.close()
    print(f"discontinuities {jumps}, cursor divergences {diverges}, capture windows {captures}"
          f"{'' if jumps else ' (the field moved smoothly the whole time)'}")
    print(f"log: {outfile}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
