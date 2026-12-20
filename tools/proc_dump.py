#!/usr/bin/env python3
"""Snapshot a running process (read-only) and extract strings from the snapshot.

Built for externals that run elevated and decrypt their strings/luau scripts at
runtime: the on-disk image only shows the ciphertext, the live image shows the
plaintext. Needs PROCESS_VM_READ, i.e. an elevated shell for an elevated target.

    python tools/proc_dump.py <pid> --out matrix_live2/proc
    python tools/proc_dump.py <pid> --out matrix_live2/proc --grep SetSilent
    python tools/proc_dump.py <pid> --out matrix_live2/proc --only private

Output (inside --out):
    dump.bin     flat concatenation of every readable region
    map.txt      "offset size base protect type" per region, in dump order
    regions.txt  human readable region table (also includes skipped regions)
    strings.txt  ascii strings (>= --min-len) as "<base> <off> <text>"
    strings16.txt same for UTF-16LE

Every line in map.txt maps a dump offset back to a VA, so an address found in
strings.txt can be relocated with tools/xref_scan.py on the mapped image.
"""

from __future__ import annotations

import argparse
import ctypes as C
import ctypes.wintypes as wt
import sys
from pathlib import Path

k32 = C.WinDLL("kernel32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
MEM_COMMIT = 0x1000
PAGE_NOACCESS = 0x01
PAGE_GUARD = 0x100
MEM_IMAGE, MEM_MAPPED, MEM_PRIVATE = 0x1000000, 0x40000, 0x20000
TYPE_NAME = {MEM_IMAGE: "image", MEM_MAPPED: "mapped", MEM_PRIVATE: "private", 0: "free"}


class MEMORY_BASIC_INFORMATION64(C.Structure):
    _fields_ = [
        ("BaseAddress", C.c_ulonglong),
        ("AllocationBase", C.c_ulonglong),
        ("AllocationProtect", wt.DWORD),
        ("__alignment1", wt.DWORD),
        ("RegionSize", C.c_ulonglong),
        ("State", wt.DWORD),
        ("Protect", wt.DWORD),
        ("Type", wt.DWORD),
        ("__alignment2", wt.DWORD),
    ]


k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.VirtualQueryEx.argtypes = [wt.HANDLE, C.c_void_p,
                               C.POINTER(MEMORY_BASIC_INFORMATION64), C.c_size_t]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, C.c_void_p, C.c_void_p,
                                  C.c_size_t, C.POINTER(C.c_size_t)]


def iter_regions(handle):
    """Yield committed, readable MEMORY_BASIC_INFORMATION64 regions."""
    addr = 0
    mbi = MEMORY_BASIC_INFORMATION64()
    while True:
        got = k32.VirtualQueryEx(handle, C.c_void_p(addr), C.byref(mbi), C.sizeof(mbi))
        if not got:
            return
        if mbi.State == MEM_COMMIT and not (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)):
            yield mbi
        nxt = mbi.BaseAddress + mbi.RegionSize
        if nxt <= addr:  # never loop on a bogus size
            return
        addr = nxt


def read_region(handle, base, size):
    buf = C.create_string_buffer(size)
    got = C.c_size_t(0)
    if not k32.ReadProcessMemory(handle, C.c_void_p(base), buf, size, C.byref(got)):
        return None
    return buf.raw[: got.value]


def printable_ascii(blob, min_len):
    out = []
    start = None
    for i, b in enumerate(blob):
        ok = 0x20 <= b < 0x7F
        if ok and start is None:
            start = i
        elif not ok and start is not None:
            if i - start >= min_len:
                out.append((start, blob[start:i].decode("latin1")))
            start = None
    if start is not None and len(blob) - start >= min_len:
        out.append((start, blob[start:].decode("latin1")))
    return out


def printable_utf16(blob, min_len):
    out = []
    i = 0
    n = len(blob)
    while i + 1 < n:
        start = i
        chars = []
        while i + 1 < n and 0x20 <= blob[i] < 0x7F and blob[i + 1] == 0:
            chars.append(chr(blob[i]))
            i += 2
        if len(chars) >= min_len:
            out.append((start, "".join(chars)))
        i = max(i + 2, start + 2)
    return out


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pid", type=int)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--only", choices=["all", "private", "image", "mapped"], default="all")
    ap.add_argument("--min-len", type=int, default=6)
    ap.add_argument("--grep", default=None, help="only print string hits containing this text")
    ap.add_argument("--max-region", type=int, default=0x4000000,
                    help="skip regions larger than this (default 64 MB)")
    args = ap.parse_args(argv[1:])

    handle = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid)
    if not handle:
        err = C.get_last_error()
        raise SystemExit(f"OpenProcess({args.pid}) failed: {err}"
                         f"{' (access denied - run elevated)' if err == 5 else ''}")

    args.out.mkdir(parents=True, exist_ok=True)
    want = None if args.only == "all" else args.only

    dump = open(args.out / "dump.bin", "wb")
    fmap = open(args.out / "map.txt", "w", encoding="utf-8")
    freg = open(args.out / "regions.txt", "w", encoding="utf-8")
    fstr = open(args.out / "strings.txt", "w", encoding="utf-8", errors="replace")
    fstr16 = open(args.out / "strings16.txt", "w", encoding="utf-8", errors="replace")

    total = 0
    kept = 0
    hits = 0
    for mbi in iter_regions(handle):
        base, size = mbi.BaseAddress, mbi.RegionSize
        kind = TYPE_NAME.get(mbi.Type, hex(mbi.Type))
        line = f"{base:#018x} {size:#010x} prot={mbi.Protect:#06x} type={kind}"
        if want and kind != want:
            freg.write(f"SKIP  {line}\n")
            continue
        if size > args.max_region:
            freg.write(f"BIG   {line}\n")
            continue
        blob = read_region(handle, base, size)
        if blob is None:
            freg.write(f"FAIL  {line}\n")
            continue
        off = dump.tell()
        dump.write(blob)
        fmap.write(f"{off:#010x} {len(blob):#010x} {base:#018x} {mbi.Protect:#06x} {kind}\n")
        freg.write(f"OK    {line}\n")
        total += len(blob)
        kept += 1
        for s_off, text in printable_ascii(blob, args.min_len):
            va = base + s_off
            fstr.write(f"{va:#018x} {text}\n")
            if args.grep and args.grep.lower() in text.lower():
                print(f"{va:#018x}  {text}")
                hits += 1
        for s_off, text in printable_utf16(blob, args.min_len):
            fstr16.write(f"{base + s_off:#018x} {text}\n")

    for f in (dump, fmap, freg, fstr, fstr16):
        f.close()
    print(f"{kept} region(s), {total} bytes -> {args.out} (dump.bin, map.txt, strings.txt)")
    if args.grep:
        print(f"{hits} match(es) for {args.grep!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
