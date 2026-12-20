"""List every instruction that references given addresses in the rebuilt Matcha image.

Byte patterns miss most references; this does a linear sweep with capstone and records
any operand (RIP-relative memory or immediate) that resolves to one of the targets.

    python tools/xref_scan.py matcha_live/app.exe.rebuilt.exe 0x1409ccfa8 0x1409bf090 --section .text

Use it to walk from a known anchor - a string, a settings flag, a config struct - to the
functions that actually use it.
"""
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

BASE = 0x140000000


def load_pe(path):
    d = open(path, "rb").read()
    e = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, e + 6)[0]
    optsz = struct.unpack_from("<H", d, e + 20)[0]
    sec = e + 24 + optsz
    secs = []
    for i in range(n):
        h = sec + i * 40
        name = d[h:h + 8].rstrip(b"\0").decode(errors="replace")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", d, h + 8)
        secs.append({"name": name, "va": va, "vsz": vsz, "raw": raw, "rawsz": rawsz})
    return d, secs


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    path = argv[1]
    targets, section = [], ".text"
    base = BASE
    args = argv[2:]
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--section":
            if i + 1 >= len(args):
                raise SystemExit("--section needs a value")
            section = args[i + 1]
            i += 2
            continue
        if a == "--base":
            base = int(args[i + 1], 16)
            i += 2
            continue
        if a.startswith("0x") or a.isdigit():
            targets.append(int(a, 16))
        else:
            raise SystemExit(f"unexpected argument {a!r}")
        i += 1
    tset = set(targets)
    d, secs = load_pe(path)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True  # keep sweeping past data islands instead of stopping
    found = 0
    for s in secs:
        if s["name"] != section or not s["raw"]:
            continue
        code = d[s["raw"]:s["raw"] + s["rawsz"]]
        for ins in md.disasm(code, base + s["va"]):
            hit = None
            try:
                operands = ins.operands
            except capstone.CsError:
                continue  # SKIPDATA filler, not a real instruction
            for opnd in operands:
                if opnd.type == capstone.x86.X86_OP_MEM and opnd.mem.base == capstone.x86.X86_REG_RIP:
                    t = ins.address + ins.size + opnd.mem.disp
                    if t in tset:
                        hit = t
                elif opnd.type == capstone.x86.X86_OP_IMM and opnd.imm in tset:
                    hit = opnd.imm
            if hit is not None:
                found += 1
                print(f"{ins.address:#012x}  {ins.mnemonic} {ins.op_str}  -> {hit:#x}")
    print(f"{found} reference(s) to {len(targets)} target(s) in {section}")


if __name__ == "__main__":
    main(sys.argv)
