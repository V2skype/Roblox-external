"""Map an RVA in a PE file to a file offset and disassemble around it.

Usage: python tools/pe_disasm.py <exe> <rva-hex> [bytes-before] [bytes-after]
"""
import struct
import sys

import capstone


def pe_sections(data):
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[e_lfanew : e_lfanew + 4] == b"PE\0\0"
    coff = e_lfanew + 4
    nsections = struct.unpack_from("<H", data, coff + 2)[0]
    optsize = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    image_base = struct.unpack_from("<Q", data, opt + 24)[0]
    sect = opt + optsize
    sections = []
    for i in range(nsections):
        off = sect + i * 40
        name = data[off : off + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        sections.append((name, vaddr, vsize, rawptr, rawsize))
    return image_base, sections


def rva_to_offset(sections, rva):
    for name, vaddr, vsize, rawptr, rawsize in sections:
        if vaddr <= rva < vaddr + max(vsize, rawsize):
            return rawptr + (rva - vaddr), name
    return None, None


def main():
    path = sys.argv[1]
    rva = int(sys.argv[2], 16)
    before = int(sys.argv[3], 0) if len(sys.argv) > 3 else 96
    after = int(sys.argv[4], 0) if len(sys.argv) > 4 else 160
    data = open(path, "rb").read()
    image_base, sections = pe_sections(data)
    print("image base 0x%X, %d sections" % (image_base, len(sections)))
    offset, name = rva_to_offset(sections, rva)
    if offset is None:
        print("RVA not in any section")
        return
    start = max(0, offset - before)
    code = data[start : offset + after]
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    print("section %s, file offset 0x%X" % (name, offset))
    for insn in md.disasm(code, image_base + rva - (offset - start)):
        mark = "  <== FAULT" if insn.address == image_base + rva else ""
        print("  0x%X: %-24s %s%s" % (insn.address, insn.bytes.hex(), insn.mnemonic + " " + insn.op_str, mark))


if __name__ == "__main__":
    main()
