"""Extract Luau/Lua source blocks from a running process's memory.

Matcha drives its features from Luau scripts, so once the executor has loaded them the
sources sit in its heap as plain text - no decryption needed. This scans the readable
memory of the target and writes every long printable run that reads like Luau to its
own file.

Read-only: QUERY_INFORMATION | VM_READ, nothing written to the target, nothing injected.

    python tools/scan_luau.py <pid> <out_dir> [--grep freecam] [--min-run 1024]

Writes <out_dir>/block_<address>.lua and appends to <out_dir>/index.txt. Blocks are
deduplicated by content across runs, so re-running after the target loaded more scripts
only adds what is new.
"""
import ctypes
import ctypes.wintypes as w
import hashlib
import os
import re
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

MEM_COMMIT = 0x1000
MEM_PRIVATE = 0x20000
MEM_IMAGE = 0x1000000
PAGE_NOACCESS = 0x01
PAGE_GUARD = 0x100
READABLE = (0x02, 0x04, 0x08, 0x20, 0x40, 0x80)

# A run of bytes that can be text: printable ASCII, newlines, tabs, and UTF-8 bytes.
RUN_RE = re.compile(rb"[\x09\x0a\x0d\x20-\x7e\x80-\xff]{%d,}")
LUA_TOKENS = (b"local ", b"function", b" end", b"then", b"return", b"--", b' :', b" = ")

CHUNK = 4 << 20
OVERLAP = 1 << 16  # let runs longer than a chunk continue


class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", w.DWORD), ("RegionSize", ctypes.c_size_t),
                ("State", w.DWORD), ("Protect", w.DWORD), ("Type", w.DWORD)]


class Reader:
    def __init__(self, pid):
        self.k = k32
        self.h = self.k.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not self.h:
            raise SystemExit(f"OpenProcess failed: {ctypes.get_last_error()}")

    def read(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = self.k.ReadProcessMemory(w.HANDLE(self.h), ctypes.c_void_p(addr), buf, size,
                                      ctypes.byref(got))
        return buf.raw[:got.value] if ok else b""

    def close(self):
        self.k.CloseHandle(w.HANDLE(self.h))

    def regions(self):
        addr = 0
        while addr < 0x7FFFFFFF0000:
            m = MBI()
            if not self.k.VirtualQueryEx(w.HANDLE(self.h), ctypes.c_void_p(addr),
                                         ctypes.byref(m), ctypes.sizeof(m)):
                break
            base = m.BaseAddress or 0
            if (m.State == MEM_COMMIT and m.Type in (MEM_PRIVATE, MEM_IMAGE)
                    and (m.Protect & 0xFF) in READABLE
                    and not (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))):
                yield base, m.RegionSize
            addr = base + m.RegionSize


def ascii_ratio(buf):
    if not buf:
        return 0.0
    good = sum(1 for b in buf if 0x20 <= b < 0x7F or b in (0x09, 0x0A, 0x0D) or b >= 0x80)
    return good / len(buf)


def looks_like_luau(buf):
    hits = sum(1 for t in LUA_TOKENS if t in buf)
    return hits >= 2 and ascii_ratio(buf) >= 0.90


def load_known(index_path):
    known = set()
    if os.path.exists(index_path):
        for line in open(index_path, encoding="utf-8", errors="replace"):
            parts = line[1:].split(" ") if line.startswith("#") else []
            if len(parts) > 2:
                known.add(parts[2])
    return known


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    pid = int(argv[1])
    out_dir = argv[2]
    grep = None
    min_run = 1024
    for i, a in enumerate(argv):
        if a == "--grep" and i + 1 < len(argv):
            grep = argv[i + 1].lower().encode()
        if a == "--min-run" and i + 1 < len(argv):
            min_run = int(argv[i + 1])

    os.makedirs(out_dir, exist_ok=True)
    index_path = os.path.join(out_dir, "index.txt")
    known = load_known(index_path)

    rdr = Reader(pid)
    scanned = runs = written = 0
    lines = []
    run_re = re.compile(rb"[\x09\x0a\x0d\x20-\x7e\x80-\xff]{%d,}" % min_run)

    for base, size in list(rdr.regions()):
        off = 0
        while off < size:
            step = min(CHUNK + OVERLAP, size - off)
            buf = rdr.read(base + off, step)
            if not buf:
                off += CHUNK
                continue
            scanned += len(buf)
            for m in run_re.finditer(buf):
                runs += 1
                start, end = m.start(), m.end()
                block = buf[start:end]
                # a run that touches the chunk end probably continues; re-read once
                if end >= len(buf) - 2 and step == CHUNK + OVERLAP:
                    more = rdr.read(base + off + end, OVERLAP)
                    if more:
                        ext = run_re.match(more)
                        if ext:
                            block = block + ext.group(0)
                if not looks_like_luau(block):
                    continue
                if grep and grep not in block.lower():
                    continue
                digest = hashlib.sha1(block).hexdigest()
                if digest in known:
                    continue
                known.add(digest)
                addr = base + off + start
                with open(os.path.join(out_dir, f"block_{addr:#x}.lua"), "wb") as fh:
                    fh.write(block)
                first = next((ln for ln in block.split(b"\n") if ln.strip()), b"")
                lines.append(f"#{addr:#x} {digest} {len(block)} "
                             f"{first[:90].decode(errors='replace')}")
                written += 1
            off += CHUNK

    with open(index_path, "a", encoding="utf-8") as fh:
        for line in lines:
            fh.write(line + "\n")
    rdr.close()
    print(f"scanned {scanned / (1 << 20):.0f} MB, {runs} printable runs, "
          f"{written} new block(s), {len(known)} known -> {out_dir}")


if __name__ == "__main__":
    main(sys.argv)
