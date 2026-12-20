#!/usr/bin/env python3
"""Find Matrix's encrypted-name table entries in a healed image.

A table entry is a three-instruction stub

    lea reg, [rip + ciphertext]     ; .rdata blob, 48 bytes
    lea reg, [rip + name_record]    ; .data blob, {u32 tag; char name[48]}
    call  decryptor                 ; per-string thunk, holds its own key

The plaintext name lives in the .data record (tag 2), so the stub names itself.
Output is consumed by tools/matrix_strdec.py --map, which decrypts the ciphertext
with the key from the decryptor and checks it matches the name.

    python tools/matrix_apimap.py matrix_live2/matrix_healed.exe \\
        matrix_live2/proc/dump.bin matrix_live2/proc/map.txt > matrix_live2/api_map.txt
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path


def load_image(path: Path):
    data = path.read_bytes()
    e = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, e + 6)[0]
    optsz = struct.unpack_from("<H", data, e + 20)[0]
    base = struct.unpack_from("<Q", data, e + 24 + 24)[0]
    hdr = e + 24 + optsz
    secs = []
    for i in range(nsec):
        h = hdr + i * 40
        name = data[h:h + 8].rstrip(b"\0").decode("latin-1")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", data, h + 8)
        secs.append({"name": name, "rva": va, "vsize": vsz,
                     "raw": raw, "rawsz": rawsz})
    return data, base, secs


def load_map(path: Path):
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) >= 3:
            rows.append((int(parts[0], 16), int(parts[1], 16), int(parts[2], 16)))
    return rows


def region_of(rows, va):
    for foff, size, base in rows:
        if base <= va < base + size:
            return foff + (va - base)
    return None


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("dump", type=Path, help="dump.bin from tools/proc_dump.py")
    ap.add_argument("map", type=Path, help="map.txt from tools/proc_dump.py")
    ap.add_argument("--live-base", default="0x3890000")
    args = ap.parse_args(argv[1:])

    data, base, secs = load_image(args.image)
    dump = args.dump.read_bytes()
    rows = load_map(args.map)
    live_base = int(args.live_base, 16)

    text = next((s for s in secs if s["name"] == ".text"), None)
    if text is None:
        raise SystemExit(".text not found")
    code = data[text["raw"]:text["raw"] + text["rawsz"]]

    def record_name(rec_va):
        off = region_of(rows, live_base + (rec_va - base))
        if off is None:
            return None
        if dump[off:off + 4] != b"\x02\x00\x00\x00":
            return None
        end = dump.find(b"\0", off + 4, off + 52)
        if end < 0:
            return None
        try:
            name = dump[off + 4:end].decode()
        except UnicodeDecodeError:
            return None
        return name if name and name.isascii() and name.isprintable() else None

    # lea rdx/rcx,[rip+d32] (7 bytes each) followed by call rel32
    pattern = re.compile(rb"\x48\x8d[\x15\x0d](.{4})\x48\x8d[\x15\x0d](.{4})\xe8(.{4})",
                         re.S)
    found = 0
    for m in pattern.finditer(code):
        off = text["raw"] + m.start()
        va = base + text["rva"] + (off - text["raw"])
        d1, d2, d3 = (struct.unpack("<i", m.group(i))[0] for i in (1, 2, 3))
        t1, t2 = va + 7 + d1, va + 14 + d2
        call = va + 19 + d3
        name = record_name(t2) or record_name(t1)
        if not name:
            continue
        rec = t2 if record_name(t2) else t1
        other = t1 if rec == t2 else t2
        print(f"{va:#012x}  {name:<24} impl={call:#012x}  aux={other:#012x}")
        found += 1
    print(f"# {found} stubs", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
