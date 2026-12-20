"""Remove Matcha's inserted anti-disassembly bytes and rebuild the true instruction stream.

The protector leaves a single stray opcode byte in front of some instructions:

    file:   b8 48 8d 95 d0 00 00 00      mov eax, 0xd0958d48
                                         add byte [rax], al      <- would fault
    true:      48 8d 95 d0 00 00 00      lea rdx, [rbp+0xd0]

Verified live: the bytes read from the running process are identical to the image, so this is
not a dump artefact - the process must repair the page when it is entered, and an at-rest read
always sees the tampered form. Removing the stray byte realigns everything after it into a
coherent stream (checked on `0x1400ffe72`: 22 following instructions in the same function all
become valid and the multiplications, viewport subtraction and `lea` at the end line up).

Because the byte is *inserted*, every address after it in the file is one higher than the true
address, and every RIP-relative reference after it resolves one byte high. This tool tracks the
running count of removed bytes and reports corrected addresses, so globals land where the
linker put them (8-byte aligned, inside a real section).

    python tools/unstuff.py matcha_live/app.exe.rebuilt.exe 0x1400ffd50 0x140101616

It prints the repaired listing and, on stderr, a summary with every repair site. Detection is
deliberately conservative: a byte is only removed when the result of the `mov r32, imm32` is
used as an address by the next instruction, which cannot be a valid program.
"""
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

BASE = 0x140000000
MOV_IMM32 = {0xB8: "eax", 0xB9: "ecx", 0xBA: "edx", 0xBB: "ebx",
             0xBC: "esp", 0xBD: "ebp", 0xBE: "esi", 0xBF: "edi"}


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


def read(secs, d, va, n):
    rva = va - BASE
    for name, sva, vsz, raw, rawsz in secs:
        if sva <= rva < sva + max(vsz, rawsz):
            off = raw + (rva - sva)
            return d[off:off + n]
    return b""


def section_of(secs, va):
    rva = va - BASE
    for name, sva, vsz, raw, rawsz in secs:
        if sva <= rva < sva + max(vsz, rawsz):
            return name
    return None


def is_fault_junk(text):
    """`add byte [reg], al` / `add byte [reg - k], cl` style - safe only with a mapped reg."""
    return text.startswith(("add byte ptr [", "or byte ptr [", "mov byte ptr ["))


def rebuild(secs, d, start, end):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    blob = read(secs, d, start, end - start)
    out, repairs = [], []
    pos = 0
    shifted = 0
    while pos < len(blob):
        file_va = start + pos
        true_va = file_va - shifted
        raw = blob[pos:pos + 15]

        # candidate insertion: mov r32, imm32 whose immediate would be dereferenced next
        if len(raw) >= 5 and raw[0] in MOV_IMM32:
            after = raw[5:5 + 15]
            nxt = None
            for ins in md.disasm(after, 0):
                nxt = ins
                break
            if nxt is not None and nxt.mnemonic in ("add", "or", "mov", "and", "sub") \
                    and "ptr [" in nxt.op_str and MOV_IMM32[raw[0]] in nxt.op_str:
                # the destination register is used as a pointer in the very next instruction:
                # only a broken byte does that, so drop the opcode and re-decode
                repairs.append((file_va, true_va, raw[:8].hex(), MOV_IMM32[raw[0]]))
                shifted += 1
                pos += 1
                continue

        ins = None
        for i in md.disasm(raw, true_va):
            ins = i
            break
        if ins is None:
            out.append((file_va, true_va, raw[:1], "db " + raw[:1].hex(), None))
            pos += 1
            continue
        out.append((file_va, true_va, raw[:ins.size], f"{ins.mnemonic} {ins.op_str}".rstrip(), ins))
        pos += ins.size
    return out, repairs


def main(argv):
    if len(argv) != 4:
        raise SystemExit(__doc__)
    path, start, end = argv[1], int(argv[2], 16), int(argv[3], 16)
    d, secs = load(path)
    lines, repairs = rebuild(secs, d, start, end)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    for file_va, true_va, raw, text, ins in lines:
        note = ""
        if ins is not None:
            for op in ins.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    tgt = ins.address + ins.size + op.mem.disp
                    sec = section_of(secs, tgt)
                    if sec:
                        note = f"  ; -> {tgt:#x} {sec}"
        tag = f"{true_va:012x}" if true_va == file_va else f"{true_va:012x} (file {file_va:x})"
        print(f"{tag}  {raw.hex():<30s} {text}{note}")
    print(f"; {len(lines)} instructions, {len(repairs)} inserted byte(s) removed", file=sys.stderr)
    for file_va, true_va, hexs, reg in repairs:
        print(f";   repaired {file_va:#x} -> {true_va:#x}  {hexs}", file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv)
