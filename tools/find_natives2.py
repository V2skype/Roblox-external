#!/usr/bin/env python3
"""Resolve Matrix's native names through the Luau closure objects that bind them.

Pass 1 (tools/find_natives.py) paired a name with a pointer only when the
pointer was code, and found nothing for SetSilent/SetAim/... . The reason is the
shape of the binding: a Luau table entry is a TValue, i.e. a pointer to a GC
object (a CClosure), and the C function pointer lives inside that object. So the
qword next to the name pointer goes to the heap, not to code.

This tool follows that hop:

1. collect the addresses of the plaintext native names from strings.txt;
2. scan every aligned qword for a pointer to one of those addresses;
3. within +-window bytes of such a field, take qwords that point into a mapped
   heap region (not the image) and read the first ``--probe`` bytes there;
4. any qword inside that probe that lands in the mapped image window is a
   candidate implementation pointer, reported with its RVA and a prologue check.

    python tools/find_natives2.py matrix_live2/proc/dump.bin matrix_live2/proc/map.txt \\
        matrix_live2/proc/strings.txt matrix_live2/matrix_healed.exe \\
        matrix_live2/strdec_verified.txt
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

import numpy as np


def load_map(path: Path):
    rows = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        rows.append((int(parts[0], 16), int(parts[1], 16), int(parts[2], 16),
                     int(parts[3], 16) if len(parts) > 3 else 0))
    rows.sort(key=lambda r: r[2])
    return rows


def parse_strings(path: Path, wanted: set[str]) -> dict[str, list[int]]:
    out: dict[str, list[int]] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        text = parts[1].strip()
        if text in wanted:
            out.setdefault(text, []).append(int(parts[0], 16))
    return out


def parse_names(path: Path) -> set[str]:
    names = set()
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1].startswith("key="):
            names.add(parts[2])
    return names


def section_for(image: bytes, rva: int):
    e = struct.unpack_from("<I", image, 0x3C)[0]
    nsec = struct.unpack_from("<H", image, e + 6)[0]
    optsz = struct.unpack_from("<H", image, e + 20)[0]
    hdr = e + 24 + optsz
    for i in range(nsec):
        h = hdr + i * 40
        name = image[h:h + 8].rstrip(b"\0").decode("latin-1")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", image, h + 8)
        if va <= rva < va + max(vsz, rawsz):
            return name, raw + (rva - va)
    return None


def prologue(image: bytes, rva: int) -> str:
    sec = section_for(image, rva)
    if sec is None:
        return "unmapped"
    name, off = sec
    if name != ".text" and not name.startswith(".MMH"):
        return f"not-code({name})"
    head = image[off:off + 8]
    return "code" if head and head[0] in (
        0x48, 0x4C, 0x40, 0x41, 0x55, 0x53, 0x56, 0x57, 0x8B, 0x89, 0x33,
        0x83, 0x81, 0x44, 0x45, 0x4D, 0xF3, 0xE9, 0xE8, 0xB8, 0xC3,
    ) else "odd:" + head[:4].hex()


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump", type=Path)
    ap.add_argument("map", type=Path)
    ap.add_argument("strings", type=Path)
    ap.add_argument("image", type=Path)
    ap.add_argument("namelist", type=Path)
    ap.add_argument("--live-base", default="0x3890000")
    ap.add_argument("--window", type=int, default=0x30)
    ap.add_argument("--probe", type=int, default=0x60)
    ap.add_argument("--raw", action="store_true")
    args = ap.parse_args(argv[1:])

    live_base = int(args.live_base, 16)
    image = args.image.read_bytes()
    e = struct.unpack_from("<I", image, 0x3C)[0]
    size_image = struct.unpack_from("<I", image, e + 24 + 56)[0]
    pref_base = struct.unpack_from("<Q", image, e + 24 + 24)[0]
    img_lo, img_hi = live_base, live_base + size_image

    wanted = parse_names(args.namelist)
    by_name = parse_strings(args.strings, wanted)
    addr_to_name: dict[int, str] = {}
    for name, addrs in by_name.items():
        for a in addrs:
            addr_to_name.setdefault(a, name)
    print(f"# {len(addr_to_name)} distinct name addresses", file=sys.stderr)

    rows = load_map(args.map)
    dump = args.dump.read_bytes()
    n = len(dump) // 8
    q = np.frombuffer(dump[:n * 8], dtype="<u8")

    name_addrs = np.fromiter(addr_to_name, dtype="<u8", count=len(addr_to_name))
    is_name = np.isin(q, name_addrs)
    name_idx = np.nonzero(is_name)[0]
    print(f"# {name_idx.size} name-pointer slots", file=sys.stderr)

    def region_at(va: int):
        lo, hi = 0, len(rows)
        while lo < hi:
            mid = (lo + hi) // 2
            if rows[mid][2] <= va:
                lo = mid + 1
            else:
                hi = mid
        for r in reversed(rows[max(0, lo - 3):lo]):
            if r[2] <= va < r[2] + r[1]:
                return r
        return None

    win = args.window // 8
    hits = []
    for ni in name_idx:
        name = addr_to_name[int(q[ni])]
        for j in range(max(0, ni - win), min(n, ni + win + 1)):
            cand = int(q[j])
            if not (0x10000 <= cand < (1 << 47)):
                continue
            if img_lo <= cand < img_hi:
                continue
            reg = region_at(cand)
            if reg is None:
                continue
            foff, size, base, _prot = reg
            rel = foff + (cand - base)
            if rel + args.probe > len(dump):
                continue
            blob = dump[rel:rel + args.probe]
            for k in range(0, len(blob) - 7, 8):
                v = struct.unpack_from("<Q", blob, k)[0]
                if img_lo <= v < img_hi:
                    rva = v - live_base
                    hits.append((name, cand, v, rva, j - ni, k,
                                 prologue(image, rva)))

    hits.sort(key=lambda h: (h[0], h[3]))
    seen = set()
    kept = 0
    for name, obj, ptr, rva, dslot, doff, kind in hits:
        if kind != "code" and not args.raw:
            continue
        key = (name, rva)
        if key in seen:
            continue
        seen.add(key)
        kept += 1
        print(f"{name:<26} rva={pref_base + rva:#012x} live={ptr:#010x} "
              f"closure={obj:#010x} slot={dslot:+d} off={doff:#x} {kind}")

    print(f"# {kept} pairs, {len(hits)} raw hits", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
