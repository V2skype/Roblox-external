"""Live test for Freecam. Enables freecam in the ini, launches mocha.exe attached to the running
Roblox client, focuses the game, holds W and moves the mouse, checks Camera+0xC0/+0xE4 and
CameraType, then closes mocha and verifies the camera was restored. Restores the ini in all paths.

    python _probe/freecam_live_test.py
"""
import ctypes
import ctypes.wintypes as wt
import os
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORKDIR = os.path.join(ROOT, "build-verify", "Release")
EXE = os.path.join(WORKDIR, "mocha.exe")
INI = os.path.join(WORKDIR, "roblox_external.ini")

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_FAKE_DM = 0xAF0
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
CAM_ROTATION = 0xC0
CAM_TYPE = 0x120
VE_VIEW_MATRIX = 0x1B0
PROCESS_ALL = 0x0418 | 0x0020

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
u32 = ctypes.windll.user32
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL


def pid_of(name):
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {name}", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            return int(parts[1])
    return 0


def game_window(pid):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(hwnd, lparam):
        proc = wt.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(proc))
        if proc.value == pid and u32.IsWindowVisible(hwnd):
            name = ctypes.create_unicode_buffer(128)
            u32.GetClassNameW(hwnd, name, 128)
            if name.value == "WINDOWSCLIENT":
                found.append(hwnd)
        return True

    u32.EnumWindows(cb, 0)
    return found[0] if found else 0


def overlay_window(pid):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(hwnd, lparam):
        proc = wt.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(proc))
        if proc.value == pid:
            name = ctypes.create_unicode_buffer(64)
            u32.GetClassNameW(hwnd, name, 64)
            if name.value == "MochaOverlay":
                found.append(hwnd)
        return True

    u32.EnumWindows(cb, 0)
    return found[0] if found else 0


