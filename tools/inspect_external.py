"""Inspect a running external: image, sections, protection, imports, window, handles.

Read-only. Nothing is written into the inspected process and nothing is patched.

    python tools/inspect_external.py <pid> [target_pid]
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_VM_READ = 0x0010
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010
LIST_MODULES_ALL = 0x03

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
        ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
        ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
        ("hModule", wt.HMODULE), ("szModule", wt.WCHAR * 256), ("szExePath", wt.WCHAR * 260),
    ]


def image_path(pid):
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return ""
    buf = ctypes.create_unicode_buffer(1024)
    size = wt.DWORD(1024)
    ok = k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size))
    k32.CloseHandle(h)
    return buf.value if ok else ""


def modules(pid):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    out = []
    if snap == -1:
        return out
    e = MODULEENTRY32W()
    e.dwSize = ctypes.sizeof(MODULEENTRY32W)
    ok = k32.Module32FirstW(snap, ctypes.byref(e))
    while ok:
        out.append((e.modBaseAddr or 0, e.modBaseSize, e.szModule, e.szExePath))
        ok = k32.Module32NextW(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


def read(handle, address, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if not k32.ReadProcessMemory(handle, ctypes.c_void_p(address), buf, size, ctypes.byref(got)):
        return None
    return buf.raw[:got.value]


def pe_sections(handle, base):
    dos = read(handle, base, 0x40)
    if not dos or dos[:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", dos, 0x3C)[0]
    nt = read(handle, base + e_lfanew, 0x108)
    if not nt or nt[:4] != b"PE\0\0":
        return None
    machine, count = struct.unpack_from("<HH", nt, 4)
    opt_size = struct.unpack_from("<H", nt, 20)[0]
    image_base = struct.unpack_from("<Q", nt, 24 + 24)[0]
    entry = struct.unpack_from("<I", nt, 24 + 16)[0]
    sec_off = 24 + opt_size
    secs = []
    raw = read(handle, base + sec_off, 40 * count)
    for i in range(count):
        name, vsize, vaddr, rsize, raddr, _, _, _, _, chars = struct.unpack_from(
            "<8sIIIIIIHHI", raw, i * 40)
        secs.append(dict(name=name.rstrip(b"\0").decode("latin1"), vsize=vsize,
                         vaddr=vaddr, rsize=rsize, raddr=raddr, chars=chars))
    return dict(machine=machine, count=count, base=image_base, entry=entry, secs=secs)


def imports(handle, base):
    dos = read(handle, base, 0x40)
    e_lfanew = struct.unpack_from("<I", dos, 0x3C)[0]
    nt = read(handle, base + e_lfanew, 0x108)
    opt_size = struct.unpack_from("<H", nt, 20)[0]
    opt = nt[24:24 + opt_size]
    magic = struct.unpack_from("<H", opt, 0)[0]
    dd = 112 if magic == 0x20B else 96
    imp_rva, imp_size = struct.unpack_from("<II", opt, dd)
    if not imp_rva:
        return []
    names = []
    off = 0
    while True:
        desc = read(handle, base + imp_rva + off, 20)
        if not desc or desc == b"\0" * 20:
            break
        name_rva = struct.unpack_from("<I", desc, 12)[0]
        if not name_rva:
            break
        raw = read(handle, base + name_rva, 128)
        names.append(raw.split(b"\0")[0].decode("latin1") if raw else "?")
        off += 20
    return names


def scan_strings(handle, base, secs, needles, limit=48):
    hits = []
    for s in secs:
        if s["vaddr"] == 0 or s["vsize"] == 0:
            continue
        size = min(s["vsize"], 4 << 20)
        data = read(handle, base + s["vaddr"], size)
        if not data:
            continue
        low = data.lower()
        for n in needles:
            pos = 0
            while True:
                i = low.find(n.lower(), pos)
                if i < 0:
                    break
                ctx = data[max(0, i - 24):i + len(n) + 24]
                printable = bytes(c for c in ctx if 32 <= c < 127).decode("latin1")
                hits.append((s["name"], base + s["vaddr"] + i, n.decode(), printable))
                pos = i + 1
                if len(hits) >= limit:
                    return hits
    return hits


def windows_of(pid):
    out = []
    ENUM = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value != pid:
            return True
        n = user32.GetWindowTextLengthW(hwnd)
        t = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(hwnd, t, n + 1)
        c = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, c, 256)
        r = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(r))
        style = user32.GetWindowLongW(hwnd, -16)
        out.append((hwnd, c.value, t.value, bool(user32.IsWindowVisible(hwnd)),
                    (r.left, r.top, r.right, r.bottom), style))
        return True

    user32.EnumWindows(ENUM(cb), 0)
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    pid = int(sys.argv[1])
    target = int(sys.argv[2]) if len(sys.argv) > 2 else 0

    print(f"pid {pid}  {image_path(pid)}")
    mods = modules(pid)
    if not mods:
        print("  cannot enumerate modules (access denied?)")
    for base, size, name, path in mods[:20]:
        print(f"  module 0x{base:012X} +0x{size:08X}  {name}")
    if len(mods) > 20:
        print(f"  ... {len(mods) - 20} more modules")

    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print(f"  OpenProcess(VM_READ) failed: {ctypes.get_last_error()}")
        return 1
    base = mods[0][0] if mods else 0
    pe = pe_sections(h, base)
    if pe:
        print(f"\nheaders: machine 0x{pe['machine']:04X} sections {pe['count']} "
              f"imagebase 0x{pe['base']:X} entry 0x{pe['entry']:X}")
        for s in pe["secs"]:
            print(f"  {s['name']:<9} vaddr 0x{s['vaddr']:08X} vsize 0x{s['vsize']:08X} "
                  f"raw 0x{s['rsize']:08X} chars 0x{s['chars']:08X}")
    imps = imports(h, base)
    print(f"\nimports ({len(imps)}): {', '.join(imps[:40])}")
    needles = [b"MouseService", b"Viewport", b"InputObject", b"MousePosition",
               b"Camera", b"MagicBullet", b"silent", b"Silent", b"Redirection",
               b"Experimental", b"Legacy", b"VMProtect", b"matcha", b"Matcha"]
    hits = scan_strings(h, base, pe["secs"] if pe else [], needles)
    print(f"\nkeyword hits in image ({len(hits)}):")
    for sec, addr, needle, ctx in hits[:40]:
        print(f"  {sec:<9} 0x{addr:X} {needle:<14} {ctx!r}")

    print("\nwindows:")
    for hwnd, cls, title, vis, rect, style in windows_of(pid):
        print(f"  0x{hwnd:X} vis={int(vis)} style=0x{style & 0xFFFFFFFF:08X} {cls!r} {title!r} {rect}")

    if target:
        th = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, target)
        print(f"\ntarget {target} {image_path(target)}: "
              f"{'readable' if th else 'not openable (' + str(ctypes.get_last_error()) + ')'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
