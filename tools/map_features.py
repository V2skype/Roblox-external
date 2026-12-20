"""Map Matcha's feature surface from the rebuilt image and disassemble the handlers.

Two things in a C++ tool of this shape identify features mechanically:

  * name tables - runs of short NUL-terminated strings sitting together in .rdata
    ("Legacy", "Memory", "Velocity", "Magic-Bullet", ... or a list of hitparts).
  * code-pointer arrays - runs of 8-byte values that all point into .text, the usual
    `{name, function}` or jump-table layout.

This scans .rdata for both, resolves every RIP-relative reference from .text with a
capstone sweep, and writes a listing per referencing function. Ciphertext pages are
skipped and reported, never disassembled as if they were code.

    python tools/map_features.py matcha_live/app.exe.rebuilt.exe matcha_live/listings --min 3

Writes matcha_live/listings/index_features.txt plus one .asm per handler.
"""
import os
import struct
import sys

import capstone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dis_matcha import disassemble  # noqa: E402

BASE = 0x140000000
IMAGE_LO, IMAGE_HI = 0x140000000, 0x145000000


def load_pe(path):
    d = open(path, "rb").read()
    e = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, e + 6)[0]
    optsz = struct.unpack_from("<H", d, e + 20)[0]
    sec = e + 24 + optsz
    secs = {}
    order = []
    for i in range(n):
        h = sec + i * 40
        name = d[h:h + 8].rstrip(b"\0").decode(errors="replace")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", d, h + 8)
        secs[name] = {"va": va, "vsz": vsz, "raw": raw, "rawsz": rawsz}
        order.append(name)
    return d, secs, order


def sec_bytes(d, secs, name):
    s = secs[name]
    return d[s["raw"]:s["raw"] + s["rawsz"]], BASE + s["va"]


def find_string_tables(data, va, min_strings=3, max_len=48):
    """Runs of short printable NUL-terminated strings standing together."""
    tables = []
    i = 0
    n = len(data)
    cur = []
    cur_start = None
    while i < n:
        # look for a printable ASCII run terminated by NUL
        j = i
        while j < n and 0x20 <= data[j] < 0x7F:
            j += 1
        if j < n and data[j] == 0 and 1 < j - i <= max_len:
            start, end = i, j + 1
            if cur and start - cur[-1][1] > 16:
                if len(cur) >= min_strings:
                    tables.append((cur_start, [s for s, _ in cur]))
                cur, cur_start = [], None
            if not cur:
                cur_start = start
            cur.append((data[i:j].decode(errors="replace"), end))
            i = end
            continue
        i += 1
    if len(cur) >= min_strings:
        tables.append((cur_start, [s for s, _ in cur]))
    return [(va + off, names) for off, names in tables]


def find_pointer_arrays(data, va, text_lo, text_hi, min_entries=3):
    arrays = []
    cur = []
    cur_start = None
    for off in range(0, len(data) - 8, 8):
        q = struct.unpack_from("<Q", data, off)[0]
        if text_lo <= q < text_hi:
            if not cur:
                cur_start = off
            cur.append(q)
        else:
            if len(cur) >= min_entries:
                arrays.append((va + cur_start, list(cur)))
            cur = []
    if len(cur) >= min_entries:
        arrays.append((va + cur_start, list(cur)))
    return arrays


def safe_label(text):
    keep = []
    for ch in text:
        if ch.isalnum() or ch in "_-":
            keep.append(ch)
        else:
            keep.append("_")
    out = "".join(keep).strip("_")
    return out[:28] or "table"


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    path, out_dir = argv[1], argv[2]
    min_run = 3
    for i, a in enumerate(argv):
        if a == "--min" and i + 1 < len(argv):
            min_run = int(argv[i + 1])
    os.makedirs(out_dir, exist_ok=True)

    d, secs, order = load_pe(path)
    if ".rdata" not in secs or ".text" not in secs:
        raise SystemExit("image needs .text and .rdata")
    text_lo = BASE + secs[".text"]["va"]
    text_hi = text_lo + secs[".text"]["vsz"]
    rdata, rva = sec_bytes(d, secs, ".rdata")

    tables = find_string_tables(rdata, rva, min_run)
    arrays = find_pointer_arrays(rdata, rva, text_lo, text_hi, min_run)
    print(f"string tables: {len(tables)}  code-pointer arrays: {len(arrays)}")

    # one capstone sweep over .text: every RIP-relative reference into .rdata
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    refs = {}
    code, cva = sec_bytes(d, secs, ".text")
    for ins in md.disasm(code, cva):
        try:
            operands = ins.operands
        except capstone.CsError:
            continue
        for opnd in operands:
            if opnd.type == capstone.x86.X86_OP_MEM and opnd.mem.base == capstone.x86.X86_REG_RIP:
                t = ins.address + ins.size + opnd.mem.disp
                refs.setdefault(t, []).append(ins.address)
    print(f".text references into image: {len(refs)} distinct targets")

    index = []
    written = set()
    MAX_LISTINGS = 400
    for tva, names in tables:
        if len(written) >= MAX_LISTINGS:
            break
        # a reference can point at the table start or at any string inside it
        hits = []
        off = 0
        for nm in names:
            hits.extend(refs.get(tva + off, []))
            off += len(nm.encode(errors="replace")) + 1
            # skip alignment padding to the next string
            while off < len(rdata) and rdata[tva - rva + off] == 0:
                off += 1
        if not hits:
            continue
        label = safe_label(names[0][:28])
        for h in sorted(set(hits))[:6]:
            key = (label, h)
            if key in written:
                continue
            written.add(key)
            fname = f"{label}_{h:#x}.asm".replace("\\", "_").replace(":", "")
            fpath = os.path.join(out_dir, fname)
            try:
                start, text = disassemble(path, h)
            except SystemExit:
                continue
            with open(fpath, "w", encoding="utf-8") as fh:
                fh.write(f"; table {tva:#x} = {names[:12]}\n")
                fh.write(f"; xref at {h:#x}, function start {start:#x}\n")
                fh.write(text + "\n")
            index.append(f"{h:#x} {fname} table={tva:#x} names={names[:6]}")

    for ava, ptrs in arrays:
        if len(written) >= MAX_LISTINGS:
            break
        label = f"ptrarray_{ava:#x}"
        for p in sorted(set(ptrs))[:6]:
            fname = f"{label}_{p:#x}.asm"
            fpath = os.path.join(out_dir, fname)
            if fname in written:
                continue
            written.add(fname)
            try:
                start, text = disassemble(path, p)
            except SystemExit:
                continue
            with open(fpath, "w", encoding="utf-8") as fh:
                fh.write(f"; code-pointer array {ava:#x}: {len(ptrs)} entries\n")
                fh.write(f"; entry {p:#x}, function start {start:#x}\n")
                fh.write(text + "\n")
            index.append(f"{p:#x} {fname} ptrarray={ava:#x} entries={len(ptrs)}")

    with open(os.path.join(out_dir, "index_features.txt"), "w", encoding="utf-8") as fh:
        for line in index:
            fh.write(line + "\n")
    print(f"wrote {len(index)} handler listing(s) -> {out_dir}/index_features.txt")
    # short summary of the most interesting tables
    for tva, names in tables:
        if len(names) >= 4 and any("Bulle" in n or "Veloc" in n or "Legacy" in n for n in names):
            print(f"  method table {tva:#x}: {names}")


if __name__ == "__main__":
    main(sys.argv)
