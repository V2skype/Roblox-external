#!/usr/bin/env python3
"""Carve Lua/Luau sources out of a flat memory dump (see tools/proc_dump.py).

Cheats that inject Luau keep the source of their modules in the target's heap as
plain text. This walks the dump, keeps runs of `printable + whitespace` bytes that
look like Lua, and writes every run to its own file plus a manifest with the VA.

    python tools/carve_lua.py matrix_live2/proc/dump.bin matrix_live2/proc/map.txt \
        --out matrix_live2/scripts

Output:
    <out>/NNN_<name>.lua   one file per carved run
    <out>/manifest.txt     "index  va  size  lines  name  indicators"
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ALLOWED = set(range(0x20, 0x7F)) | {0x09, 0x0A, 0x0D}
LUA_HINTS = (b"local ", b"function ", b"end\n", b"end\r\n", b"--", b"return ",
             b"assert(", b"pcall(", b"table.", b"math.", b"game.")


def load_map(path: Path):
    rows = []
    for line in path.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        rows.append((int(parts[0], 16), int(parts[1], 16), int(parts[2], 16)))
    return rows


def va_of(rows, offset: int):
    for foff, size, base in rows:
        if foff <= offset < foff + size:
            return base + (offset - foff)
    return None


def runs(blob: bytes, min_len: int):
    start = None
    for i, b in enumerate(blob):
        ok = b in ALLOWED
        if ok and start is None:
            start = i
        elif not ok and start is not None:
            if i - start >= min_len:
                yield start, blob[start:i]
            start = None
    if start is not None and len(blob) - start >= min_len:
        yield start, blob[start:]


def lua_score(text: bytes) -> int:
    return sum(text.count(h) for h in LUA_HINTS)


def guess_name(text: str, index: int) -> str:
    first = text.splitlines()[0].strip() if text.splitlines() else ""
    m = re.match(r"^--\s*([\w./ -]{3,60})", first)
    if m:
        return re.sub(r"[^\w.-]+", "_", m.group(1)).strip("_")[:60]
    m = re.search(r"function\s+([A-Za-z_][\w.:]*)", text)
    if m:
        return re.sub(r"[^\w.-]+", "_", m.group(1))[:60]
    return f"blob{index:03d}"


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump", type=Path)
    ap.add_argument("map", type=Path)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--min-len", type=int, default=600)
    ap.add_argument("--min-score", type=int, default=6,
                    help="number of Lua hint substrings required (default 6)")
    ap.add_argument("--min-lines", type=int, default=12)
    args = ap.parse_args(argv[1:])

    rows = load_map(args.map)
    blob = args.dump.read_bytes()
    args.out.mkdir(parents=True, exist_ok=True)

    kept = 0
    with open(args.out / "manifest.txt", "w", encoding="utf-8") as man:
        for off, raw in runs(blob, args.min_len):
            score = lua_score(raw)
            if score < args.min_score:
                continue
            text = raw.decode("utf-8", "replace")
            lines = text.count("\n") + 1
            if lines < args.min_lines:
                continue
            va = va_of(rows, off)
            name = guess_name(text, kept)
            fname = f"{kept:03d}_{name}.lua"
            (args.out / fname).write_text(text, encoding="utf-8")
            man.write(f"{kept:03d} {va:#018x} {len(raw):#08x} {lines:5d} "
                      f"{fname} score={score}\n")
            kept += 1
    print(f"{kept} script(s) -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
