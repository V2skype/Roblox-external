#!/usr/bin/env python3
"""Repair a decoded payload with the bytes of its live, mapped image.

The launcher writes `version.dat` with a handful of bytes mangled (opcode
prefixes, string characters, two section names). The live process shows the
intact byte values, so the on-disk image can be healed from a snapshot taken
with tools/proc_dump.py.

Relocated qwords differ legitimately (the image is mapped away from its
preferred base), so bytes covered by the `.reloc` table are never overwritten
with live data; the healed file keeps the preferred-base (0x180000000) values.

    python tools/heal_from_live.py matrix_live2/matrix.exe \\
        matrix_live2/proc/dump.bin matrix_live2/proc/map.txt \\
        --live-base 0x3890000 --out matrix_live2/matrix_healed.exe
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

# sections whose bytes are taken from the live image (code + read-only data)
HEAL_SECTIONS = (".text", ".rdata", ".MMH5u", ".glk5s")


class PE:
    def __init__(self, data: bytes):
        self.data = data
        if data[:2] != b"MZ":
            raise SystemExit("not an MZ image")
        e = struct.unpack_from("<I", data, 0x3C)[0]
        if data[e:e + 4] != b"PE\0\0":
            raise SystemExit("no PE signature")
        nsec = struct.unpack_from("<H", data, e + 6)[0]
        optsz = struct.unpack_from("<H", data, e + 20)[0]
        self.image_base = struct.unpack_from("<Q", data, e + 24 + 24)[0]
        self.image_size = struct.unpack_from("<I", data, e + 24 + 56)[0]
        hdr = e + 24 + optsz
        self.sections = []
        for i in range(nsec):
            h = hdr + i * 40
            name = data[h:h + 8].rstrip(b"\0").decode("latin-1")
            vsz, va, rawsz, raw = struct.unpack_from("<IIII", data, h + 8)
            self.sections.append({"name": name, "rva": va, "vsize": vsz,
                                  "raw": raw, "rawsz": rawsz})

    def section(self, name):
        for s in self.sections:
            if s["name"] == name:
                return s
        return None

    def reloc_bytes(self):
        """Every file offset whose bytes a relocation may legitimately change."""
        covered = set()
        rel = self.section(".reloc")
        if not rel:
            return covered
        pos = rel["raw"]
        end = min(pos + rel["rawsz"], len(self.data))
        while pos + 8 <= end:
            page_rva, block_size = struct.unpack_from("<II", self.data, pos)
            if block_size < 8 or pos + block_size > end:
                break
            p = pos + 8
            while p + 2 <= pos + block_size:
                entry = struct.unpack_from("<H", self.data, p)[0]
                p += 2
                kind, off = entry >> 12, entry & 0xFFF
                if kind == 0:
                    continue
                width = 8 if kind == 10 else 4
                rva = page_rva + off
                for s in self.sections:
                    if s["rva"] <= rva < s["rva"] + max(s["vsize"], s["rawsz"]):
                        base = s["raw"] + (rva - s["rva"])
                        if base + width <= len(self.data):
                            covered.update(range(base, base + width))
                        break
            pos += block_size
        return covered


def load_map(path: Path):
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) >= 3:
            rows.append((int(parts[0], 16), int(parts[1], 16), int(parts[2], 16)))
    return rows


def read_live(dump, rows, va, size):
    for foff, rsize, base in rows:
        if base <= va and va + size <= base + rsize:
            dump.seek(foff + (va - base))
            return dump.read(size)
    return None


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("dump", type=Path)
    ap.add_argument("map", type=Path)
    ap.add_argument("--live-base", required=True,
                    help="mapped base of the image in the snapshot, e.g. 0x3890000")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args(argv[1:])

    pe = PE(args.image.read_bytes())
    healed = bytearray(pe.data)
    reloc = pe.reloc_bytes()
    rows = load_map(args.map)
    live_base = int(args.live_base, 16)
    if live_base <= 0:
        raise SystemExit("--live-base must be a positive address")

    report = []
    with open(args.dump, "rb") as dump:
        for s in pe.sections:
            if s["name"] not in HEAL_SECTIONS:
                continue
            size = min(s["rawsz"], s["vsize"] or s["rawsz"])
            live = read_live(dump, rows, live_base + s["rva"], size)
            if live is None:
                report.append(f"{s['name']:<8} not present in snapshot, skipped")
                continue
            changed = reloc_skipped = 0
            for i in range(size):
                off = s["raw"] + i
                if live[i] == pe.data[off]:
                    continue
                if off in reloc:
                    reloc_skipped += 1
                    continue
                healed[off] = live[i]
                changed += 1
            report.append(f"{s['name']:<8} healed {changed:6d} byte(s), "
                          f"{reloc_skipped:6d} relocation difference(s) kept")

    # section headers live in the first page of the image: take their names from
    # the live copy so mangled ones ('.pd\xc5ta') come back
    with open(args.dump, "rb") as dump:
        live_hdr = read_live(dump, rows, live_base, 0x400)
    if live_hdr:
        e = struct.unpack_from("<I", pe.data, 0x3C)[0]
        optsz = struct.unpack_from("<H", pe.data, e + 20)[0]
        tbl = e + 24 + optsz
        for i in range(len(pe.sections)):
            hdr = tbl + i * 40
            if hdr + 8 > len(live_hdr):
                break
            if live_hdr[hdr:hdr + 8] != pe.data[hdr:hdr + 8]:
                report.append(f"section[{i}] name {pe.data[hdr:hdr+8]!r} -> "
                              f"{live_hdr[hdr:hdr+8]!r}")
                healed[hdr:hdr + 8] = live_hdr[hdr:hdr + 8]

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(bytes(healed))
    print(f"healed image -> {args.out} (base {pe.image_base:#x}, "
          f"size {pe.image_size:#x})")
    for line in report:
        print("  " + line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
