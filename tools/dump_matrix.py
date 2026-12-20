#!/usr/bin/env python3
"""Static analyser for the Matrix external (newv3uimatrixwithpatch_*).

Matrix ships as a small launcher (newuiv3.exe, 36 KB) plus an encrypted
payload (version.dat, ~19 MB). This tool decodes the payload in place and
rebuilds a loadable PE, then extracts the parts that map the cheat:

  * version.dat  ->  matrix.exe   (XOR: key = (i & 0xFF) ^ 0x3F)
  * strings.txt      every ASCII string with its RVA and VA
  * native_api.txt   the (struct ptr, name ptr) registration table that
                     exposes `Brain.*` / `rbx.luau` methods to Luau

Nothing is written to the analysed directory; output goes to --out.

Usage:
    python tools/dump_matrix.py
    python tools/dump_matrix.py --src "C:/path/to/newv3uimatrix..." --out matrix_live
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

DEFAULT_SRC = Path(r"C:/Users/janos/Downloads/newv3uimatrixwithpatch_1786513862")
XOR_CONST = 0x3F


# --------------------------------------------------------------------------
# decryption
# --------------------------------------------------------------------------

def decode_payload(raw: bytes) -> bytes:
    """version.dat is XORed with ((index & 0xFF) ^ 0x3F).

    Verified on this build: byte 0 -> 'M', byte 1 -> 'Z', byte 2 -> 0x90 and
    the result parses as a PE32+ image with eight sections.
    """
    return bytes(b ^ ((i & 0xFF) ^ XOR_CONST) for i, b in enumerate(raw))


# --------------------------------------------------------------------------
# PE
# --------------------------------------------------------------------------

class PE:
    def __init__(self, data: bytes):
        self.data = data
        if data[:2] != b"MZ":
            raise ValueError("not an MZ image after decode")
        e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
        if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
            raise ValueError("no PE signature")
        self.e_lfanew = e_lfanew
        (machine, nsec, _ts, _psym, _nsym, optsz, _chars) = struct.unpack_from(
            "<HHIIIHH", data, e_lfanew + 4)
        self.machine = machine
        self.nsec = nsec
        opt = e_lfanew + 24
        self.opt = opt
        magic = struct.unpack_from("<H", data, opt)[0]
        self.is64 = magic == 0x20B
        if not self.is64:
            raise ValueError(f"unexpected optional header magic {magic:#x}")
        self.entry = struct.unpack_from("<I", data, opt + 16)[0]
        self.image_base = struct.unpack_from("<Q", data, opt + 24)[0]
        self.image_size = struct.unpack_from("<I", data, opt + 56)[0]
        self.num_dirs = struct.unpack_from("<I", data, opt + 108)[0]
        self.dirs_off = opt + 112

        self.sections = []  # (name, rva, vsize, rawptr, rawsize, chars)
        off = e_lfanew + 24 + optsz
        for i in range(nsec):
            nm, vs, va, rs, ra = struct.unpack_from("<8sIIII", data, off + i * 40)
            ch = struct.unpack_from("<I", data, off + i * 40 + 36)[0]
            self.sections.append(
                (nm.rstrip(b"\0").decode("latin1"), va, vs, ra, rs, ch))

    def dir(self, index: int) -> tuple[int, int]:
        if index >= self.num_dirs:
            return (0, 0)
        return struct.unpack_from("<II", self.data, self.dirs_off + index * 8)

    def rva_to_off(self, rva: int) -> int | None:
        for _nm, va, vs, ra, rs, _ch in self.sections:
            if va <= rva < va + max(vs, rs):
                delta = rva - va
                if delta >= rs:      # virtual-only tail (BSS-like)
                    return None
                return ra + delta
        return None

    def va_to_off(self, va: int) -> int | None:
        if not (self.image_base <= va < self.image_base + self.image_size):
            return None
        return self.rva_to_off(va - self.image_base)

    def read_va(self, va: int, n: int) -> bytes | None:
        off = self.va_to_off(va)
        if off is None or off + n > len(self.data):
            return None
        return self.data[off:off + n]

    def cstr_at_va(self, va: int, maxlen: int = 200) -> str | None:
        """Read a C string at an image VA.

        The decoded section table declares `.rdata` one byte higher than the
        bytes actually sit (VirtualAddress 0xa4005b instead of ...5a), so a
        pointer to a name lands on its second character. Both alignments are
        therefore tried, and only a candidate that begins at a real string
        start (letters/underscore preceded by a non-printable byte) is kept.
        """
        base = self.va_to_off(va)
        if base is None:
            return None
        for off in (base, base - 1, base + 1):
            if off <= 0 or off >= len(self.data):
                continue
            prev = self.data[off - 1]
            if prev >= 0x20:
                continue          # mid-string, not a start
            head = self.data[off]
            if not (chr(head).isalpha() or head == 0x5F):
                continue
            end = self.data.find(b"\0", off, off + maxlen)
            if end < 0 or end == off:
                continue
            raw = self.data[off:end]
            if any(c < 0x20 or c > 0x7E for c in raw):
                continue
            return raw.decode("ascii")
        return None


# --------------------------------------------------------------------------
# extraction
# --------------------------------------------------------------------------

STRING_RE = re.compile(rb"[\x20-\x7e]{4,}")


def dump_strings(pe: PE, out_path: Path) -> int:
    lines = []
    for m in STRING_RE.finditer(pe.data):
        off = m.start()
        # map back to RVA by section
        for nm, va, vs, ra, rs, _ch in pe.sections:
            if ra <= off < ra + rs:
                rva = va + (off - ra)
                lines.append(f"{pe.image_base + rva:016x} rva={rva:08x} {nm} "
                             f"{m.group().decode('ascii')}")
                break
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return len(lines)


def find_api_table(pe: PE) -> list[tuple[int, int, str]]:
    """Locate the (struct ptr, name ptr) registration arrays.

    Each entry is 16 bytes: a pointer into the method-struct array followed by
    a pointer to the method name. Both are image VAs (base 0x180000000).
    """
    data = pe.data
    lo, hi = 0, len(data) - 16
    entries: dict[int, str] = {}
    for off in range(lo, hi, 8):
        second = struct.unpack_from("<Q", data, off + 8)[0]
        if not (pe.image_base <= second < pe.image_base + pe.image_size):
            continue
        first = struct.unpack_from("<Q", data, off)[0]
        if not (pe.image_base <= first < pe.image_base + pe.image_size):
            continue
        name = pe.cstr_at_va(second)
        if not name or not (4 <= len(name) <= 64):
            continue
        # Method names here are dotted (`Brain.moveTo`) or CamelCase
        # (`SetSilent`). Single letters and lowercase fragments come from
        # unrelated string tables and are skipped.
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_.]*", name):
            continue
        if "." not in name and not (name[0].isupper() and len(name) >= 5):
            continue
        entries[off] = name
    return [(off, struct.unpack_from("<Q", data, off)[0], nm)
            for off, nm in sorted(entries.items())]


def find_embedded_pe(data: bytes) -> list[tuple[int, PE]]:
    """Locate nested PE images (the kernel driver lives inside .rdata)."""
    found = []
    for m in re.finditer(rb"MZ", data):
        off = m.start()
        if off + 0x40 > len(data):
            break
        e = struct.unpack_from("<I", data, off + 0x3C)[0]
        if not (0 < e < 0x1000):
            continue
        if data[off + e:off + e + 4] != b"PE\0\0":
            continue
        try:
            found.append((off, PE(data[off:])))
        except (ValueError, struct.error):
            continue
    return found


def describe_embedded(data: bytes, out_dir: Path) -> None:
    for off, sub in find_embedded_pe(data):
        if off == 0:
            continue
        # Name it after the first informative string, else by offset.
        sample = data[off:off + 0x8000]
        label = "module"
        if b"Nal Windows Driver" in sample:
            label = "Nal"
        path = out_dir / f"{label}_{off:x}.bin"
        path.write_bytes(data[off:off + sub.image_size])
        print(f"embedded  {path}  base={sub.image_base:#x} "
              f"size={sub.image_size:#x} entry={sub.entry:#x}")
        for nm, va, vs, ra, rs, ch in sub.sections:
            print(f"    {nm:10s} rva={va:#08x} vsize={vs:#08x} "
                  f"raw={ra:#08x} rawsize={rs:#08x} chars={ch:#08x}")
        dlls = [m.group().decode("latin1")
                for m in re.finditer(rb"[A-Za-z0-9_]+\.(?:exe|dll)", sample)]
        if dlls:
            uniq = []
            for d in dlls:
                if d.lower() not in [u.lower() for u in uniq]:
                    uniq.append(d)
            print(f"    imports: {', '.join(uniq)}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--src", type=Path, default=DEFAULT_SRC)
    ap.add_argument("--out", type=Path, default=Path("matrix_live"))
    args = ap.parse_args()

    payload = args.src / "version.dat"
    if not payload.is_file():
        print(f"payload not found: {payload}", file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)

    raw = payload.read_bytes()
    dec = decode_payload(raw)
    pe = PE(dec)

    exe_path = args.out / "matrix.exe"
    exe_path.write_bytes(dec)
    print(f"payload   {len(raw)} bytes -> {exe_path} ({len(dec)} bytes)")
    print(f"image     base {pe.image_base:#x} size {pe.image_size:#x} "
          f"entry RVA {pe.entry:#x} machine {pe.machine:#x}")
    for nm, va, vs, ra, rs, ch in pe.sections:
        print(f"  {nm:10s} rva={va:#010x} vsize={vs:#010x} "
              f"raw={ra:#010x} rawsize={rs:#010x} chars={ch:#010x}")

    n = dump_strings(pe, args.out / "strings.txt")
    print(f"strings   {n} -> {args.out / 'strings.txt'}")

    api = find_api_table(pe)
    api_path = args.out / "native_api.txt"
    with api_path.open("w", encoding="utf-8") as f:
        for off, struct_va, name in api:
            f.write(f"{off:08x} struct={struct_va:016x} {name}\n")
    print(f"api       {len(api)} entries -> {api_path}")

    describe_embedded(dec, args.out)

    # The Luau-facing names are what matters; print them grouped.
    methods = [e for e in api if "." in e[2]]
    if methods:
        print("\nDotted (namespace) methods:")
        for off, struct_va, name in methods:
            print(f"  {name:24s} struct={struct_va:#x} table_off={off:#x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
