"""Print crash reason, disassemble the faulting code and dump the crashing stack.

Usage: python tools/dmp_inspect.py <file.dmp> [disasm-bytes]

Reads the exception stream, module list and the MemoryListStream (which holds
already-decrypted runtime pages), then disassembles the faulting instruction
from the dump itself. Roblox's .text is encrypted on disk by Hyperion, so the
dump is the only place the live code is readable.
"""
import struct
import sys

import capstone

SEP = chr(92)


def module_name(path):
    return path.split(SEP)[-1]


def load(path):
    data = open(path, "rb").read()
    _, _, nstreams, dirrva = struct.unpack_from("<IIII", data, 0)
    dirs = [struct.unpack_from("<III", data, dirrva + i * 12) for i in range(nstreams)]
    streams = {ty: (size, off) for ty, size, off in dirs}

    def rstr(rva):
        length = struct.unpack_from("<I", data, rva)[0]
        return data[rva + 4 : rva + 4 + length].decode("utf-16le", errors="replace")

    modules = []
    _size, modoff = streams[4]
    for i in range(struct.unpack_from("<I", data, modoff)[0]):
        off = modoff + 4 + i * 108
        base, size, _chk, _ts, namerva = struct.unpack_from("<QIIII", data, off)
        modules.append((base, size, module_name(rstr(namerva))))

    ranges = []
    _size, memoff = streams.get(5, (0, 0))
    if memoff:
        count = struct.unpack_from("<I", data, memoff)[0]
        for i in range(count):
            off = memoff + 4 + i * 16
            start, dsize, drva = struct.unpack_from("<QII", data, off)
            ranges.append((start, dsize, drva))
    return data, streams, modules, ranges


def main():
    path = sys.argv[1]
    disasm_bytes = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x180
    data, streams, modules, ranges = load(path)

    def where(address):
        for base, size, name in modules:
            if base <= address < base + size:
                return "%s+0x%X" % (name, address - base)
        return "0x%X (not in a module)"

    def readmem(begin, length):
        for start, dsize, drva in ranges:
            if start <= begin and begin + length <= start + dsize:
                return data[drva + (begin - start) : drva + (begin - start) + length]
        # Fall back to stitching adjacent ranges byte by byte would hide holes; return a
        # padded buffer with the readable bytes instead.
        out = bytearray(b"\x00" * length)
        got = False
        for start, dsize, drva in ranges:
            lo = max(begin, start)
            hi = min(begin + length, start + dsize)
            if lo < hi:
                out[lo - begin : hi - begin] = data[drva + (lo - start) : drva + (hi - start)]
                got = True
        return bytes(out) if got else None

    _size, exoff = streams[6]
    tid = struct.unpack_from("<I", data, exoff)[0]
    code = struct.unpack_from("<I", data, exoff + 8)[0]
    addr = struct.unpack_from("<Q", data, exoff + 24)[0]
    nparam = struct.unpack_from("<I", data, exoff + 32)[0]
    params = [struct.unpack_from("<Q", data, exoff + 40 + i * 8)[0] for i in range(min(nparam, 15))]

    print("exception : 0x%08X  thread %d" % (code, tid))
    print("fault insn: %s" % where(addr))
    print("parameters: %s" % ", ".join(where(p) if p > 0x10000 else "0x%X" % p for p in params))
    if code == 0xC0000005 and len(params) >= 2:
        kind = {0: "read", 1: "write", 8: "execute"}.get(params[0], "?")
        target = params[1]
        print("access    : %s at %s" % (kind, where(target) if target > 0x10000 else "0x%X" % target))

    # Thread list: stack bounds of the faulting thread.
    _size, toff = streams[3]
    threads = struct.unpack_from("<I", data, toff)[0]
    stack = None
    for i in range(threads):
        off = toff + 4 + i * 48
        ttid = struct.unpack_from("<I", data, off)[0]
        sstart = struct.unpack_from("<Q", data, off + 24)[0]
        ssize = struct.unpack_from("<I", data, off + 32)[0]
        if ttid == tid:
            stack = (sstart, ssize)

    # Disassemble from the dump: start 64 bytes before the likely instruction start so the
    # decoder can be aligned on a real boundary, then keep the instructions that lead to the
    # fault address.
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    window_start = addr - 0x40
    code_bytes = readmem(window_start, 0x40 + disasm_bytes)
    if code_bytes is None:
        print("code      : not present in the dump")
    else:
        print("code      : from %s" % where(window_start))
        for insn in md.disasm(code_bytes, window_start):
            marker = "  <== FAULT" if insn.address <= addr < insn.address + insn.size else ""
            if insn.address > addr + disasm_bytes - 0x40:
                break
            print("  0x%X  %-24s %s %s%s" % (insn.address, insn.bytes.hex(), insn.mnemonic,
                                             insn.op_str, marker))

    if stack is None:
        return
    print("stack     : 0x%X (%d bytes)" % stack)
    mem = readmem(stack[0], stack[1])
    if mem is None:
        return
    seen = set()
    for off in range(0, len(mem) - 8, 8):
        value = struct.unpack_from("<Q", mem, off)[0]
        label = where(value)
        if "not in a module" in label:
            continue
        if any(skip in label.lower() for skip in ("ntdll", "kernelbase", "kernel32", "user32", "win32u")):
            continue
        if label in seen:
            continue
        seen.add(label)
        print("  %016X  %s" % (stack[0] + off, label))


if __name__ == "__main__":
    main()
