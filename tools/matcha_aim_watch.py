#!/usr/bin/env python3
"""Watch Matcha's live silent-aim write state and identify its target in Roblox.

The static reading of 0x1400fecb0 is now confirmed instruction by instruction: five inlined
blocks, each `if (enabled[i] && address[i] && handle) NtWriteVirtualMemory(handle, address[i],
&record, 0x30, &written)`, with enabled at 0x1409cad48+i*0x30, address at 0x1409cad40+i*0x30,
handle [0x1409d3a58], record 0x1409cae18.

The one input that only exists while the feature is aiming is [0x1409ccd38]: the silent-aim tick
itself stores it (0x140100a95 is the only writer in .text), and the consumer at 0x14209ee8a builds
its object lookup as `0x178 + [0x1409ccd38]` before calling 0x140098500 and writing a 0x24-byte
record at `object + 0xB0`. While the feature is idle that global measures 0, which is why a single
read is worthless and this tool polls instead.

It also classifies the Roblox page the five slots point at, so the report can say whether that is
a real engine field or a scratch allocation.

Read-only: OpenProcess(PROCESS_VM_READ), ReadProcessMemory, VirtualQueryEx. No writes, no patches,
no process control.

    python tools/matcha_aim_watch.py --seconds 120
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0])
from matcha_write_target import (APP_BASE, Proc, classify, enumerate_modules, find_pid, va)  # noqa: E402

MEM_COMMIT = 0x1000
PAGE_READWRITE = 0x04
PAGE_EXECUTE_READWRITE = 0x40


class MEMORY_BASIC_INFORMATION64(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_uint64), ("AllocationBase", ctypes.c_uint64),
                ("AllocationProtect", wt.DWORD), ("__alignment1", wt.DWORD),
                ("RegionSize", ctypes.c_uint64), ("State", wt.DWORD),
                ("Protect", wt.DWORD), ("Type", wt.DWORD), ("__alignment2", wt.DWORD)]


def query(proc: Proc, address: int) -> str:
    info = MEMORY_BASIC_INFORMATION64()
    got = ctypes.WinDLL("kernel32").VirtualQueryEx(
        proc.handle, ctypes.c_void_p(address), ctypes.byref(info), ctypes.sizeof(info))
    if not got:
        return "VirtualQueryEx failed"
    types = {0x10000: "MEM_PRIVATE", 0x20000: "MEM_MAPPED", 0x40000: "MEM_IMAGE"}
    prot = {0x01: "NOACCESS", 0x02: "R", 0x04: "RW", 0x08: "WC", 0x10: "X", 0x20: "RX",
            0x40: "RWX"}
    return (f"alloc=0x{info.AllocationBase:x} size=0x{info.RegionSize:x} "
            f"state={'COMMIT' if info.State == MEM_COMMIT else hex(info.State)} "
            f"type={types.get(info.Type, hex(info.Type))} "
            f"prot={prot.get(info.Protect, hex(info.Protect))}")


def record_summary(raw: bytes) -> str:
    if raw is None:
        return "unreadable"
    parts = []
    for i, name in enumerate(("P", "V", "A")):
        vec = struct.unpack("<3f", raw[i * 16:i * 16 + 12])
        flag = struct.unpack("<I", raw[i * 16 + 12:i * 16 + 16])[0]
        parts.append(f"{name}=({vec[0]:.3f},{vec[1]:.3f},{vec[2]:.3f})/{flag}")
    return "  ".join(parts)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--seconds", type=float, default=120.0)
    parser.add_argument("--interval", type=float, default=0.05)
    args = parser.parse_args()

    matcha_pid = find_pid("app.exe")
    roblox_pid = find_pid("RobloxPlayerBeta.exe")
    if not matcha_pid:
        print("app.exe is not running")
        return 1
    if not roblox_pid:
        print("RobloxPlayerBeta.exe is not running")
        return 1

    matcha = Proc(matcha_pid)
    matcha.modules = enumerate_modules(matcha)
    app = next((m for m in matcha.modules if m[0].lower() == "app.exe"), None)
    if app is None:
        print("app.exe module not found")
        return 1
    app_base = app[1]
    roblox = Proc(roblox_pid)
    roblox.modules = enumerate_modules(roblox)

    print(f"# Matcha pid {matcha_pid} base 0x{app_base:x}   Roblox pid {roblox_pid}")
    enabled = matcha.byte(va(app_base, 0x1409CB30E))
    gate = matcha.byte(va(app_base, 0x1409BF130))
    print(f"# silent enabled={enabled} gate={gate}   watching {args.seconds:.0f}s")

    slot_region = matcha.read(va(app_base, 0x1409CAD40), 5 * 0x30)
    slot_targets = []
    if slot_region:
        for i in range(5):
            block = slot_region[i * 0x30:(i + 1) * 0x30]
            address, flags = struct.unpack("<QQ", block[:16])
            on = flags & 0xFF
            slot_targets.append((address, on))
            print(f"# slot {i}: address=0x{address:x} enabled={on} "
                  f"roblox: {query(roblox, address)}")
    unique: list[int] = []
    if slot_targets:
        unique = sorted({t for t, on in slot_targets if on and t})
        for address in unique:
            print(f"# roblox 0x{address:x} now: {roblox.read(address, 0x30).hex() if roblox.read(address, 0x30) else 'unreadable'}")

    print("# t     base[0x1409ccd38]  target point        valid  record")
    section_last: dict[int, bytes | None] = {a: None for a in unique}
    section_hits: dict[int, int] = {a: 0 for a in unique}

    last = None
    started = time.time()
    lookups: dict[int, str] = {}
    try:
        while time.time() - started < args.seconds:
            base_rt = matcha.qword(va(app_base, 0x1409CCD38)) or 0
            point = matcha.read(va(app_base, 0x1409CAEC8), 12)
            valid = matcha.dword(va(app_base, 0x1409CAED4))
            record = matcha.read(va(app_base, 0x1409CAE18), 0x30)
            current = (base_rt, point, valid, record)

            if current != last:
                px = struct.unpack("<3f", point) if point else (0.0, 0.0, 0.0)
                print(f"{time.time() - started:6.2f}  0x{base_rt:016x}  "
                      f"({px[0]:8.2f},{px[1]:8.2f},{px[2]:8.2f})  {valid}  "
                      f"{record_summary(record)}")
                last = current

            # The moment the tick publishes a lookup base, resolve what the consumer would write to
            # and check whether Roblox holds a 0x24-byte record there: two normalised vec3s with
            # 0.01f (0x3c23d70a) in the middle slot is a fingerprint, not a guess.
            # Sample the 4 KB section inside Roblox on the same poll as the record, so a burst is
            # visible on both sides at once.
            for address in unique:
                body = roblox.read(address, 0x30)
                if body != section_last[address]:
                    section_last[address] = body
                    section_hits[address] += 1
                    nonzero = body is not None and any(body)
                    print(f"# section 0x{address:x} change #{section_hits[address]}: "
                          f"{body.hex() if body is not None else 'unreadable'}"
                          f"{'  NONZERO' if nonzero else ''}")

            if base_rt and base_rt not in lookups:
                candidate = 0x178 + base_rt
                object_address = roblox.read(candidate, 4)
                note = f"candidate object 0x{candidate:x}"
                if object_address is None:
                    note += " (unreadable in Roblox)"
                else:
                    for offset in (0xB0,):
                        body = roblox.read(candidate + offset, 0x24)
                        if body is None:
                            note += f"; +0x{offset:x} unreadable"
                            continue
                        words = struct.unpack("<9f", body)
                        has_marker = any(struct.unpack("<I", body[i * 4:i * 4 + 4])[0] == 0x3C23D70A
                                         for i in range(9))
                        note += (f"; +0x{offset:x} = {body.hex()}"
                                 f"{' MARKER 0.01 PRESENT' if has_marker else ''}"
                                 f"; floats {['%.3f' % w for w in words]}")
                lookups[base_rt] = note
                print(f"# {note}")
                print(f"# roblox at candidate: {query(roblox, candidate)}")
            time.sleep(args.interval)
    except KeyboardInterrupt:
        pass
    finally:
        for address in unique:
            print(f"# section 0x{address:x}: {section_hits[address]} changes, "
                  f"last {section_last[address].hex() if section_last[address] is not None else 'unreadable'}")
        roblox.close()
        matcha.close()
    print("# done")
    return 0


if __name__ == "__main__":
    sys.exit(main())
