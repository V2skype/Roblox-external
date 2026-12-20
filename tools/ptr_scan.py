#!/usr/bin/env python3
"""Find qword-aligned (and optionally unaligned) references to a target address
inside a live process.

Read-only: OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ) only, no
debugger, no writes. Used to answer "does anything in this process even hold a
pointer to that mapped page" without attaching.

usage:
    python tools/ptr_scan.py --pid 6008 --target 0x2a0b7a40000
    python tools/ptr_scan.py --pid 6008 --target 0x2a0b7a40000 --unaligned
    python tools/ptr_scan.py --pid 6008 --target 0x2a0b7a40000 --range 0x1000

--range scans for any qword in [target, target+range) instead of only the exact
value. Hits are reported as the address holding the pointer plus the module it
falls in, when it falls in one.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

MEM_COMMIT = 0x1000
PAGE_GUARD = 0x100
PAGE_NOACCESS = 0x01
PAGE_READONLY = 0x02
PAGE_READWRITE = 0x04
PAGE_WRITECOPY = 0x08
PAGE_EXECUTE_READ = 0x20
PAGE_EXECUTE_READWRITE = 0x40
PAGE_EXECUTE_WRITECOPY = 0x80

READABLE = (
    PAGE_READONLY
    | PAGE_READWRITE
    | PAGE_WRITECOPY
    | PAGE_EXECUTE_READ
    | PAGE_EXECUTE_READWRITE
    | PAGE_EXECUTE_WRITECOPY
)


class MEMORY_BASIC_INFORMATION64(ctypes.Structure):
    _fields_ = [
        ("BaseAddress", ctypes.c_ulonglong),
        ("AllocationBase", ctypes.c_ulonglong),
        ("AllocationProtect", wt.DWORD),
        ("__alignment1", wt.DWORD),
        ("RegionSize", ctypes.c_ulonglong),
        ("State", wt.DWORD),
        ("Protect", wt.DWORD),
        ("Type", wt.DWORD),
        ("__alignment2", wt.DWORD),
    ]


k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.VirtualQueryEx.argtypes = [
    wt.HANDLE,
    ctypes.c_ulonglong,
    ctypes.POINTER(MEMORY_BASIC_INFORMATION64),
    ctypes.c_size_t,
]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE,
    ctypes.c_ulonglong,
    ctypes.c_void_p,
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("th32ModuleID", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("GlblcntUsage", wt.DWORD),
        ("ProccntUsage", wt.DWORD),
        ("modBaseAddr", ctypes.POINTER(ctypes.c_byte)),
        ("modBaseSize", wt.DWORD),
        ("hModule", wt.HMODULE),
        ("szModule", wt.WCHAR * 256),
        ("szExePath", wt.WCHAR * 260),
    ]


k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
k32.Module32FirstW.restype = wt.BOOL
k32.Module32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
k32.Module32NextW.restype = wt.BOOL
k32.Module32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]


def modules(pid: int) -> list[tuple[int, int, str]]:
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    if snap == wt.HANDLE(-1).value:
        return []
    out: list[tuple[int, int, str]] = []
    entry = MODULEENTRY32W()
    entry.dwSize = ctypes.sizeof(entry)
    ok = k32.Module32FirstW(snap, ctypes.byref(entry))
    while ok:
        base = ctypes.cast(entry.modBaseAddr, ctypes.c_void_p).value or 0
        out.append((base, base + entry.modBaseSize, entry.szModule))
        ok = k32.Module32NextW(snap, ctypes.byref(entry))
    k32.CloseHandle(snap)
    return sorted(out)


def owner(mods, addr: int) -> str:
    for base, end, name in mods:
        if base <= addr < end:
            return f"{name}+0x{addr - base:x}"
    return "-"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--target", type=lambda s: int(s, 0), required=True)
    ap.add_argument("--range", type=lambda s: int(s, 0), default=1)
    ap.add_argument("--unaligned", action="store_true")
    ap.add_argument("--max-hits", type=int, default=64)
    ap.add_argument("--max-region", type=int, default=64 << 20)
    args = ap.parse_args()

    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, args.pid)
    if not h:
        print(f"OpenProcess({args.pid}) failed: {ctypes.get_last_error()}")
        return 1

    mods = modules(args.pid)
    lo = args.target
    hi = args.target + max(1, args.range)

    def matches(q: int) -> bool:
        return lo <= q < hi

    hits = 0
    scanned = 0
    addr = 0
    mbi = MEMORY_BASIC_INFORMATION64()
    buf = ctypes.create_string_buffer(1 << 20)
    got = ctypes.c_size_t(0)

    while k32.VirtualQueryEx(h, addr, ctypes.byref(mbi), ctypes.sizeof(mbi)):
        base = mbi.BaseAddress
        size = mbi.RegionSize
        if size == 0:
            break

        ok = (
            mbi.State == MEM_COMMIT
            and (mbi.Protect & READABLE)
            and not (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
            and size <= args.max_region
        )
        if ok:
            off = 0
            while off < size:
                want = min(len(buf), size - off)
                if not k32.ReadProcessMemory(
                    h, base + off, buf, want, ctypes.byref(got)
                ):
                    break
                data = buf.raw[: got.value]
                scanned += len(data)
                if args.unaligned:
                    for i in range(0, max(0, len(data) - 7)):
                        q = struct.unpack_from("<Q", data, i)[0]
                        if matches(q):
                            a = base + off + i
                            print(
                                f"hit {a:#x} ({owner(mods, a)}) -> {q:#x} "
                                f"align={i % 8}"
                            )
                            hits += 1
                            if hits >= args.max_hits:
                                print("... hit cap reached")
                                k32.CloseHandle(h)
                                return 0
                else:
                    for i in range(0, len(data) - 7, 8):
                        q = struct.unpack_from("<Q", data, i)[0]
                        if matches(q):
                            a = base + off + i
                            print(f"hit {a:#x} ({owner(mods, a)}) -> {q:#x}")
                            hits += 1
                            if hits >= args.max_hits:
                                print("... hit cap reached")
                                k32.CloseHandle(h)
                                return 0
                off += len(data)
        addr = base + size
        if addr < base:
            break

    k32.CloseHandle(h)
    print(f"scanned {scanned / (1 << 20):.1f} MB, {hits} hit(s) for {lo:#x}..{hi:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