class Mem:
    def __init__(self, pid):
        self.h = k32.OpenProcess(PROCESS_ALL, False, pid)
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

    def rd(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        if not k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)) \
                or got.value != size:
            return None
        return buf.raw

    def u64(self, addr):
        b = self.rd(addr, 8)
        return struct.unpack("<Q", b)[0] if b else None

    def camera(self):
        visual = self.u64(self.base + VISUAL_ENGINE_POINTER)
        fake = self.u64(visual + VISUAL_FAKE_DM) if visual else None
        real = self.u64(fake + FAKE_TO_REAL) if fake else None
        ws = self.u64(real + DM_WORKSPACE) if real else None
        camera = self.u64(ws + WS_CAMERA) if ws else None
        return visual, camera

    def frame(self, camera):
        raw = self.rd(camera + CAM_ROTATION, 48)
        return struct.unpack("<12f", raw) if raw else None

    def type(self, camera):
        raw = self.rd(camera + CAM_TYPE, 1)
        return struct.unpack("<B", raw)[0] if raw else None

    def local_primitive(self):
        def u64(a):
            b = self.rd(a, 8)
            return struct.unpack("<Q", b)[0] if b else None

        def stdstr(o):
            size = u64(o + 0x10)
            cap = u64(o + 0x18)
            if size is None or cap is None or size == 0 or size > 64:
                return None
            addr = o if cap <= 15 else u64(o)
            b = self.rd(addr, size)
            return b.decode("ascii", "replace") if b else None

        def cname(o):
            d = u64(o + 0x18)
            if not d or d < 0x10000:
                return None
            n = u64(d + 0x08)
            return stdstr(n) if n and n >= 0x10000 else None

        def children(o):
            cont = u64(o + 0x70)
            if not cont:
                return []
            b, e = u64(cont), u64(cont + 8)
            if not (b and e and e >= b and (e - b) % 0x10 == 0 and (e - b) <= 0x20000):
                return []
            out = []
            for i in range((e - b) // 0x10):
                v = u64(b + i * 0x10)
                if v and v > 0x10000:
                    out.append(v)
            return out

        dm_holder = u64(self.base + 0x940D350)
        dm = u64(dm_holder + 0x1F8) if dm_holder else None
        if not dm:
            return 0
        players = None
        for k in children(dm):
            if cname(k) == "Players":
                players = k
                break
        if not players:
            return 0
        lp = u64(players + 0x118)
        model = u64(lp + 0x2D0) if lp else None
        if not model:
            return 0
        for child in children(model):
            if stdstr(child + 0x68) == "HumanoidRootPart":
                return u64(child + 0x178) or 0
        return 0

    def primitive_position(self, primitive):
        raw = self.rd(primitive + 0xD4, 12)
        return struct.unpack("<3f", raw) if raw else None

    def view_axes(self, visual):
        raw = self.rd(visual + VE_VIEW_MATRIX, 64)
        if not raw:
            return None
        m = struct.unpack("<16f", raw)
        sx = (m[0] ** 2 + m[1] ** 2 + m[2] ** 2) ** 0.5
        sy = (m[4] ** 2 + m[5] ** 2 + m[6] ** 2) ** 0.5
        if sx < 1e-3 or sy < 1e-3:
            return None
        rde, ude, fde = -m[3] / sx, -m[7] / sy, -m[15]
        eye = ((m[0] / sx) * rde + (m[4] / sy) * ude + m[12] * fde,
               (m[1] / sx) * rde + (m[5] / sy) * ude + m[13] * fde,
               (m[2] / sx) * rde + (m[6] / sy) * ude + m[14] * fde)
        return ((m[0] / sx, m[1] / sx, m[2] / sx), (m[4] / sy, m[5] / sy, m[6] / sy),
                (m[12], m[13], m[14]), eye)


def key_event(vk, down):
    u32.keybd_event(vk, 0, 0 if down else 2, 0)


def mouse_move(dx, dy):
    inp = (wt.DWORD * 4)(0, dx & 0xFFFFFFFF, dy & 0xFFFFFFFF, 0)
    # INPUT: type=0 (mouse), then MOUSEINPUT {dx, dy, mouseData, dwFlags, time, dwExtraInfo}
    class MOUSEINPUT(ctypes.Structure):
        _fields_ = [("dx", wt.LONG), ("dy", wt.LONG), ("mouseData", wt.DWORD),
                    ("dwFlags", wt.DWORD), ("time", wt.DWORD), ("dwExtraInfo", ctypes.c_size_t)]
    class INPUTUNION(ctypes.Union):
        _fields_ = [("mi", MOUSEINPUT), ("pad", ctypes.c_byte * 32)]
    class INPUT(ctypes.Structure):
        _fields_ = [("type", wt.DWORD), ("u", INPUTUNION)]
    inp = INPUT()
    inp.type = 0
    inp.u.mi.dx = dx
    inp.u.mi.dy = dy
    inp.u.mi.dwFlags = 0x0001  # MOUSEEVENTF_MOVE
    u32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(INPUT))


