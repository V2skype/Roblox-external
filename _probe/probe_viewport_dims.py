"""Read-only check of the three viewport-size sources the silent-aim encoder can use.

Prints, for the running RobloxPlayerBeta.exe:
  * VisualEngine+0xB10 float[4]   (Game::ViewportSize's primary source, visualengine.get_dimensions())
  * Camera+0x2C4 float[2]         (Game::ViewportSize's fallback)
  * Camera+0x284 packed int16 pair (the silent-aim shot point, at rest == (W, H))

    python _probe/probe_viewport_dims.py
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
from pathlib import Path

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_FAKE_DM = 0xAF0
FAKE_TO_REAL = 0x1F8
DM_WORKSPACE = 0x168
WS_CAMERA = 0x4D0
CAM_VP_PAIR = 0x284
CAM_VP_DIMS = 0x2C4
VE_DIMS = 0xB10

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
                ("hModule", wt.HMODULE), ("szModule", ctypes.c_char * 256),
                ("szExePath", ctypes.c_char * 260)]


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

    print(f"pid {pid} base 0x{base:X}")
    print(f"visual 0x{visual or 0:X} camera 0x{camera or 0:X}")
    raw = rd(visual + VE_DIMS, 16) if visual else None
    print("VisualEngine+0xB10:", struct.unpack("<4f", raw) if raw else None)
    raw = rd(camera + CAM_VP_DIMS, 8) if camera else None
    print("Camera+0x2C4     :", struct.unpack("<2f", raw) if raw else None)
    raw = rd(camera + CAM_VP_PAIR, 4) if camera else None
    if raw:
        word = struct.unpack("<I", raw)[0]
        print(f"Camera+0x284     : {word & 0xFFFF}, {(word >> 16) & 0xFFFF}")
    else:
        print("Camera+0x284     : unreadable")


if __name__ == "__main__":
    main()
