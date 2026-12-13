"""Dump readable strings from a live process and filter them by keyword.

An export that packs its strings still has to hold the plaintext somewhere once
it runs, so a keyword scan of the live heap recovers the field names it uses.
Read-only.

    python tools/scan_strings.py <pid> [keyword ...]
"""
import ctypes
import ctypes.wintypes as wt
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MEM_COMMIT = 0x1000
READABLE = 0x02 | 0x04 | 0x08 | 0x20 | 0x40 | 0x80
PAGE_GUARD = 0x100

DEFAULT_KEYWORDS = [
    "silent", "magic", "legacy", "experimental", "redirect", "aim", "fov",
    "MousePosition", "Camera", "CFrame", "rotation", "viewport", "raycast",
    "Humanoid", "Head", "target", "hitbox", "smooth", "resolver", "prediction",
]


class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", wt.DWORD), ("__alignment1", wt.DWORD),
                ("RegionSize", ctypes.c_size_t), ("State", wt.DWORD),
                ("Protect", wt.DWORD), ("Type", wt.DWORD), ("__alignment2", wt.DWORD)]


def regions(handle):
    address = 0
    limit = 0x7FFFFFFF0000
    mbi = MEMORY_BASIC_INFORMATION()
    while address < limit:
        if not k32.VirtualQueryEx(handle, ctypes.c_void_p(address), ctypes.byref(mbi),
                                  ctypes.sizeof(mbi)):
            break
        base = mbi.BaseAddress or 0
        size = mbi.RegionSize or 0
        if size == 0:
            break
        if (mbi.State == MEM_COMMIT and (mbi.Protect & READABLE)
                and not (mbi.Protect & PAGE_GUARD)):
            yield base, size
        address = base + size
        if address <= base:
            break


def read(handle, address, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(handle, ctypes.c_void_p(address), buf, size,
                                 ctypes.byref(got)):
        return None
    return buf.raw[:got.value]


def strings_from(chunk, minlen=5):
    out = []
    cur = []
    start = 0
    for i, b in enumerate(chunk):
        if 32 <= b < 127:
            if not cur:
                start = i
            cur.append(chr(b))
        else:
            if len(cur) >= minlen:
                out.append((start, "".join(cur)))
            cur = []
    if len(cur) >= minlen:
        out.append((start, "".join(cur)))
    return out


def utf16_from(chunk, minlen=5):
    out = []
    cur = []
    start = 0
    for i in range(0, len(chunk) - 1, 2):
        lo, hi = chunk[i], chunk[i + 1]
        if hi == 0 and 32 <= lo < 127:
            if not cur:
                start = i
            cur.append(chr(lo))
        else:
            if len(cur) >= minlen:
                out.append((start, "".join(cur)))
            cur = []
    if len(cur) >= minlen:
        out.append((start, "".join(cur)))
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    pid = int(sys.argv[1])
    words = [w.lower() for w in sys.argv[2:]] or [w.lower() for w in DEFAULT_KEYWORDS]
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print(f"OpenProcess {pid} failed {ctypes.get_last_error()}")
        return 1

    seen = set()
    hits = 0
    total = 0
    for base, size in regions(h):
        chunk = read(h, base, size)
        if not chunk:
            continue
        total += size
        for kind, found in ((1, strings_from(chunk)), (2, utf16_from(chunk))):
            for off, text in found:
                low = text.lower()
                if not any(w in low for w in words):
                    continue
                key = text[:80]
                if key in seen:
                    continue
                seen.add(key)
                hits += 1
                tag = "A" if kind == 1 else "W"
                print(f"0x{base + off:012X} [{tag}] {text[:160]}")
    print(f"# scanned {total / (1 << 20):.0f} MB, {hits} unique matches")
    k32.CloseHandle(h)
    return 0


if __name__ == "__main__":
    sys.exit(main())
