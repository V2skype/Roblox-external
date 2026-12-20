#!/usr/bin/env python3
"""Decrypt Matrix's per-string obfuscation.

Every UI label / API name in the module is stored twice: once as ciphertext and
once as a small decryptor thunk that XORs the ciphertext with a keystream
derived from a 48-bit per-string key. The keystream function is

    x = (i * 0x9E3779B1 + key) mod 2^64
    x ^= x >> 13
    x *= 0x5BD1E995
    x ^= x >> 15
    keystream[i] = x & 0xFF

verified on this build by round-tripping the `SetSilent`, `SetAim` and
`SetTrigger` entries back to their plaintext names.

Thunks look like:

    49 B8 <key qword>            movabs r8, key
    ...                          mov rcx, i ; xor edx, edx
    E8 <rel32>                   call 0x180013740        (keystream byte)

and the ciphertext is a 48-byte blob in `.rdata` (0x180A5B800..0x180A5D000).

    python tools/matrix_strdec.py --image matrix_live2/matrix_healed.exe --scan
    python tools/matrix_strdec.py --blob <hex48> --key 0x166d05f76ed
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MASK = (1 << 64) - 1
KS_FUNC = 0x180013740
BLOB_LO, BLOB_HI = 0x180A5B800, 0x180A5D000
BLOB_SIZE = 0x30


def keystream_byte(i: int, key: int) -> int:
    x = (i * 0x9E3779B1 + key) & MASK
    x ^= x >> 13
    x = (x * 0x5BD1E995) & MASK
    x ^= x >> 15
    return x & 0xFF


def decrypt(blob: bytes, key: int) -> bytes:
    return bytes(b ^ keystream_byte(i, key) for i, b in enumerate(blob))


def read_pe(path: Path):
    data = path.read_bytes()
    if data[:2] != b"MZ":
        raise SystemExit("not an MZ image")
    e = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, e + 6)[0]
    optsz = struct.unpack_from("<H", data, e + 20)[0]
    base = struct.unpack_from("<Q", data, e + 24 + 24)[0]
    secs = []
    hdr = e + 24 + optsz
    for i in range(nsec):
        h = hdr + i * 40
        name = data[h:h + 8].rstrip(b"\0").decode("latin-1")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", data, h + 8)
        secs.append({"name": name, "rva": va, "vsize": vsz,
                     "raw": raw, "rawsz": rawsz})
    return data, base, secs


def rva2off(secs, rva: int):
    for s in secs:
        if s["rva"] <= rva < s["rva"] + max(s["vsize"], s["rawsz"]):
            off = s["raw"] + (rva - s["rva"])
            if 0 <= off < (1 << 32):
                return off
    return None


def va2off(secs, base: int, va: int):
    return rva2off(secs, va - base)


def collect_keys(data: bytes, base: int, secs):
    """Find every `movabs r8, imm64` that feeds the keystream function."""
    text = None
    for s in secs:
        if s["name"] == ".text":
            text = s
            break
    if text is None:
        raise SystemExit(".text not found")
    blob = data[text["raw"]:text["raw"] + text["rawsz"]]
    keys = set()
    for i in range(len(blob) - 16):
        if blob[i] != 0x49 or blob[i + 1] != 0xB8:
            continue
        key = struct.unpack_from("<Q", blob, i + 2)[0]
        if key == 0 or key > 0xFFFFFFFFFFFF:
            continue
        window = blob[i:i + 40]
        for j in range(len(window) - 5):
            if window[j] != 0xE8:
                continue
            va = base + text["rva"] + i + j
            tgt = va + 5 + struct.unpack_from("<i", window, j + 1)[0]
            if tgt == KS_FUNC:
                keys.add(key)
                break
    return sorted(keys)


def collect_blobs(data: bytes, base: int, secs):
    blobs = {}
    va = BLOB_LO
    while va < BLOB_HI:
        off = va2off(secs, base, va)
        if off is None or off + BLOB_SIZE > len(data):
            va += BLOB_SIZE
            continue
        blobs[va] = data[off:off + BLOB_SIZE]
        va += BLOB_SIZE
    return blobs


def printable(pt: bytes, min_len: int) -> str | None:
    text = pt.split(b"\0")[0]
    if len(text) < min_len:
        return None
    if not all(32 <= c < 127 for c in text):
        return None
    return text.decode("latin1")


def key_of_function(data, base, secs, va: int):
    """Pull the 48-bit key out of a decryptor thunk."""
    off = va2off(secs, base, va)
    if off is None:
        return None
    body = data[off:off + 0x200]
    for i in range(len(body) - 10):
        if body[i] == 0x49 and body[i + 1] == 0xB8:  # movabs r8, imm64
            key = struct.unpack_from("<Q", body, i + 2)[0]
            if 0 < key <= 0xFFFFFFFFFFFF:
                return key
    return None

def scan_map(image: Path, mapfile: Path, min_len: int):
    """Decrypt using matrix_live2/api_map.txt (stub / name / decryptor / cipher).

    api_map.txt lines look like
        000180121999  SetAim  impl=00018016dfe0  aux=000180a5c3c0
    where `impl` is the decryptor thunk and `aux` its 48-byte ciphertext.
    """
    data, base, secs = read_pe(image)
    ok = bad = 0
    for line in mapfile.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) < 4 or not parts[0].startswith("000180"):
            continue
        if "=" not in parts[2] or "=" not in parts[3]:
            continue
        name = parts[1].lstrip("##")
        impl = int(parts[2].split("=", 1)[1], 16)
        aux = int(parts[3].split("=", 1)[1], 16)
        key = key_of_function(data, base, secs, impl)
        if key is None:
            continue
        blob = data[va2off(secs, base, aux):][:BLOB_SIZE]
        plain = decrypt(blob, key)
        text = printable(plain, min_len)
        if text == name:
            print(f"{aux:#012x} key={key:#014x} {text}")
            ok += 1
        else:
            bad += 1
            print(f"{aux:#012x} key={key:#014x} {text!r}  (row says {name!r})",
                  file=sys.stderr)
    print(f"# {ok} verified, {bad} mismatch", file=sys.stderr)
    return 0 if bad == 0 else 2


def scan(image: Path, min_len: int):
    data, base, secs = read_pe(image)
    keys = collect_keys(data, base, secs)
    blobs = collect_blobs(data, base, secs)
    print(f"{len(keys)} key(s), {len(blobs)} blob slot(s)", file=sys.stderr)
    found = 0
    for va, blob in sorted(blobs.items()):
        best = None
        for key in keys:
            text = printable(decrypt(blob, key), min_len)
            if text and (best is None or len(text) > len(best[1])):
                best = (key, text)
        if best:
            print(f"{va:#012x} key={best[0]:#014x} {best[1]}")
            found += 1
    print(f"# {found} decrypted", file=sys.stderr)
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", type=Path, default=Path("matrix_live2/matrix_healed.exe"))
    ap.add_argument("--scan", action="store_true",
                    help="decrypt every blob in the table and print name -> key")
    ap.add_argument("--map", type=Path,
                    help="decrypt using tools/api_map output (exact pairing, self-checking)")
    ap.add_argument("--blob", help="48-byte ciphertext as hex")
    ap.add_argument("--key", help="key for --blob, e.g. 0x166d05f76ed")
    ap.add_argument("--min-len", type=int, default=2)
    args = ap.parse_args(argv[1:])

    if args.blob and args.key:
        blob = bytes.fromhex(args.blob.replace(" ", ""))
        print(decrypt(blob, int(args.key, 16)).split(b"\0")[0].decode("latin1"))
        return 0
    if args.map:
        return scan_map(args.image, args.map, args.min_len)
    if args.scan:
        return scan(args.image, args.min_len)
    ap.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
