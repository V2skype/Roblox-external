"""Look for the camera's viewport point: a packed int16 pair (or float pair) that tracks
the cursor. Method 3 writes that field; this decides whether such a field exists on the
running build and at which offset.

    python tools/viewport_scan.py <camera_address> <mouse_service_address>
"""
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
import sys

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008
INPUT_OFFSET = 0xE8
INPUT_OFFSET2 = 0xF8
MOUSE_POSITION = 0xBC

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]


def pid_of(name="RobloxPlayerBeta.exe"):
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.lower().startswith(f'"{name.lower()}"'):
            return int(line.split('","')[1])
    return 0


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    camera = int(sys.argv[1], 0)
    service = int(sys.argv[2], 0)
    pid = pid_of()
    if not pid:
        print("player not running")
        return 1
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                        PROCESS_VM_OPERATION, False, pid)
    if not h:
        print("OpenProcess failed")
        return 1
    read = lambda a, n: (lambda b, g: b.raw if k32.ReadProcessMemory(
        h, ctypes.c_void_p(a), b, n, ctypes.byref(g)) and g.value == n else None)(
        ctypes.create_string_buffer(n), ctypes.c_size_t())

    raw = read(service + INPUT_OFFSET, 8)
    inp = struct.unpack("<Q", raw)[0] if raw else 0
    if not inp:
        raw = read(service + INPUT_OFFSET2, 8)
        inp = struct.unpack("<Q", raw)[0] if raw else 0
    raw = read(inp + MOUSE_POSITION, 8)
    if not raw:
        print("mouse position unreadable")
        return 1
    mx, my = struct.unpack("<ff", raw)
    print(f"cursor field {mx:.1f},{my:.1f}  input 0x{inp:X}  camera 0x{camera:X}")

    block = read(camera, 0x500)
    if not block:
        print("camera unreadable")
        return 1

    print("\npacked int16 pairs (x low, y high) within 3 px of the cursor:")
    hits = 0
    for off in range(0, 0x400 - 4, 4):
        word = struct.unpack_from("<I", block, off)[0]
        px = word & 0xFFFF
        py = (word >> 16) & 0xFFFF
        if abs(px - mx) <= 3 and abs(py - my) <= 3:
            print(f"  +0x{off:03X} word 0x{word:08X} -> {px},{py}")
            hits += 1
    print("\nfloat Vector2 pairs within 3 px of the cursor:")
    for off in range(0, 0x400 - 8, 4):
        fx, fy = struct.unpack_from("<ff", block, off)
        if abs(fx - mx) <= 3 and abs(fy - my) <= 3:
            print(f"  +0x{off:03X} float -> {fx:.1f},{fy:.1f}")
            hits += 1
    if not hits:
        print("  none: this build stores no cursor copy in the camera block")

    print("\nviewport-sized float4 at the dumped 0x284:")
    print("  ", struct.unpack_from("<ffff", block, 0x284))
    print("packed word at 0x2AC:", hex(struct.unpack_from("<I", block, 0x2AC)[0]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
