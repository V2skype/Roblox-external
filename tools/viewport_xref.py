"""Find client code that references the camera viewport fields.

Answers one question on this build: is `Camera+0x284` (the packed int16 pair this tool writes)
read by the client at all, and is it read next to the float viewport size at `+0x2C4` - i.e. is it
the field a screen ray is built from? A field nothing reads cannot redirect a shot, whatever value
is written into it.

The scan looks for references with disp32 == offset (any base register) by decoding the bytes just
before each occurrence of the displacement, which keeps it fast on a 100 MB .text.

    python tools/viewport_xref.py [exe] [offset ...]
    python tools/viewport_xref.py --around <rva-hex> [bytes]
"""

import struct
import sys

import capstone

DEFAULT_EXE = (r"C:\Users\janos\AppData\Local\Bloxstrap\Versions"
               r"\version-70bb79661b974de9\RobloxPlayerBeta.exe")
DEFAULT_OFFSETS = (0x284, 0x2C4, 0x2AC, 0xC0)

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
MD.detail = True


def sections(data):
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[e_lfanew:e_lfanew + 4] == b"PE\0\0"
    coff = e_lfanew + 4
    nsections = struct.unpack_from("<H", data, coff + 2)[0]
    optsize = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    base = struct.unpack_from("<Q", data, opt + 24)[0]
    sect = opt + optsize
    out = []
    for i in range(nsections):
        off = sect + i * 40
        name = data[off:off + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        out.append((name, vaddr, vsize, rawptr, rawsize))
    return base, out


def refs(text, text_rva, disp):
    """RVAs of instructions whose memory operand uses `disp`."""
    pat = struct.pack("<I", disp)
    hits = []
    pos = text.find(pat)
    while pos != -1:
        for start in range(max(pos - 8, 0), pos):
            chunk = text[start:pos + 4]
            try:
                ins = next(MD.disasm(chunk, text_rva + start, 1))
            except StopIteration:
                continue
            if ins.address + ins.size != text_rva + pos + 4:
                continue
            for op in ins.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.disp == disp:
                    hits.append((ins.address, ins.mnemonic, ins.op_str))
                    break
            if hits and hits[-1][0] == text_rva + start:
                break
        pos = text.find(pat, pos + 1)
    # dedupe, keep order
    seen = set()
    out = []
    for rva, mn, ops in hits:
        if rva in seen:
            continue
        seen.add(rva)
        out.append((rva, mn, ops))
    return out


def clusters(rvas, gap=0x600):
    groups = []
    for rva in sorted(rvas):
        if groups and rva - groups[-1][-1] <= gap:
            groups[-1].append(rva)
        else:
            groups.append([rva])
    return groups


def main():
    args = sys.argv[1:]
    exe = DEFAULT_EXE
    if args and not args[0].startswith("--") and not args[0].startswith("0x"):
        exe = args.pop(0)
    data = open(exe, "rb").read()
    image_base, sects = sections(data)
    text = next(s for s in sects if s[0] == ".text")
    name, vaddr, vsize, rawptr, rawsize = text
    blob = data[rawptr:rawptr + rawsize]
    print(f"{exe}\nimage base 0x{image_base:X}  .text rva 0x{vaddr:X} size 0x{rawsize:X}")

    wanted = [int(a, 16) for a in args] if args else list(DEFAULT_OFFSETS)
    per = {}
    for disp in wanted:
        found = refs(blob, vaddr, disp)
        per[disp] = found
        print(f"\n=== +0x{disp:X}: {len(found)} read/write sites")
        for rva, mn, ops in found[:40]:
            print(f"  0x{rva:X}  {mn} {ops}")
        if len(found) > 40:
            print(f"  ... {len(found) - 40} more")
        for group in clusters([r for r, _, _ in found])[:12]:
            span = group[-1] - group[0]
            print(f"  cluster 0x{group[0]:X}-0x{group[-1]:X} ({len(group)} sites, span 0x{span:X})")

    # Pairs of offsets referenced inside one small window are the interesting ones.
    print("\n=== sites of two different offsets within 0x200 bytes")
    flat = [(rva, disp) for disp, found in per.items() for rva, _, _ in found]
    flat.sort()
    for i, (rva, disp) in enumerate(flat):
        for rva2, disp2 in flat[i + 1:]:
            if rva2 - rva > 0x200:
                break
            if disp2 != disp:
                print(f"  0x{rva:X} (+0x{disp:X})  <->  0x{rva2:X} (+0x{disp2:X})  delta 0x{rva2 - rva:X}")


if __name__ == "__main__":
    main()
