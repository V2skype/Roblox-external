"""Live silent-aim (Magic-Bullet) arming test against the running Roblox client.

Reads the camera viewport field (Camera+0x284), the camera CFrame and the overlay's write
journal while a real opponent is inside the silent-aim FOV, then closes the overlay cleanly
(WM_CLOSE) so its own shutdown path restores the field. The config is backed up and restored.

    python _probe/silent_live_arm_test2.py
"""
import ctypes
import ctypes.wintypes as wt
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE_DIR = ROOT / "build-verify" / "Release"
EXE = EXE_DIR / "mocha.exe"
INI = EXE_DIR / "mocha.ini" if (EXE_DIR / "mocha.ini").exists() else EXE_DIR / "roblox_external.ini"
DIAG = ROOT / "_probe" / "diag_arm2.txt"
JOURNAL = EXE_DIR / "write_journal.live.txt"
BACKUP = ROOT / "_probe" / "roblox_external.ini.arm2_backup"

# Round-trip offsets for the live build (offsets.live.ini, version-c1f9d027352b4852).
FAKE_DM_PTR = 0x940D350
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
CAM_VP_PAIR = 0x284
CAM_VP_DIMS = 0x2C4
CAM_CFRAME = 0xC0
IO_MOUSE_POS = 0xBC

u32 = ctypes.WinDLL("user32", use_last_error=True)
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL
k32.WriteProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                   ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.restype = wt.BOOL
u32.FindWindowW.restype = wt.HWND
u32.FindWindowW.argtypes = [wt.LPCWSTR, wt.LPCWSTR]
u32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
                ("hModule", wt.HMODULE), ("szModule", ctypes.c_char * 256),
                ("szExePath", ctypes.c_char * 260)]


def pids_of(name):
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {name}", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    result = []
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            result.append(int(parts[1]))
    return result


