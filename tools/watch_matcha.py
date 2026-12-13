"""Watch what a second external writes into the client while it runs.

Polls the objects a silent aim is known to touch (camera block incl. the packed
viewport pair, MouseService, InputObject) plus the real cursor and foreground
window, and records every field that changes, with timestamps and decoded values.
A spoof shows up as a field that leaves its resting value and returns.

    python tools/watch_matcha.py [seconds] [outfile]

Read-only. Exits on its own after <seconds> (default 90).
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time
from collections import defaultdict

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
TH32CS_SNAPMODULE = 0x00000008

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
user32.GetForegroundWindow.restype = wt.HWND
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]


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


def module_base(pid, name=b"RobloxPlayerBeta.exe"):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid)
    e = MODULEENTRY32W()
    e.dwSize = ctypes.sizeof(MODULEENTRY32W)
    base = 0
    ok = k32.Module32FirstW(snap, ctypes.byref(e))
    while ok:
        if e.szModule.lower() == name.decode().lower():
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


OFFS = {}


def load_offsets(path="src/offsets_roblox.hpp"):
    """Read the chain offsets from the one place that owns them."""
    import re
    with open(path, "r", encoding="utf-8", errors="ignore") as fh:
        text = fh.read()
    for name in ("VisualEnginePointer", "VisualEngineFakeDataModel", "FakeDataModelRealDataModel",
                 "DataModelWorkspace", "WorkspaceCurrentCamera", "CameraRotation",
                 "CameraViewport"):
        m = re.search(r"inline\s+uintptr_t\s+" + name + r"\s*=\s*(0x[0-9A-Fa-f]+)", text)
        if m:
            OFFS[name] = int(m.group(1), 16)
    return OFFS


def resolve(handle, base):
    visual = q(handle, base + OFFS["VisualEnginePointer"])
    if not visual or visual < 0x10000:
        return None
    fake = q(handle, visual + OFFS["VisualEngineFakeDataModel"])
    dm = q(handle, fake + OFFS["FakeDataModelRealDataModel"]) if fake and fake > 0x10000 else 0
    ws = q(handle, dm + OFFS["DataModelWorkspace"]) if dm and dm > 0x10000 else 0
    cam = q(handle, ws + OFFS["WorkspaceCurrentCamera"]) if ws and ws > 0x10000 else 0
    return cam or None


def cursor():
    p = wt.POINT()
    user32.GetCursorPos(ctypes.byref(p))
    return p.x, p.y


def fg_title():
    h = user32.GetForegroundWindow()
    n = user32.GetWindowTextLengthW(h)
    b = ctypes.create_unicode_buffer(n + 1)
    user32.GetWindowTextW(h, b, n + 1)
    return b.value


def decode(block, off, prev_word, word):
    a = struct.pack("<I", prev_word)
    b = struct.pack("<I", word)
    fa, fb = struct.unpack("<f", a)[0], struct.unpack("<f", b)[0]
    ia, ib = prev_word, word
    pa = struct.unpack("<hh", a)
    pb = struct.unpack("<hh", b)
    return f"int {ia}->{ib}  i16 {pa}->{pb}  f {fa:g}->{fb:g}"


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 90.0
    outfile = sys.argv[2] if len(sys.argv) > 2 else "matcha_watch.log"
    mouse_service = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0

    pid = pid_of()
    if not pid:
        print("client not running")
        return 1
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print("OpenProcess failed:", ctypes.get_last_error())
        return 1
    base = module_base(pid)
    load_offsets()

    cam = resolve(h, base)
    if not cam:
        print("camera chain did not resolve")
        return 1

    log = open(outfile, "w", encoding="utf-8", buffering=1)
    print(f"client pid {pid} camera 0x{cam:X}; writing {outfile}; {seconds:.0f}s")

    def build_watch():
        items = [("camera", cam, 0x800)]
        if mouse_service:
            items.append(("mouse", mouse_service, 0x140))
            obj = q(h, mouse_service + 0xE8)
            if not obj or obj < 0x10000:
                obj = q(h, mouse_service + 0xF8)
            if obj and obj > 0x10000:
                items.append(("input", obj, 0x140))
            print(f"mouse service 0x{mouse_service:X} input object 0x{(obj or 0):X}")
        return items

    watch = build_watch()
    prev = {}
    for name, addr, size in watch:
        data = read(h, addr, size)
        if data:
            prev[name] = data

    changes = defaultdict(list)   # (block, off) -> [(t, desc, newword)]
    counts = defaultdict(int)
    last_cursor = cursor()
    last_fg = fg_title()
    start = time.perf_counter()
    last_recheck = 0.0
    polls = 0

    log.write(f"# start {time.strftime('%H:%M:%S')} pid {pid} camera 0x{cam:X}\n")
    while time.perf_counter() - start < seconds:
        now = time.perf_counter() - start
        polls += 1
        for name, addr, size in watch:
            data = read(h, addr, size)
            if not data:
                continue
            old = prev.get(name)
            if old is not None and old != data:
                for off in range(0, size, 4):
                    w_old = struct.unpack_from("<I", old, off)[0]
                    w_new = struct.unpack_from("<I", data, off)[0]
                    if w_old == w_new:
                        continue
                    key = (name, off)
                    counts[key] += 1
                    if len(changes[key]) < 60:
                        changes[key].append((now, decode(None, off, w_old, w_new), w_new))
                    log.write(f"{now:9.3f} {name}+0x{off:03X} {decode(None, off, w_old, w_new)}\n")
            prev[name] = data

        cur = cursor()
        if cur != last_cursor:
            log.write(f"{now:9.3f} cursor {last_cursor} -> {cur}\n")
            last_cursor = cur
        t = fg_title()
        if t != last_fg:
            log.write(f"{now:9.3f} foreground {t!r}\n")
            last_fg = t

        if now - last_recheck > 2.0:
            last_recheck = now
            newcam = resolve(h, base)
            if newcam and newcam != cam:
                log.write(f"{now:9.3f} camera object changed 0x{cam:X} -> 0x{newcam:X}\n")
                cam = newcam
                watch = build_watch()
                prev = {}
                d = read(h, cam, 0x800)
                if d:
                    prev["camera"] = d
        time.sleep(0.001)

    log.write(f"# end {time.strftime('%H:%M:%S')} polls {polls}\n")
    log.close()

    print(f"polls {polls} over {seconds:.0f}s")
    print("\noffsets that changed (top 30):")
    for (name, off), n in sorted(counts.items(), key=lambda kv: -kv[1])[:30]:
        samples = changes[(name, off)][:3]
        print(f"  {name}+0x{off:03X}  changes {n}")
        for ts, desc, _ in samples:
            print(f"      @{ts:7.3f}  {desc}")
    if not counts:
        print("  no field changed in the watched blocks")
    print(f"\nfull timeline: {outfile}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
