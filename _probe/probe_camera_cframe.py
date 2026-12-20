"""Read-only check of the Camera CFrame (rotation at +0xC0, position at +0xE4) on the live client.

Prints the 3x3 rotation, its orthonormality, the look/right/up axes, the translation, and the
VisualEngine view-matrix forward vector so the freecam math can be confirmed instead of guessed.

    python _probe/probe_camera_cframe.py
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_FAKE_DM = 0xAF0
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
CAM_ROTATION = 0xC0
CAM_POSITION = 0xE4
CAM_TYPE = 0x120
VE_VIEW_MATRIX = 0x1B0

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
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


def main():
    pid = pid_of("RobloxPlayerBeta.exe")
    if not pid:
        raise SystemExit("RobloxPlayerBeta.exe not running")
    h = k32.OpenProcess(0x0410, False, pid)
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

    def u64(addr):
        b = rd(addr, 8)
        return struct.unpack("<Q", b)[0] if b else None

    visual = u64(base + VISUAL_ENGINE_POINTER)
    fake = u64(visual + VISUAL_FAKE_DM) if visual else None
    real = u64(fake + FAKE_TO_REAL) if fake else None
    ws = u64(real + DM_WORKSPACE) if real else None
    camera = u64(ws + WS_CAMERA) if ws else None
    print(f"pid {pid} base 0x{base:X} visual 0x{visual or 0:X} camera 0x{camera or 0:X}")

    raw = rd(camera + CAM_ROTATION, 36)
    r = struct.unpack("<9f", raw) if raw else None
    if r is None:
        raise SystemExit("camera rotation unreadable")
    print("Camera+0xC0 rotation (row-major):")
    for row in range(3):
        print("  ", " ".join(f"{r[row * 3 + c]:+.4f}" for c in range(3)))
    cols = [(r[0], r[3], r[6]), (r[1], r[4], r[7]), (r[2], r[5], r[8])]
    for name, v in zip(("col0", "col1", "col2"), cols):
        print(f"  {name} = ({v[0]:+.4f}, {v[1]:+.4f}, {v[2]:+.4f}) norm {sum(x * x for x in v) ** 0.5:.4f}")
    dots = [sum(a * b for a, b in zip(cols[i], cols[j])) for i, j in ((0, 1), (0, 2), (1, 2))]
    print("  col dot products:", " ".join(f"{d:+.4f}" for d in dots))

    raw = rd(camera + CAM_POSITION, 12)
    pos = struct.unpack("<3f", raw) if raw else None
    print("Camera+0xE4 position:", pos)
    raw = rd(camera + CAM_ROTATION + 0xB0, 48)
    if raw:
        vals = struct.unpack("<12f", raw)
        print("Camera+0x170 duplicate CFrame:")
        for row in range(3):
            print("  ", " ".join(f"{vals[row * 3 + c]:+.4f}" for c in range(3)))
        print("  translation:", tuple(round(v, 4) for v in vals[9:12]))
    raw = rd(camera + CAM_TYPE, 4)
    if raw:
        print("CameraType:", struct.unpack("<i", raw)[0])

    raw = rd(visual + VE_VIEW_MATRIX, 64)
    if raw:
        m = struct.unpack("<16f", raw)
        print("View matrix row3 (forward, -forward.eye):",
              " ".join(f"{v:+.4f}" for v in m[12:16]))
        print("View matrix row0:", " ".join(f"{v:+.4f}" for v in m[0:4]))
        print("View matrix row1:", " ".join(f"{v:+.4f}" for v in m[4:8]))


if __name__ == "__main__":
    main()
