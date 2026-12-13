"""Find a 4/8-byte constant inside another process (offset table hunt). Read-only."""
import ctypes
import ctypes.wintypes as wt
import struct
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]


class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", wt.DWORD), ("a1", wt.DWORD),
                ("RegionSize", ctypes.c_size_t), ("State", wt.DWORD),
                ("Protect", wt.DWORD), ("Type", wt.DWORD), ("a2", wt.DWORD)]


def main():
    pid = int(sys.argv[1], 0)
    values = [int(v, 0) for v in sys.argv[2:]]
    h = k32.OpenProcess(0x410, False, pid)
    if not h:
        print("OpenProcess failed", ctypes.get_last_error())
        return 1

    def rd(a, n):
        buf = ctypes.create_string_buffer(n)
        got = ctypes.c_size_t()
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(a), buf, n, ctypes.byref(got)):
            return None
        return buf.raw[:got.value]

    mbi = MBI()
    addr = 0
    hits = []
    while addr < 0x7FFFFFFF0000:
        if not k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
            break
        base = mbi.BaseAddress or 0
        size = mbi.RegionSize or 0
        if size == 0:
            break
        if mbi.State == 0x1000 and (mbi.Protect & 0xFE) and not (mbi.Protect & 0x100):
            data = rd(base, size)
            if data:
                for value in values:
                    for pattern, width in ((struct.pack("<I", value & 0xFFFFFFFF), 4),
                                           (struct.pack("<Q", value), 8)):
                        start = 0
                        while True:
                            i = data.find(pattern, start)
                            if i < 0:
                                break
                            hits.append((base + i, width, value))
                            start = i + 1
        addr = base + size
        if addr <= base:
            break

    print(f"hits: {len(hits)}")
    for address, width, value in hits:
        print(f"0x{address:X} {'dword' if width == 4 else 'qword'} 0x{value:X}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
