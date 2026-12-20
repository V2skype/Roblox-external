"""Incrementally decrypt-collect a protected module image from a running process.

The target is packed: the on-disk file carries no raw data for its main sections, and
the protector decrypts pages lazily while the program runs. A page that has never been
executed cannot be decrypted by reading it - there is no key to be found by scanning.
What *can* be done is collect: every page the target touches becomes plaintext, so
repeated dumps accumulate plaintext coverage instead of overwriting it.

This tool keeps a persistent image file (`image.bin`, sized SizeOfImage, addressed by
RVA) and on every run replaces only those pages whose live content scores better than
what was stored. Keeping the run window open while the target is used therefore grows
coverage monotonically.

Read-only against the target: QUERY_INFORMATION | VM_READ.

    python tools/dump_matcha.py <pid> <module.exe> <out_dir> [--report]

Writes into <out_dir>:
    image.bin              mapped image by RVA, best-known content per page
    <module>.rebuilt.exe   headers from disk + image.bin section contents
    pages.txt              per-page entropy and state (code / data / ciphertext)
    encrypted_pages.txt    image addresses still looking like ciphertext

Entropy thresholds are the only heuristic here: below CIPHER_MAX a page is treated as
plaintext (code pages land around 5.5-6.5, structured data 6.5-7.1). A data page can
be high-entropy without being encrypted, so "ciphertext" means "not recovered yet".
"""
import ctypes
import ctypes.wintypes as w
import math
import os
import struct
import sys
from collections import Counter

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010
PAGE = 0x1000
CHUNK = 0x10000
CIPHER_MAX = 7.20      # above this the page is treated as not yet decrypted
CODE_SPAN_MIN = 0x200  # valid leading x86 bytes that make a high-entropy page count as code
UPGRADE_MARGIN = 0.15  # entropy drop needed before an already stored page is replaced


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", w.DWORD), ("th32ModuleID", w.DWORD), ("th32ProcessID", w.DWORD),
        ("GlblcntUsage", w.DWORD), ("ProccntUsage", w.DWORD),
        ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", w.DWORD),
        ("hModule", w.HMODULE), ("szModule", w.CHAR * 256), ("szExePath", w.CHAR * 260),
    ]


def find_module(pid, name):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    if snap == w.HANDLE(-1).value:
        raise OSError(f"CreateToolhelp32Snapshot failed: {ctypes.get_last_error()}")
    me = MODULEENTRY32()
    me.dwSize = ctypes.sizeof(MODULEENTRY32)
    try:
        ok = k32.Module32First(w.HANDLE(snap), ctypes.byref(me))
        while ok:
            if me.szModule.decode(errors="replace").lower() == name.lower():
                return me.modBaseAddr or 0, me.modBaseSize, me.szExePath.decode(errors="replace")
            ok = k32.Module32Next(w.HANDLE(snap), ctypes.byref(me))
    finally:
        k32.CloseHandle(w.HANDLE(snap))
    raise SystemExit(f"module {name} not found in pid {pid}")


