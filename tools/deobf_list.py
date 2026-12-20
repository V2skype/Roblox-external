"""Lift Matcha's obfuscated code into a readable instruction stream.

The `.<M$` section is packed with transparent jumps that only exist to hide the real
instruction boundary:

    e9 00 00 00 00            jmp +0        (jump to the next instruction)
    e9 01 00 00 00 XX         jmp +1        (jump over one junk byte XX)
    e9 02 00 00 00 XX YY      jmp +2        (jump over two junk bytes)

A linear disassembler decodes the junk bytes as instructions and then misreads the rest of
the block, which is how a whole function once got called "a payload". This tool decodes the
real stream: it drops the transparent jumps, drops the bytes they skip, and keeps the
original virtual addresses so the result can still be checked against the image.

    python tools/deobf_list.py matcha_live/app.exe.rebuilt.exe 0x14209e700 0x14209f900

Output is annotated: `; skip 1` where junk bytes were removed. Only x86 instructions that
follow the pattern are lifted; anything else is decoded normally.
"""
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

BASE = 0x140000000


def load(path):
    d = open(path, "rb").read()
    e = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, e + 6)[0]
    optsz = struct.unpack_from("<H", d, e + 20)[0]
    sec = e + 24 + optsz
    secs = []
    for i in range(n):
        h = sec + i * 40
        name = d[h:h + 8].rstrip(b"\0").decode("latin1")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", d, h + 8)
        secs.append((name, va, vsz, raw, rawsz))
    return d, secs


def read(path_secs, d, va, n):
    rva = va - BASE
    for name, sva, vsz, raw, rawsz in path_secs:
        if sva <= rva < sva + max(vsz, rawsz):
            off = raw + (rva - sva)
            return d[off:off + n]
    return b""


def lift(d, secs, start, end):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = False
    blob = read(secs, d, start, end - start)
    out = []
    pos = 0
    while pos < len(blob):
        va = start + pos
        raw = blob[pos:pos + 15]
        # transparent jump?
        if raw[:1] == b"\xe9" and len(raw) >= 5:
            rel = struct.unpack_from("<i", raw, 1)[0]
            if rel in (0, 1, 2, 3):
                skip = rel
                out.append((va, raw[:5], f"jmp +{rel}  ; transparent, dropped"))
                if skip:
                    junk = blob[pos + 5:pos + 5 + skip]
                    out.append((va + 5, junk, f"; skip {skip} junk byte(s): {junk.hex()}"))
                pos += 5 + skip
                continue
        ins = None
        for i in md.disasm(raw, va):
            ins = i
            break
        if ins is None:
            out.append((va, raw[:1], "db " + raw[:1].hex()))
            pos += 1
            continue
        out.append((va, raw[:ins.size], f"{ins.mnemonic} {ins.op_str}".rstrip()))
        pos += ins.size
    return out


def main(argv):
    if len(argv) != 4:
        raise SystemExit(__doc__)
    path = argv[1]
    start = int(argv[2], 16)
    end = int(argv[3], 16)
    d, secs = load(path)
    lines = lift(d, secs, start, end)
    real = 0
    for va, raw, text in lines:
        tag = ""
        if not text.startswith(";") and not text.startswith("jmp +") and not text.startswith("db "):
            real += 1
        print(f"{va:012x}  {raw.hex():<30s} {text}")
    print(f"; {len(lines)} entries, {real} real instructions, "
          f"{len(lines) - real} obfuscation entries", file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv)
