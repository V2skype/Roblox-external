"""Profile functions inside the rebuilt Matcha image.

For every address given, this walks the function linearly (the protector leaves valid
`jmp +0` decoys between real instructions, so linear decoding works), then reports:

  * the byte range it actually covered,
  * every direct call target,
  * every RIP-relative data reference, with a string preview when the target holds one,
  * whether the walk ended on a `ret` (a clean end) or ran into something odd.

    python tools/fn_profile.py matcha_live/app.exe.rebuilt.exe 0x1400ff500 0x1400ffbb0

It is a map-making tool, not a decompiler: it tells you what a function touches so the
listing can be read with a purpose instead of from the top.
"""
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

BASE = 0x140000000


class Image:
    def __init__(self, path):
        self.d = open(path, "rb").read()
        e = struct.unpack_from("<I", self.d, 0x3C)[0]
        n = struct.unpack_from("<H", self.d, e + 6)[0]
        optsz = struct.unpack_from("<H", self.d, e + 20)[0]
        sec = e + 24 + optsz
        self.secs = []
        for i in range(n):
            h = sec + i * 40
            name = self.d[h:h + 8].rstrip(b"\0").decode("latin1")
            vsz, va, rawsz, raw = struct.unpack_from("<IIII", self.d, h + 8)
            self.secs.append((name, va, vsz, raw, rawsz))

    def section_of(self, va):
        rva = va - BASE
        for name, sva, vsz, raw, rawsz in self.secs:
            if sva <= rva < sva + max(vsz, rawsz):
                return name
        return None

    def read(self, va, n):
        rva = va - BASE
        for name, sva, vsz, raw, rawsz in self.secs:
            if sva <= rva < sva + max(vsz, rawsz):
                off = raw + (rva - sva)
                return self.d[off:off + n]
        return None

    def cstr(self, va, limit=64):
        b = self.read(va, limit)
        if not b:
            return None
        end = b.find(b"\0")
        if end <= 0:
            return None
        s = b[:end]
        if all(32 <= c < 127 for c in s):
            return s.decode("ascii")
        # UTF-16LE?
        if len(s) >= 4 and s[1] == 0:
            try:
                t = s.decode("utf-16-le")
                if all(32 <= ord(c) < 127 for c in t):
                    return t
            except UnicodeDecodeError:
                pass
        return None


def profile(img, start, max_bytes=0x4000):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = False
    code = img.read(start, max_bytes)
    if not code:
        return None
    calls, data, end = [], [], None
    size = 0
    for ins in md.disasm(code, start):
        size += ins.size
        try:
            ops = ins.operands
        except capstone.CsError:
            continue
        for op in ops:
            if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                data.append((ins.address, ins.mnemonic + " " + ins.op_str,
                             ins.address + ins.size + op.mem.disp))
            elif op.type == capstone.x86.X86_OP_IMM and ins.mnemonic in ("call", "jmp"):
                if ins.mnemonic == "call":
                    calls.append((ins.address, op.imm))
        if ins.mnemonic == "ret":
            end = ins.address
            break
        if size > max_bytes - 16:
            break
    # dedupe data refs, keep first instruction that touched each address
    seen = {}
    for addr, text, target in data:
        seen.setdefault(target, (addr, text))
    return {
        "start": start,
        "size": size,
        "end": end,
        "section": img.section_of(start),
        "calls": sorted(set(c for _, c in calls)),
        "data": seen,
    }


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    img = Image(argv[1])
    for a in argv[2:]:
        start = int(a, 16)
        p = profile(img, start)
        if not p:
            print(f"{a}: unreadable")
            continue
        print(f"\n=== {start:#x} ({p['section']}) size={p['size']:#x} "
              f"end={'ret@%#x' % p['end'] if p['end'] else 'no ret in window'}")
        print(f"  calls: {len(p['calls'])}")
        for c in p["calls"]:
            print(f"    {c:#x}")
        print(f"  data refs: {len(p['data'])}")
        for target, (addr, text) in sorted(p["data"].items()):
            s = img.cstr(target)
            note = f'  "{s}"' if s else ""
            print(f"    {target:#x}{note}   (from {addr:#x}: {text})")


if __name__ == "__main__":
    main(sys.argv)
