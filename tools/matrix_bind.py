#!/usr/bin/env python3
"""Find the code that uses each Matrix native name, by following accessor thunks.

Each encrypted string is served by a tiny thunk

    mov  [rsp+8], rcx
    sub  rsp, 0x28
    lea  rdx, [ciphertext]       ; va printed by tools/matrix_apimap.py
    lea  rcx, [name record]
    call decryptor
    add  rsp, 0x28
    ret

so the thunk start is the printed address minus 9. Every consumer of a name
calls that thunk, which makes ``call xref -> thunk -> name`` an exact map from a
name to the places that use it. For each caller this prints the surrounding
instructions with resolved RIP-relative targets, and calls out every ``lea`` that
lands in ``.text`` - that is the candidate implementation pointer for a binding.

    python tools/matrix_bind.py matrix_live2/matrix_healed.exe matrix_live2/api_map2.txt
"""

from __future__ import annotations

import argparse
import collections
import struct
import sys
from pathlib import Path

from capstone import CS_ARCH_X86, CS_MODE_64, Cs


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


def find_section(secs, rva):
    for s in secs:
        if s["rva"] <= rva < s["rva"] + max(s["vsize"], s["rawsz"]):
            return s
    return None


def parse_map(path: Path):
    """thunk start -> name, from tools/matrix_apimap.py output."""
    thunks: dict[int, str] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = line.split()
        if len(parts) < 3 or not parts[0].startswith("0x"):
            continue
        lea_va = int(parts[0], 16)
        name = parts[1]
        if not name or name.startswith("("):
            continue
        thunks.setdefault(lea_va - 9, name)
    return thunks


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("apimap", type=Path)
    ap.add_argument("--context", type=int, default=0x60,
                    help="bytes of context to print around each call site")
    ap.add_argument("--only", default="", help="comma separated name filter")
    args = ap.parse_args(argv[1:])

    image, base, secs = load_image(args.image)
    text = next((s for s in secs if s["name"] == ".text"), None)
    if text is None:
        raise SystemExit(".text missing")
    code = image[text["raw"]:text["raw"] + text["rawsz"]]
    text_lo = base + text["rva"]
    text_hi = text_lo + text["rawsz"]

    thunks = parse_map(args.apimap)
    if not thunks:
        raise SystemExit("no thunks parsed")
    print(f"# {len(thunks)} thunks", file=sys.stderr)

    only = {x.strip() for x in args.only.split(",") if x.strip()}

    # call rel32 to any thunk start
    callers: dict[int, list[int]] = collections.defaultdict(list)
    for m in range(len(code) - 5):
        if code[m] != 0xE8:
            continue
        rel = struct.unpack_from("<i", code, m + 1)[0]
        call_va = text_lo + m
        target = call_va + 5 + rel
        if target in thunks:
            callers[target].append(call_va)

    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.detail = True

    def section_name(va: int) -> str:
        s = find_section(secs, va - base)
        return s["name"] if s else "?"

    def listing(lo: int, hi: int):
        s = find_section(secs, lo - base)
        if s is None:
            return
        off = s["raw"] + (lo - base - s["rva"])
        for ins in md.disasm(image[off:off + (hi - lo)], lo):
            note = ""
            for op in ins.operands:
                if op.type == 3 and op.mem.base == 41:  # X86_OP_MEM, RIP
                    tgt = ins.address + ins.size + op.mem.disp
                    note += f"  -> {tgt:#x} ({section_name(tgt)})"
                    if text_lo <= tgt < text_hi:
                        note += " CODE"
                elif op.type == 2 and op.size == 8:  # immediate
                    if text_lo <= op.imm < text_hi:
                        note += f"  imm->{op.imm:#x} CODE"
            yield ins, note

    printed = 0
    for thunk, sites in sorted(callers.items(), key=lambda kv: thunks[kv[0]]):
        name = thunks[thunk]
        if only and name not in only:
            continue
        print(f"\n=== {name}  (thunk {thunk:#x}, {len(sites)} call sites)")
        for va in sites:
            print(f"-- call at {va:#x}")
            for ins, note in listing(va - args.context // 2, va + args.context // 2):
                mark = " <call" if ins.address == va else ""
                print(f"   {ins.address:#012x}  {ins.mnemonic:<7s} {ins.op_str}{note}{mark}")
            printed += 1

    print(f"\n# {printed} call sites printed", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
