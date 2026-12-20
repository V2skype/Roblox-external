"""Freecam restore probe: enables freecam in the ini, launches mocha.exe, waits for the camera
to detach, then closes the overlay and samples Camera CFrame and CameraType every 10 ms for one
second to see whether the saved CFrame is written back before the game's own camera controller
touches it. Read-only apart from mocha's own freecam; the ini is restored in all paths.

    python _probe/freecam_restore_probe.py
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
CAM_SUBJECT = 0xB0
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
        return self.u64(ws + WS_CAMERA) if ws else None

    def frame(self, camera):
        raw = self.rd(camera + CAM_ROTATION, 48)
        return struct.unpack("<12f", raw) if raw else None

    def type(self, camera):
        raw = self.rd(camera + CAM_TYPE, 1)
        return struct.unpack("<B", raw)[0] if raw else None

    def subject(self, camera):
        return self.u64(camera + CAM_SUBJECT)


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
    mem = Mem(pid)
    camera = mem.camera()
    if not camera:
        raise SystemExit("camera not resolved")
    print("pid", pid, "camera 0x%X" % camera)

    backup = open(INI, "rb").read()
    patch_ini(True)
    proc = None
    try:
        start_type = mem.type(camera)
        start_subject = mem.subject(camera)
        start = mem.frame(camera)
        print("before: type", start_type, "subject 0x%X" % (start_subject or 0),
              "pos", tuple(round(v, 3) for v in start[9:12]))
        proc = subprocess.Popen([EXE], cwd=WORKDIR)
        detached = False
        for i in range(100):
            time.sleep(0.1)
            if proc.poll() is not None:
                print("mocha exited early", proc.returncode)
                return 1
            if mem.type(camera) == 6:
                detached = True
                break
        if not detached:
            print("FAIL: camera not detached; type", mem.type(camera))
            return 1
        time.sleep(0.3)
        active = mem.frame(camera)
        saved = active
        print("detached; active pos", tuple(round(v, 3) for v in active[9:12]),
              "subject 0x%X" % (mem.subject(camera) or 0))

        ov = overlay_window(proc.pid)
        print("closing overlay", hex(ov or 0))
        if ov:
            u32.PostMessageW(ov, 0x0010, 0, 0)
        t0 = time.time()
        samples = []
        deadline = t0 + 1.0
        exited_at = None
        while time.time() < deadline and len(samples) < 100:
            f = mem.frame(camera)
            t = mem.type(camera)
            ts = time.time() - t0
            if f is not None:
                samples.append((ts, t, f[9], f[10], f[11], mem.subject(camera)))
            if proc.poll() is not None and exited_at is None:
                exited_at = ts
            time.sleep(0.01)
        print("exited at", exited_at)
        prev = None
        for s in samples:
            key = (s[1], round(s[2], 2), round(s[3], 2), round(s[4], 2))
            if key != prev:
                print("  t=%.3f type=%s pos=(%.2f %.2f %.2f) subject=0x%X" % (
                    s[0], s[1], s[2], s[3], s[4], s[5] or 0))
                prev = key
        if not samples:
            print("no samples")
        return 0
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
