"""Short live experiment: write a known 90-degree yaw into Camera+0xC0 and read the view matrix
axes, to confirm which rotation columns are right / up / look. Restores the rotation afterwards.

    python _probe/probe_camera_rotation.py
"""
import ctypes
import ctypes.wintypes as wt
import math
import struct
import subprocess
import time

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_FAKE_DM = 0xAF0
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
CAM_ROTATION = 0xC0
CAM_POSITION = 0xE4
VE_VIEW_MATRIX = 0x1B0
PROCESS_ALL = 0x0418 | 0x0020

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


def pid_of(name):
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {name}", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            return int(parts[1])
    return 0


def main():
    pid = pid_of("RobloxPlayerBeta.exe")
    if not pid:
        raise SystemExit("RobloxPlayerBeta.exe not running")
    h = k32.OpenProcess(PROCESS_ALL, False, pid)
    if not h:
        raise SystemExit("OpenProcess failed")
    psapi.EnumProcessModulesEx.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
                                           ctypes.POINTER(wt.DWORD), wt.DWORD]
    psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]
    mods = (wt.HMODULE * 512)()
    need = wt.DWORD(0)
    psapi.EnumProcessModulesEx(h, mods, ctypes.sizeof(mods), ctypes.byref(need), 0x03)
    base = 0
    for i in range(need.value // ctypes.sizeof(wt.HMODULE)):
        nb = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(h, mods[i], nb, 260)
        if nb.value.lower() == "robloxplayerbeta.exe":
            base = mods[i] or 0
            break
    if not base:
        raise SystemExit("module base not found")

    def rd(addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)) \
                or got.value != size:
            return None
        return buf.raw

    def wr(addr, raw):
        got = ctypes.c_size_t(0)
        return bool(k32.WriteProcessMemory(h, ctypes.c_void_p(addr), raw, len(raw),
                                           ctypes.byref(got))) and got.value == len(raw)

    def u64(addr):
        b = rd(addr, 8)
        return struct.unpack("<Q", b)[0] if b else None

    visual = u64(base + VISUAL_ENGINE_POINTER)
    fake = u64(visual + VISUAL_FAKE_DM) if visual else None
    real = u64(fake + FAKE_TO_REAL) if fake else None
    ws = u64(real + DM_WORKSPACE) if real else None
    camera = u64(ws + WS_CAMERA) if ws else None
    if not camera:
        raise SystemExit("camera not resolved")

    def axes():
        raw = rd(visual + VE_VIEW_MATRIX, 64)
        if not raw:
            return None
        m = struct.unpack("<16f", raw)
        sx = (m[0] ** 2 + m[1] ** 2 + m[2] ** 2) ** 0.5
        sy = (m[4] ** 2 + m[5] ** 2 + m[6] ** 2) ** 0.5
        if sx < 1e-3 or sy < 1e-3:
            return None
        return ((m[0] / sx, m[1] / sx, m[2] / sx), (m[4] / sy, m[5] / sy, m[6] / sy),
                (m[12], m[13], m[14]))

    original = rd(camera + CAM_ROTATION, 36)
    if original is None:
        raise SystemExit("camera rotation unreadable")
    print("original rotation:", tuple(round(v, 3) for v in struct.unpack("<9f", original)))
    a = axes()
    if a:
        print("before: right", tuple(round(v, 3) for v in a[0]), "up",
              tuple(round(v, 3) for v in a[1]), "fwd", tuple(round(v, 3) for v in a[2]))
    theta = math.radians(90.0)
    c, s = math.cos(theta), math.sin(theta)
    # row-major RotY: col0=(c,0,-s) right, col1=(0,1,0) up, col2=(s,0,c)
    test = struct.pack("<9f", c, 0.0, s, 0.0, 1.0, 0.0, -s, 0.0, c)
    try:
        print("write rotation:", wr(camera + CAM_ROTATION, test))
        for i in range(4):
            time.sleep(0.02)
            raw = rd(camera + CAM_ROTATION, 36)
            r = struct.unpack("<9f", raw) if raw else None
            a = axes()
            print(f"  +{(i + 1) * 20}ms rot={tuple(round(v, 3) for v in r) if r else None}")
            if a:
                print("    view right", tuple(round(v, 3) for v in a[0]), "up",
                      tuple(round(v, 3) for v in a[1]), "fwd", tuple(round(v, 3) for v in a[2]))
    finally:
        ok = wr(camera + CAM_ROTATION, original)
        print("restore:", ok)
        time.sleep(0.05)
        raw = rd(camera + CAM_ROTATION, 36)
        print("after restore rotation:", tuple(round(v, 3) for v in struct.unpack("<9f", raw)) if raw else None)


if __name__ == "__main__":
    main()
