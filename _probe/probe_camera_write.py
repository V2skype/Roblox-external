"""Short live experiment: does writing Camera+0xE4 move the rendered view matrix, and does the
engine put the camera back? Restores the original position in every exit path.

    python _probe/probe_camera_write.py
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
import time

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_FAKE_DM = 0xAF0
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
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

    def cam_pos():
        raw = rd(camera + CAM_POSITION, 12)
        return struct.unpack("<3f", raw) if raw else None

    def view_eye():
        raw = rd(visual + VE_VIEW_MATRIX, 64)
        if not raw:
            return None
        m = struct.unpack("<16f", raw)
        sx = (m[0] ** 2 + m[1] ** 2 + m[2] ** 2) ** 0.5
        sy = (m[4] ** 2 + m[5] ** 2 + m[6] ** 2) ** 0.5
        if sx < 1e-3 or sy < 1e-3:
            return None
        rx, ry, rz = m[0] / sx, m[1] / sx, m[2] / sx
        ux, uy, uz = m[4] / sy, m[5] / sy, m[6] / sy
        rde, ude, fde = -m[3] / sx, -m[7] / sy, -m[15]
        return (rx * rde + ux * ude + m[12] * fde,
                ry * rde + uy * ude + m[13] * fde,
                rz * rde + uz * ude + m[14] * fde)

    original = cam_pos()
    if original is None:
        raise SystemExit("camera position unreadable")
    print("original camera:", tuple(round(v, 4) for v in original))
    print("original view eye:", tuple(round(v, 4) for v in (view_eye() or ())))
    shifted = (original[0] + 5.0, original[1], original[2])
    payload = struct.pack("<3f", *shifted)
    try:
        # 1) single write: does the engine keep it for a frame?
        print("write once:", wr(camera + CAM_POSITION, payload))
        for i in range(8):
            time.sleep(0.01)
            p = cam_pos()
            e = view_eye()
            print(f"  +{i * 10}ms cam=({p[0]:.3f},{p[1]:.3f},{p[2]:.3f}) eye=({e[0]:.3f},{e[1]:.3f},{e[2]:.3f})")
        # 2) hold for 300 ms at ~500 Hz: does the view matrix follow?
        t0 = time.perf_counter()
        samples = []
        while time.perf_counter() - t0 < 0.3:
            wr(camera + CAM_POSITION, payload)
            e = view_eye()
            if e:
                samples.append(e[0])
            time.sleep(0.002)
        moved = sum(1 for x in samples if abs(x - original[0]) > 1.0)
        print(f"held 300ms: {len(samples)} view samples, {moved} with eye.x shifted")
        p = cam_pos()
        e = view_eye()
        print("during hold: cam=", tuple(round(v, 3) for v in p), "eye=", tuple(round(v, 3) for v in e))
    finally:
        ok = wr(camera + CAM_POSITION, struct.pack("<3f", *original))
        print("restore:", ok)
        time.sleep(0.05)
        p = cam_pos()
        e = view_eye()
        print("after restore: cam=", tuple(round(v, 3) for v in p), "eye=", tuple(round(v, 3) for v in e))


if __name__ == "__main__":
    main()
