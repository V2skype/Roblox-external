"""Find the camera's packed int16 viewport field without touching the mouse.

Published externals restore `Camera + Viewport` to `(dims.x, dims.y)` when nothing
is spoofed, so the field reads as two int16s equal to the viewport size while the
game is idle. This dumps the camera object and prints every slot whose int16 pair
(or float pair) is a plausible viewport size, which works with no input and no
focus on the client.

    python tools/viewport_static.py <camera_address> [block_bytes]
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
import sys

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]


def pid_of(name="RobloxPlayerBeta.exe"):
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def signed16(v):
    return v - 0x10000 if v & 0x8000 else v


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    camera = int(sys.argv[1], 0)
    size = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x1000

    pid = pid_of()
    if not pid:
        print("player not running")
        return 1
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print("OpenProcess failed")
        return 1
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(camera), buf, size, ctypes.byref(got)):
        print("read failed")
        return 1
    block = buf.raw
    print(f"camera 0x{camera:X} read 0x{got.value:X} bytes")

    print("\nint16 pairs that look like a viewport size (x 1200..2600, y 700..1500):")
    for off in range(0, size - 3, 4):
        word = struct.unpack_from("<I", block, off)[0]
        x = signed16(word & 0xFFFF)
        y = signed16((word >> 16) & 0xFFFF)
        if 1200 <= x <= 2600 and 700 <= y <= 1500:
            print(f"  +0x{off:03X} word 0x{word:08X} -> {x}, {y}")

    print("\nfloat pairs that look like a viewport size:")
    for off in range(0, size - 7, 4):
        fx, fy = struct.unpack_from("<ff", block, off)
        if 1200 <= fx <= 2600 and 700 <= fy <= 1500:
            print(f"  +0x{off:03X} -> {fx:.1f}, {fy:.1f}")

    print("\nword at the dumped 0x2AC:", hex(struct.unpack_from("<I", block, 0x2AC)[0])
          if size > 0x2B0 else "n/a")
    return 0


if __name__ == "__main__":
    sys.exit(main())