def patch_ini(enable):
    with open(INI, "r", encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    out = []
    seen = set()
    for line in lines:
        key = line.split("=", 1)[0].strip()
        if key == "freecam_enabled":
            out.append("freecam_enabled=%d" % (1 if enable else 0))
            seen.add(key)
        elif key == "freecam_speed":
            out.append("freecam_speed=3.0")
            seen.add(key)
        elif key == "freecam_lock_character":
            out.append("freecam_lock_character=1")
            seen.add(key)
        else:
            out.append(line)
    if "freecam_enabled" not in seen:
        out.append("freecam_enabled=%d" % (1 if enable else 0))
    with open(INI, "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")


def main():
    pid = pid_of("RobloxPlayerBeta.exe")
    if not pid:
        raise SystemExit("RobloxPlayerBeta.exe not running")
    hwnd = game_window(pid)
    print("pid", pid, "game hwnd", hex(hwnd or 0))
    mem = Mem(pid)
    visual, camera = mem.camera()
    print("base 0x%X visual 0x%X camera 0x%X" % (mem.base, visual or 0, camera or 0))
    if not camera:
        raise SystemExit("camera not resolved")

    backup = open(INI, "rb").read()
    patch_ini(True)
    proc = None
    try:
        start_type = mem.type(camera)
        start = mem.frame(camera)
        start_axes = mem.view_axes(visual)
        print("before: type", start_type, "pos", tuple(round(v, 3) for v in start[9:12]),
              "eye", tuple(round(v, 3) for v in start_axes[3]))
        proc = subprocess.Popen([EXE], cwd=WORKDIR)
        # wait for the overlay to detach the camera (type becomes 6)
        detached = False
        for i in range(100):
            time.sleep(0.1)
            if proc.poll() is not None:
                print("mocha exited early", proc.returncode)
                return 1
            t = mem.type(camera)
            if t == 6:
                detached = True
                print("detached after %.1fs" % ((i + 1) * 0.1))
                break
        if not detached:
            print("FAIL: camera was not detached; last type", mem.type(camera))
            return 1
        time.sleep(0.4)
        base_frame = mem.frame(camera)
        print("active: pos", tuple(round(v, 3) for v in base_frame[9:12]))

        # focus the game and hold W (the ALT tap unlocks SetForegroundWindow for this process)
        u32.ShowWindow(hwnd, 9)
        if u32.GetForegroundWindow() != hwnd:
            u32.keybd_event(0x12, 0, 0, 0)
            u32.keybd_event(0x12, 0, 2, 0)
            time.sleep(0.1)
            u32.SetForegroundWindow(hwnd)
        time.sleep(0.25)
        print("foreground is game:", u32.GetForegroundWindow() == hwnd)
        primitive = mem.local_primitive()
        root_before = mem.primitive_position(primitive) if primitive else None
        print("local root primitive", hex(primitive), "pos",
              tuple(round(v, 2) for v in root_before) if root_before else None)
        key_event(0x57, True)
        time.sleep(0.8)
        key_event(0x57, False)
        time.sleep(0.15)
        root_locked = mem.primitive_position(primitive) if primitive else None
        if root_before and root_locked:
            drift = max(abs(root_locked[i] - root_before[i]) for i in range(3))
            print("lock check: root drift while W held %.3f studs (locked = stays ~0)" % drift)
        moved = mem.frame(camera)
        delta = [moved[9 + i] - base_frame[9 + i] for i in range(3)]
        look = [-base_frame[2], -base_frame[5], -base_frame[8]]
        print("after W: pos", tuple(round(v, 3) for v in moved[9:12]),
              "delta", tuple(round(v, 3) for v in delta),
              "look", tuple(round(v, 3) for v in look))
        print("W moved along look:", sum(delta[i] * look[i] for i in range(3)) > 1.0)

        # mouse look: move the mouse right 200 counts
        before_rot = mem.frame(camera)
        for _ in range(10):
            mouse_move(20, 0)
            time.sleep(0.01)
        time.sleep(0.15)
        after_rot = mem.frame(camera)
        rot_changed = max(abs(after_rot[i] - before_rot[i]) for i in range(9))
        print("mouse rotation delta max %.4f" % rot_changed,
              "right", tuple(round(v, 3) for v in (after_rot[0], after_rot[3], after_rot[6])))
        print("mouse look changed rotation:", rot_changed > 0.01)

        # teleport on click key (N = 0x4E): character root should jump to the camera position
        cam_before_tp = mem.frame(camera)
        key_event(0x4E, True)
        time.sleep(0.08)
        key_event(0x4E, False)
        time.sleep(0.12)
        root_after = mem.primitive_position(primitive) if primitive else None
        if root_after:
            dist = sum((root_after[i] - cam_before_tp[9 + i]) ** 2 for i in range(3)) ** 0.5
            print("teleport: root", tuple(round(v, 2) for v in root_after),
                  "camera", tuple(round(v, 2) for v in cam_before_tp[9:12]),
                  "distance %.2f" % dist)

        # close the overlay
        ov = overlay_window(proc.pid)
        print("overlay hwnd", hex(ov or 0))
        if ov:
            u32.PostMessageW(ov, 0x0010, 0, 0)  # WM_CLOSE
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            print("mocha did not exit on WM_CLOSE; terminating")
            proc.terminate()
            proc.wait(timeout=3)
        time.sleep(0.3)
        end_type = mem.type(camera)
        end = mem.frame(camera)
        end_axes = mem.view_axes(visual)
        print("after close: type", end_type, "pos", tuple(round(v, 3) for v in end[9:12]),
              "eye", tuple(round(v, 3) for v in end_axes[3]) if end_axes else None)
        restored_pos = all(abs(end[9 + i] - start[9 + i]) < 2.0 for i in range(3))
        print("type restored:", end_type == start_type, "position restored:", restored_pos)
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                pass
        with open(INI, "wb") as f:
            f.write(backup)
        print("ini restored")


if __name__ == "__main__":
    sys.exit(main())
