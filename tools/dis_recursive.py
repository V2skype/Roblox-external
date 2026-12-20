"""Recursive-descent listing for the rebuilt Matcha image.

`dis_matcha.py` disassembles linearly from a start address. That is fine for a clean
compiler output, but a single wrong boundary - a call whose target is a thunk, an inline
constant, a byte the protector left over - makes everything after it decode as plausible
nonsense (`cmpsb`, `and al, 0x8c`). I hit exactly that at `0x140108e4e`, where four junk
bytes sit between a real `or` and a real `jne`, and the linear listing hid the join.

This tool follows the control flow instead: it starts at an entry point, decodes, and
enqueues every direct branch and fall-through target. Bytes that no path reaches are
reported as a gap rather than being shown as instructions, so a listing never claims a
decode it cannot back up.

    python tools/dis_recursive.py matcha_live/app.exe.rebuilt.exe 0x140108bc0 --out f.asm

Same inputs as dis_matcha.py: the file produced by dump_matcha.py, base 0x140000000.
"""
import heapq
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


def rva2off(secs, rva):
    for s in secs:
        if s["va"] <= rva < s["va"] + s["vsz"] and s["raw"]:
            return s["raw"] + (rva - s["va"])
    return None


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


def disassemble(path, entry, limit=6000):
    d, secs = load_pe(path)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = False  # undecodable bytes must show up as a gap, not as ".byte"

    seen = {}       # address -> (size, text)
    queue = [(entry, "entry")]
    order = []
    while queue and len(seen) < limit:
        addr, why = queue.pop(0)
        if addr in seen:
            continue
        off = rva2off(secs, addr - BASE)
        if off is None:
            continue
        for ins in md.disasm(d[off:off + 32], addr, count=1):
            break
        else:
            # Nothing decodes here: record the gap and move on.
            seen[addr] = (0, None)
            continue

        mnem, op = ins.mnemonic, ins.op_str
        note = ""
        if "rip" in op:
            try:
                for opnd in ins.operands:
                    if opnd.type == capstone.x86.X86_OP_MEM and opnd.mem.base == capstone.x86.X86_REG_RIP:
                        target = ins.address + ins.size + opnd.mem.disp
                        s = cstr(d, rva2off(secs, target - BASE))
                        note = f'  ; "{s}"' if s else f"  ; {target:#x}"
            except capstone.CsError:
                pass
        text = f"{ins.address:#012x}  {ins.bytes.hex().ljust(24)} {mnem} {op}{note}"
        seen[addr] = (ins.size, text)
        order.append(text)

        fall = ins.address + ins.size
        if mnem in ("ret", "jmp", "int3") and not (mnem == "jmp" and op.startswith("0x")):
            continue  # no fall-through past a return or an indirect jump
        if mnem == "jmp" and op.startswith("0x"):
            queue.append((int(op, 16), "jmp"))
            continue
        if mnem.startswith("j") and op.startswith("0x"):
            queue.append((int(op, 16), "jcc"))
        elif mnem == "call" and op.startswith("0x"):
            pass  # follow calls later if asked; the callee is its own listing
        queue.append((fall, "fall"))

    # Anything inside the covered span that no path reached is reported, not invented.
    if not seen:
        return [], 0
    lo, hi = min(seen), max(seen)
    reached = set()
    for addr, (size, _) in seen.items():
        for i in range(size):
            reached.add(addr + i)
    gaps = []
    cursor = lo
    while cursor < hi:
        if cursor not in reached:
            start = cursor
            while cursor < hi and cursor not in reached:
                cursor += 1
            gaps.append((start, cursor - start))
        else:
            cursor += 1

    # Discovery order jumps between branches; a listing has to read top-down.
    lines = sorted(order, key=lambda text: int(text.split()[0], 16))
    for start, size in gaps:
        lines.append(f"{start:#012x}  <{size} byte(s) reached by no path - data or junk>")
    lines.sort(key=lambda text: int(text.split()[0], 16))
    return lines, len(gaps)


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    path, entry = argv[1], int(argv[2], 16)
    out = None
    for i, a in enumerate(argv):
        if a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
    lines, gaps = disassemble(path, entry)
    header = f"; recursive listing from {entry:#x}, image base {BASE:#x}, {gaps} gap(s)\n"
    body = header + "\n".join(lines)
    if out:
        open(out, "w", encoding="utf-8").write(body)
        print(f"{out}: {len(lines)} lines, {gaps} gap(s)")
    else:
        print(body)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