class Live:
    def __init__(self):
        pids = pids_of("RobloxPlayerBeta.exe")
        if not pids:
            raise SystemExit("RobloxPlayerBeta.exe not running")
        self.pid = pids[0]
        self.h = k32.OpenProcess(0x0410, False, self.pid)
        if not self.h:
            raise SystemExit("OpenProcess failed")
        psapi.EnumProcessModulesEx.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
                                               ctypes.POINTER(wt.DWORD), wt.DWORD]
        psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]
        mods = (wt.HMODULE * 512)()
        need = wt.DWORD(0)
        psapi.EnumProcessModulesEx(self.h, mods, ctypes.sizeof(mods), ctypes.byref(need), 0x03)
        self.base = 0
        for i in range(need.value // ctypes.sizeof(wt.HMODULE)):
            nb = ctypes.create_unicode_buffer(260)
            psapi.GetModuleBaseNameW(self.h, mods[i], nb, 260)
            if nb.value.lower() == "robloxplayerbeta.exe":
                self.base = mods[i] or 0
                break
        best = [0, 0]

        @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
        def visit(hwnd, _):
            owner = wt.DWORD()
            u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
            if owner.value == self.pid and u32.IsWindowVisible(hwnd):
                r = wt.RECT()
                u32.GetClientRect(hwnd, ctypes.byref(r))
                area = (r.right - r.left) * (r.bottom - r.top)
                if area > best[0]:
                    best[0], best[1] = area, hwnd
            return True

        u32.EnumWindows(visit, 0)
        self.hwnd = best[1]

    def rd(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        if not k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)) \
                or got.value != size:
            return None
        return buf.raw

    def wr(self, addr, data):
        buf = ctypes.create_string_buffer(data, len(data))
        got = ctypes.c_size_t(0)
        ok = k32.WriteProcessMemory(self.h, ctypes.c_void_p(addr), buf, len(data), ctypes.byref(got))
        return bool(ok) and got.value == len(data)

    def u64(self, addr):
        b = self.rd(addr, 8)
        return struct.unpack("<Q", b)[0] if b else None

    def camera(self):
        dm = self.u64(self.base + FAKE_DM_PTR)
        if not dm:
            return 0
        real = self.u64(dm + FAKE_TO_REAL)
        if not real:
            return 0
        ws = self.u64(real + DM_WORKSPACE)
        if not ws:
            return 0
        return self.u64(ws + WS_CAMERA) or 0

    def input_object(self):
        dm = self.u64(self.base + FAKE_DM_PTR)
        if not dm:
            return 0
        real = self.u64(dm + FAKE_TO_REAL)
        if not real:
            return 0
        cont = self.u64(real + 0x70)
        if not cont:
            return 0
        begin = self.u64(cont)
        end = self.u64(cont + 8)
        if not (begin and end and end >= begin and (end - begin) % 0x10 == 0 and end - begin <= 0x10000):
            return 0

        def stdstr(o):
            size = self.u64(o + 0x10)
            cap = self.u64(o + 0x18)
            if size is None or cap is None or size == 0 or size > 64:
                return None
            addr = o if cap <= 15 else self.u64(o)
            b = self.rd(addr, size)
            return b.decode("ascii", "replace") if b else None

        for i in range((end - begin) // 0x10):
            obj = self.u64(begin + i * 0x10)
            if not obj or obj < 0x10000:
                continue
            d = self.u64(obj + 0x18)
            if not d or d < 0x10000:
                continue
            n = self.u64(d + 0x08)
            if not n or n < 0x10000:
                continue
            if stdstr(n) == "MouseService":
                return self.u64(obj + 0xE8) or 0
        return 0

    def field(self, cam):
        raw = self.rd(cam + CAM_VP_PAIR, 4)
        if raw is None:
            return None
        word = struct.unpack("<I", raw)[0]
        return word & 0xFFFF, (word >> 16) & 0xFFFF, raw

    def dims(self, cam):
        raw = self.rd(cam + CAM_VP_DIMS, 8)
        return struct.unpack("<2f", raw) if raw else None

    def cframe(self, cam):
        raw = self.rd(cam + CAM_CFRAME, 48)
        return struct.unpack("<12f", raw) if raw else None

    def mouse_pos(self, io):
        if not io:
            return None
        raw = self.rd(io + IO_MOUSE_POS, 8)
        return struct.unpack("<2f", raw) if raw else None


def parse_diag(text):
    cam = 0
    m = re.search(r"^camera\s*:\s*(0x[0-9A-Fa-f]+)", text, re.M)
    if m:
        cam = int(m.group(1), 16)
    wm = re.search(r"^view matrix\s*:\s*(.+)$", text, re.M)
    matrix = [float(v) for v in wm.group(1).split()] if wm else None
    entities = []
    for line in text.splitlines():
        em = re.match(r"\s+(\S+)\s+local=(\d)\s+valid=1\s+hp=([\d.]+)/[\d.]+\s+center=([-\d.,]+)\s+half=([-\d.,]+)\s+root=([-\d.,]+)\s+vel=\S+\s+head=\S+\s+screen=(.+)$", line)
        if not em:
            continue
        name, local, hp, center, half, root, screen = em.groups()
        entities.append({"name": name, "local": local == "1", "hp": float(hp),
                         "center": [float(v) for v in center.split(",")],
                         "half": [float(v) for v in half.split(",")]})
    return cam, matrix, entities


def w2s(m, world, w, h):
    x, y, z = world
    depth = m[12] * x + m[13] * y + m[14] * z + m[15]
    if depth <= 0.05:
        return None
    nx = (m[0] * x + m[1] * y + m[2] * z + m[3]) / depth
    ny = (m[4] * x + m[5] * y + m[6] * z + m[7]) / depth
    sx = (m[0] ** 2 + m[1] ** 2 + m[2] ** 2) ** 0.5
    sy = (m[4] ** 2 + m[5] ** 2 + m[6] ** 2) ** 0.5
    if sx > 1e-3 and sy > 1e-3:
        ea, va = sy / sx, w / h
        if 0.2 < ea < 5.0 and 0.2 < va < 5.0:
            nx *= ea / va
    return ((nx * 0.5 + 0.5) * w, (0.5 - ny * 0.5) * h)


def set_key(text, key, value):
    pattern = re.compile(rf"^{re.escape(key)}=.*$", re.M)
    if pattern.search(text):
        return pattern.sub(f"{key}={value}", text)
    return text.rstrip() + f"\n{key}={value}\n"


def force_foreground(hwnd):
    fg = u32.GetForegroundWindow()
    fg_tid = u32.GetWindowThreadProcessId(fg, None) if fg else 0
    cur_tid = k32.GetCurrentThreadId()
    attached = False
    if fg_tid and fg_tid != cur_tid:
        attached = bool(u32.AttachThreadInput(cur_tid, fg_tid, True))
    u32.ShowWindow(wt.HWND(hwnd), 9)
    u32.BringWindowToTop(wt.HWND(hwnd))
    u32.SetForegroundWindow(wt.HWND(hwnd))
    u32.SetFocus(wt.HWND(hwnd))
    if attached:
        u32.AttachThreadInput(cur_tid, fg_tid, False)


def find_overlay_window(pid):
    found = [0]

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def visit(hwnd, _):
        owner = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            cls = ctypes.create_unicode_buffer(64)
            u32.GetClassNameW(hwnd, cls, 64)
            if cls.value == "MochaOverlay":
                found[0] = hwnd
                return False
        return True

    u32.EnumWindows(visit, 0)
    return found[0]


def main():
    live = Live()
    print(f"pid {live.pid} hwnd {live.hwnd} base {hex(live.base)}")

    if INI.exists() and not BACKUP.exists():
        shutil.copyfile(INI, BACKUP)
    original = INI.read_text(encoding="utf-8", errors="replace") if INI.exists() else ""

    if pids_of("mocha.exe"):
        print("a mocha.exe is already running; close it before running this test")
        return 1

    # Snapshot before anything: the target must be in front of the camera already.
    subprocess.run([str(EXE), "--diag", str(DIAG), "2"], capture_output=True, timeout=40)
    text = DIAG.read_text(encoding="utf-8", errors="replace")
    _cam, matrix, entities = parse_diag(text)
    if not matrix:
        print("no view matrix in diag; client not in game?")
        return 1
    W, H = 1920.0, 1080.0
    cx, cy = W * 0.5, H * 0.5
    fov = float(sys.argv[1]) if len(sys.argv) > 1 else 300.0
    cand = []
    for e in entities:
        if e["local"]:
            continue
        p = w2s(matrix, e["center"], W, H)
        if not p:
            continue
        d = ((p[0] - cx) ** 2 + (p[1] - cy) ** 2) ** 0.5
        if d <= fov and -200 < p[0] < W + 200 and -200 < p[1] < H + 200:
            cand.append((d, e, p))
    if not cand:
        print(f"no non-local entity projected inside the {fov:.0f} px FOV at the centre")
        for e in entities[:12]:
            p = w2s(matrix, e["center"], W, H) if not e["local"] else None
            print("  ", e["name"], "local" if e["local"] else "", "center", e["center"], "screen", p)
        return 2
    cand.sort(key=lambda item: item[0])
    dist, target, tscreen = cand[0]
    print(f"target {target['name']} hp {target['hp']} centre-screen ({tscreen[0]:.0f},{tscreen[1]:.0f}) "
          f"dist-from-centre {dist:.0f}px")

    cam = live.camera()
    dims = live.dims(cam)
    before_field = live.field(cam)
    before_cf = live.cframe(cam)
    io = live.input_object()
    print(f"camera {hex(cam)} dims {dims} field {before_field[:2] if before_field else None} "
          f"mouse {live.mouse_pos(io)}")

    test_ini = original
    for key, value in [
        ("aim_enabled", "0"), ("aim_mode", "2"),
        ("silent_method", "3"), ("silent_key_mode", "2"),
        ("silent_team_check", "0"), ("silent_vis_check", "0"), ("silent_health_check", "0"),
        ("silent_sticky", "0"), ("silent_hit_chance_on", "0"), ("silent_predict_on", "0"),
        ("silent_distance", "3000"), ("silent_fov_on", "1"), ("silent_fov", str(int(fov))),
        ("aim_target_part", "0"), ("silent_skip_projectiles", "1"),
    ]:
        test_ini = set_key(test_ini, key, value)

    app = None
    overlay_hwnd = 0
    try:
        INI.write_text(test_ini, encoding="utf-8")
        if JOURNAL.exists():
            JOURNAL.unlink()
        app = subprocess.Popen([str(EXE)])
        time.sleep(4.0)
        overlay_hwnd = find_overlay_window(app.pid)
        print(f"overlay pid {app.pid} hwnd {overlay_hwnd}")
        force_foreground(live.hwnd)
        time.sleep(0.6)
        print("foreground is game:", u32.GetForegroundWindow() == live.hwnd)

        samples = []
        for _ in range(12):
            cam_now = live.camera()
            f = live.field(cam_now)
            cf = live.cframe(cam_now)
            d = live.dims(cam_now)
            mp = live.mouse_pos(live.input_object())
            samples.append((f[:2] if f else None, cf, d, mp))
            time.sleep(0.25)

        seen = set()
        for f, cf, d, mp in samples:
            if f:
                seen.add(f)
        print("field values while armed:", sorted(seen))
        if dims and len(seen) >= 1 and next(iter(seen)) != (int(dims[0]), int(dims[1])):
            for f in seen:
                print(f"  field {f} decodes to target point ({dims[0] - f[0] / 2:.1f}, {dims[1] - f[1] / 2:.1f})")
        # Did the view move while the field was spoofed?
        if before_cf and samples[0][1]:
            rot0 = before_cf[:9]
            rot1 = samples[-1][1][:9]
            delta = max(abs(a - b) for a, b in zip(rot0, rot1))
            pos_delta = max(abs(a - b) for a, b in zip(before_cf[9:12], samples[-1][1][9:12]))
            print(f"camera rotation delta {delta:.4f}, position delta {pos_delta:.3f} studs")
        print("mouse positions:", sorted({tuple(round(v) for v in s[3]) for s in samples if s[3]}))

        # Give the overlay time to take its 5 s journal snapshot.
        time.sleep(2.5)
        if JOURNAL.exists():
            jtext = JOURNAL.read_text(encoding="utf-8", errors="replace")
            lines = [l.strip() for l in jtext.splitlines() if "silent" in l.lower()]
            print(f"journal silent entries: {len(lines)}")
            for l in lines[:6]:
                print("   ", l)
            if not lines:
                print("journal head:", "\n".join(jtext.splitlines()[:8]))

        # Clean close: WM_CLOSE -> WM_DESTROY -> PostQuitMessage -> loop exit -> Shutdown -> restore.
        if overlay_hwnd:
            u32.PostMessageW(wt.HWND(overlay_hwnd), 0x0010, 0, 0)
        try:
            app.wait(timeout=4)
            print("overlay exited with code", app.returncode)
        except Exception:
            print("overlay did not exit on WM_CLOSE; terminating")
            app.terminate()
            try:
                app.wait(timeout=4)
            except Exception:
                app.kill()
        app = None
        time.sleep(0.4)

        after = live.field(live.camera())
        print("field after overlay exit:", after[:2] if after else None)
        if after and before_field and after[:2] != before_field[:2]:
            ok = live.wr(cam + CAM_VP_PAIR, before_field[2])
            fixed = live.field(live.camera())
            print("restored manually:", ok, fixed[:2] if fixed else None)
        return 0
    finally:
        if app is not None:
            app.terminate()
            try:
                app.wait(timeout=4)
            except Exception:
                app.kill()
        # Safety net: never leave the viewport pair spoofed by a test that ended early.
        if before_field:
            cur = live.field(live.camera())
            if cur and cur[:2] != before_field[:2]:
                live.wr(cam + CAM_VP_PAIR, before_field[2])
                print("safety restore written")
        if original:
            INI.write_text(original, encoding="utf-8")
        if u32.IsWindow(live.hwnd):
            force_foreground(live.hwnd)


if __name__ == "__main__":
    sys.exit(main())