class Reader:
    def __init__(self, pid):
        self.h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not self.h:
            raise SystemExit(f"OpenProcess failed: {ctypes.get_last_error()}")

    def read(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = k32.ReadProcessMemory(w.HANDLE(self.h), ctypes.c_void_p(addr), buf, size,
                                   ctypes.byref(got))
        return buf.raw[:got.value] if ok else b""

    def close(self):
        k32.CloseHandle(w.HANDLE(self.h))


def entropy(buf):
    if not buf:
        return 0.0
    c = Counter(buf)
    n = len(buf)
    return -sum((v / n) * math.log2(v / n) for v in c.values())


try:
    import capstone
except ImportError:  # optional: page state then falls back to entropy alone
    capstone = None

_CS = {}


def code_span(buf, va):
    """Leading bytes of the page that decode as x86-64 before the first invalid byte.

    Code followed by jump tables or float pools has entropy above CIPHER_MAX while being
    plaintext: 0x140105000 holds readable instructions and still measures 7.83. A page still
    under the protector decodes 0-273 bytes and stops, so the span separates the two cases.
    Returns None when capstone is unavailable.
    """
    if capstone is None or not buf:
        return None
    cs = _CS.get("cs")
    if cs is None:
        cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        _CS["cs"] = cs
    span = 0
    for ins in cs.disasm(buf, va):
        span += ins.size
        if span >= PAGE:
            break
    return span


def is_cipher(buf, va, e):
    if e <= CIPHER_MAX:
        return False
    span = code_span(buf, va)
    return not (span is not None and span >= CODE_SPAN_MIN)


def align(v, a):
    return (v + a - 1) // a * a


def parse_pe(pe):
    e_lfanew = struct.unpack_from("<I", pe, 0x3C)[0]
    if pe[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise SystemExit("not a PE file")
    nsec = struct.unpack_from("<H", pe, e_lfanew + 6)[0]
    optsz = struct.unpack_from("<H", pe, e_lfanew + 20)[0]
    opt = e_lfanew + 24
    size_headers = struct.unpack_from("<I", pe, opt + 60)[0]
    size_image = struct.unpack_from("<I", pe, opt + 56)[0]
    file_align = struct.unpack_from("<I", pe, opt + 36)[0] or 0x200
    sec = opt + optsz
    sections = []
    for i in range(nsec):
        o = sec + i * 40
        name = pe[o:o + 8].rstrip(b"\0").decode(errors="replace")
        vsz, va = struct.unpack_from("<II", pe, o + 8)
        sections.append({"hdr": o, "name": name, "vsz": vsz, "va": va})
    return size_headers, size_image, file_align, sections


def load_image(path, size):
    if os.path.exists(path) and os.path.getsize(path) == size:
        with open(path, "rb") as fh:
            return bytearray(fh.read()), False
    return bytearray(size), True


def main(argv):
    if len(argv) < 4:
        raise SystemExit(__doc__)
    pid = int(argv[1])
    mod_name = argv[2]
    out_dir = argv[3]
    report = "--report" in argv

    base, live_size, path = find_module(pid, mod_name)
    print(f"module {mod_name} pid={pid} base={base:#x} size={live_size:#x}")
    try:
        disk = open(path, "rb").read()
    except OSError as exc:
        raise SystemExit(f"cannot read {path}: {exc}")

    size_headers, size_image, file_align, sections = parse_pe(disk)
    if size_image > live_size:
        size_image = live_size
    print(f"image {size_image:#x} headers {size_headers:#x} align {file_align:#x}")

    os.makedirs(out_dir, exist_ok=True)
    img_path = os.path.join(out_dir, "image.bin")
    image, fresh = load_image(img_path, size_image)
    print(f"image.bin {'created' if fresh else 'loaded'} ({size_image:#x} bytes)")

    rd = Reader(pid)
    upgraded = 0
    seen = 0
    per_section = {}

    for s in sections:
        if s["vsz"] == 0 or s["va"] >= size_image:
            continue
        span_end = min(s["va"] + s["vsz"], size_image)
        stats = {"pages": 0, "cipher": 0, "upgraded": 0}
        off = s["va"]
        while off < span_end:
            step = min(CHUNK, span_end - off)
            live = rd.read(base + off, step)
            if not live:
                off += step
                continue
            for p in range(0, len(live) - PAGE + 1, PAGE):
                page_off = off + p
                new = live[p:p + PAGE]
                old = bytes(image[page_off:page_off + PAGE])
                e_new = entropy(new)
                e_old = entropy(old) if any(old) else 99.0
                stats["pages"] += 1
                seen += 1
                # A page that turns from cipher to code keeps a similar entropy, so the
                # margin alone would drop the very transition the dump exists to catch.
                cipher_new = is_cipher(new, base + page_off, e_new)
                cipher_old = True if not any(old) else is_cipher(old, base + page_off, e_old)
                if (cipher_old and not cipher_new) or e_new + UPGRADE_MARGIN < e_old:
                    image[page_off:page_off + PAGE] = new
                    if any(old):
                        upgraded += 1
                        stats["upgraded"] += 1
                if cipher_new:
                    stats["cipher"] += 1
            off += step
        per_section[s["name"]] = stats

    rd.close()

    with open(img_path, "wb") as fh:
        fh.write(image)
    print(f"stored {img_path}; pages upgraded this run: {upgraded}, pages seen: {seen}")

    # Rebuild a loadable PE: disk headers, section bodies from the accumulated image.
    out = bytearray(disk[:size_headers])
    cursor = align(len(out), file_align)
    out.extend(b"\0" * (cursor - len(out)))
    for s in sections:
        if s["vsz"] == 0 or s["va"] >= size_image:
            continue
        body = bytes(image[s["va"]:min(s["va"] + s["vsz"], size_image)])
        cursor = align(len(out), file_align)
        out.extend(b"\0" * (cursor - len(out)))
        struct.pack_into("<II", out, s["hdr"] + 16, len(body), cursor)
        out.extend(body)
    rebuilt = os.path.join(out_dir, os.path.basename(mod_name) + ".rebuilt.exe")
    with open(rebuilt, "wb") as fh:
        fh.write(out)
    print(f"wrote {rebuilt} ({len(out):#x} bytes, load at {base:#x})")

    pages_path = os.path.join(out_dir, "encrypted_pages.txt")
    plain_total = cipher_total = 0
    with open(pages_path, "w", encoding="utf-8") as fh:
        fh.write(f"# image pages still treated as ciphertext (entropy > {CIPHER_MAX} and fewer "
                 f"than {CODE_SPAN_MIN:#x} bytes of valid code); module base {base:#x}\n")
        for s in sections:
            if s["vsz"] == 0:
                continue
            end = min(s["va"] + s["vsz"], size_image)
            for page_off in range(s["va"], end, PAGE):
                page = bytes(image[page_off:page_off + PAGE])
                if not page:
                    continue
                e = entropy(page)
                if is_cipher(page, base + page_off, e):
                    fh.write(f"{base + page_off:#x} {e:.3f} {s['name']}\n")
                    cipher_total += 1
                else:
                    plain_total += 1

    print("section coverage (plaintext / total pages):")
    for name, st in per_section.items():
        plain = st["pages"] - st["cipher"]
        pct = (100.0 * plain / st["pages"]) if st["pages"] else 0.0
        print(f"  {name:8} {plain:6d}/{st['pages']:6d}  {pct:5.1f}%  (+{st['upgraded']} this run)")
    if plain_total + cipher_total:
        pct = 100.0 * plain_total / (plain_total + cipher_total)
        print(f"overall plaintext {plain_total}/{plain_total + cipher_total} ({pct:.1f}%)")
    print(f"ciphertext page list -> {pages_path}")

    if report:
        rep = os.path.join(out_dir, "pages.txt")
        with open(rep, "w", encoding="utf-8") as fh:
            fh.write("# rva entropy section\n")
            for s in sections:
                end = min(s["va"] + s["vsz"], size_image)
                for page_off in range(s["va"], end, PAGE):
                    page = bytes(image[page_off:page_off + PAGE])
                    if page:
                        fh.write(f"{page_off:#010x} {entropy(page):.3f} {s['name']}\n")
        print(f"per-page report -> {rep}")


if __name__ == "__main__":
    main(sys.argv)
