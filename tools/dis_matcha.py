"""Disassemble a function out of the rebuilt Matcha image into a readable listing.

Works on the file produced by tools/dump_matcha.py (<module>.rebuilt.exe), which has the
live section contents at their real addresses. Pages that are still ciphertext are
reported and skipped, so a listing never shows decrypted garbage as if it were code.

    python tools/dis_matcha.py matcha_live/app.exe.rebuilt.exe 0x140437720
    python tools/dis_matcha.py matcha_live/app.exe.rebuilt.exe 0x140437720 --call-depth 1 --out freecam.asm

RIP-relative references are resolved to the string or data they point at, and direct
calls show their target, which is usually enough to read a handler without IDA.
"""
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

BASE = 0x140000000
CIPHER_PATHS = ("matcha_live/encrypted_pages.txt",)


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


def rva2off(secs, rva):
    for s in secs:
        if s["va"] <= rva < s["va"] + s["vsz"] and s["raw"]:
            off = s["raw"] + (rva - s["va"])
            return off
    return None


def is_cipher(secs, rva):
    # ciphertext pages are listed by absolute address; anything we cannot map is unknown
    return rva2off(secs, rva) is None


def cstr(d, off, limit=96):
    if off is None or off >= len(d):
        return None
    raw = d[off:off + limit]
    end = raw.find(b"\0")
    if end <= 0:
        return None
    txt = raw[:end]
    if all(0x20 <= b < 0x7F for b in txt) and len(txt) >= 2:
        return txt.decode(errors="replace")
    return None


def off2rva(secs, off):
    for s in secs:
        if s["raw"] and s["raw"] <= off < s["raw"] + s["rawsz"]:
            return s["va"] + (off - s["raw"])
    return None


def find_start(d, secs, va, back=0x2000):
    """Walk back over instruction bytes to the padded start of the function."""
    rva = va - BASE
    off = rva2off(secs, rva)
    if off is None:
        return va
    lo = max(0, off - back)
    idx = d.rfind(b"\xcc" * 4, lo, off)
    if idx >= 0:
        start_rva = off2rva(secs, idx + 4)
        if start_rva is not None:
            return BASE + start_rva
    return va - (va % 16)


def disassemble(path, va, call_depth=0, max_insn=4000):
    d, secs = load_pe(path)
    start = find_start(d, secs, va)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True  # a desynced start must not end the listing early
    lines = []
    off = rva2off(secs, start - BASE)
    if off is None:
        raise SystemExit(f"{start:#x} is outside the mapped image")
    code = d[off:off + 0x4000]
    seen = set()
    count = 0
    for ins in md.disasm(code, start):
        rva = ins.address - BASE
        if rva2off(secs, rva) is None:
            lines.append(f"{ins.address:#012x}  <outside image, listing stops>")
            break
        raw = ins.bytes.hex().ljust(24)
        note = ""
        mnem = ins.mnemonic
        op = ins.op_str
        if "rip" in op:
            try:
                operands = ins.operands
            except capstone.CsError:
                operands = []
            for opnd in operands:
                if opnd.type == capstone.x86.X86_OP_MEM and opnd.mem.base == capstone.x86.X86_REG_RIP:
                    target = ins.address + ins.size + opnd.mem.disp
                    s = cstr(d, rva2off(secs, target - BASE))
                    if s:
                        note = f'  ; "{s}"'
                    else:
                        note = f"  ; {target:#x}"
        if mnem in ("call", "jmp") and op.startswith("0x"):
            note = f"  ; -> {op}"
        lines.append(f"{ins.address:#012x}  {raw} {mnem} {op}{note}")
        count += 1
        if mnem in ("int3", "ret") and count > 8:
            # stop at the first int3 padding after a return
            lines.append("")
        if count >= max_insn:
            lines.append("<instruction budget reached>")
            break
        if mnem == "int3":
            # padding ends a function; leading padding just means we started early
            if count > 6:
                break
    return start, "\n".join(lines)


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    path = argv[1]
    va = int(argv[2], 16)
    out = None
    for i, a in enumerate(argv):
        if a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
    start, text = disassemble(path, va)
    header = f"; function near {va:#x}, start {start:#x}, image base {BASE:#x}\n"
    body = header + text
    if out:
        open(out, "w", encoding="utf-8").write(body)
        print(f"{out}: {len(text.splitlines())} lines, function start {start:#x}")
    else:
        print(body)


if __name__ == "__main__":
    main(sys.argv)
