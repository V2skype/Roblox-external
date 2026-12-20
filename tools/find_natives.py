#!/usr/bin/env python3
"""Pair Matrix's native API names with the code pointers that implement them.

The names exist in two places: as plaintext runtime buffers in the heap (the
per-string decryptors build them there) and as pointers inside whatever table
Luau reads when a script calls e.g. ``SetSilent``.  That table holds the real
implementation pointer next to the name pointer, so a read-only snapshot of the
running process is enough to recover the mapping - no debugger, no breakpoint,
nothing written.

Pipeline:

1. read the name addresses out of ``strings.txt`` (produced by tools/proc_dump.py),
   keeping only strings that appear in the recovered native-name list;
2. scan every 8-byte aligned qword of the snapshot for
   a) pointers into the mapped image window (the code pointers) and
   b) pointers to one of those name addresses;
3. pair a and b when they sit within ``--window`` bytes of each other;
4. translate the code pointer to an RVA with ``--live-base`` and report whether
   the healed image has real code there.

    python tools/find_natives.py matrix_live2/proc/dump.bin matrix_live2/proc/strings.txt \\
        matrix_live2/matrix_healed.exe matrix_live2/strdec_verified.txt \\
        > matrix_live2/native_bindings.txt
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

import numpy as np


def parse_strings(path: Path, wanted: set[str]) -> dict[str, list[int]]:
    """name -> list of VAs, from proc_dump's "<va> <text>" string dump."""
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
    """Native names out of ``matrix_strdec.py --map`` output: "<addr> key=<k> <name>"."""
    names = set()
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1].startswith("key="):
            names.add(parts[2])
    return names


def section_for(image: bytes, rva: int) -> tuple[str, int] | None:
    """(section name, raw file offset) for an RVA, or None if unmapped."""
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


def looks_like_function(image: bytes, rva: int) -> str:
    """Cheap prologue check so a random data pointer is not reported as code."""
    sec = section_for(image, rva)
    if sec is None:
        return "unmapped"
    name, off = sec
    if name != ".text" and not name.startswith(".MMH"):
        return f"not-code({name})"
    head = image[off:off + 8]
    if not head:
        return "empty"
    if head[0] in (0x48, 0x4C, 0x40, 0x41, 0x55, 0x53, 0x56, 0x57, 0x8B, 0x89, 0x33, 0x83, 0x81):
        return "code"
    return "odd:" + head[:4].hex()


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump", type=Path)
    ap.add_argument("strings", type=Path)
    ap.add_argument("image", type=Path, help="healed image, preferred base 0x180000000")
    ap.add_argument("namelist", type=Path, help="matrix_strdec.py --map output")
    ap.add_argument("--live-base", default="0x3890000", help="live load base of the image")
    ap.add_argument("--window", type=int, default=0x80,
                    help="max byte distance between name pointer and code pointer")
    ap.add_argument("--raw", action="store_true", help="also print pairs whose target is not code")
    args = ap.parse_args(argv[1:])

    live_base = int(args.live_base, 16)
    image = args.image.read_bytes()
    e = struct.unpack_from("<I", image, 0x3C)[0]
    size_image = struct.unpack_from("<I", image, e + 24 + 56)[0]
    pref_base = struct.unpack_from("<Q", image, e + 24 + 24)[0]
    img_lo, img_hi = live_base, live_base + size_image

    wanted = parse_names(args.namelist)
    if not wanted:
        raise SystemExit("no names parsed from the name list")
    by_name = parse_strings(args.strings, wanted)
    if not by_name:
        raise SystemExit("no name strings found in the snapshot string dump")

    addr_to_name: dict[int, str] = {}
    for name, addrs in by_name.items():
        for a in addrs:
            addr_to_name.setdefault(a, name)

    dump = args.dump.read_bytes()
    n = len(dump) // 8
    q = np.frombuffer(dump[:n * 8], dtype="<u8")

    is_code = (q >= img_lo) & (q < img_hi)
    name_addrs = np.fromiter(addr_to_name.keys(), dtype="<u8", count=len(addr_to_name))
    is_name = np.isin(q, name_addrs)

    code_idx = np.nonzero(is_code)[0]
    name_idx = np.nonzero(is_name)[0]
    if code_idx.size == 0 or name_idx.size == 0:
        raise SystemExit("no code or name pointers found; check --live-base")

    win = args.window // 8
    lo = np.searchsorted(code_idx, name_idx - win)
    hi = np.searchsorted(code_idx, name_idx + win)

    rows = []
    for k, ni in enumerate(name_idx):
        for ci in code_idx[lo[k]:hi[k]]:
            fnptr = int(q[ci])
            rva = fnptr - live_base
            kind = looks_like_function(image, rva)
            rows.append((addr_to_name[int(q[ni])], int(q[ni]), fnptr, rva,
                         int(ci) * 8 - int(ni) * 8, kind))

    rows.sort(key=lambda r: (r[3], r[0]))
    seen = set()
    kept = 0
    for name, naddr, fnptr, rva, delta, kind in rows:
        if kind != "code" and not args.raw:
            continue
        key = (name, rva)
        if key in seen:
            continue
        seen.add(key)
        kept += 1
        print(f"{name:<26} rva={pref_base + rva:#012x} live={fnptr:#010x} "
              f"name={naddr:#010x} delta={delta:+d} {kind}")

    print(f"# {kept} unique (name, rva) pairs, {len(rows)} raw hits, "
          f"{len(addr_to_name)} name strings, window {args.window:#x}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
