#!/usr/bin/env python3
"""Read Matcha's silent-aim write target out of the live process, no debugger.

Why a reader and not a debugger: this build exits on DebugActiveProcess (see
MATCHA_CODE_MAP.md), but OpenProcess with PROCESS_VM_READ succeeds without elevation, so every
runtime value the consumer needs can be read while the feature is enabled.

What it reads, all addresses from MATCHA_SILENT_AIM_SOURCE.md (build base 0x140000000):

  * the two inputs of the object lookup: the constant 0x178 at 0x1409bf45c and the runtime base
    at 0x1409ccd38, which together form the handle handed to 0x140098500;
  * the bridge instance 0x1409d3a58, which is also the HANDLE-ish first argument of every
    0x1404754xx write stub;
  * the five broadcast slots, dumped raw, because the doc contradicts itself about their layout
    (one sentence calls +0x00 the target address, the next calls it a runtime-interned name);
  * the published outputs 0x1409caec8 (target point), 0x1409caef0 (screen point),
    0x1409cb968 (part pointer) and the 0x30-byte state record at 0x1409cae18;
  * every silent-aim control, so the report says which values were in force for this capture.

The script classifies each address it meets: inside app.exe, inside Roblox, inside another
module, or in an unbacked mapping. That classification is what tells us whether a slot points at
game memory (a real write target) or at Matcha's own bookkeeping.

Read-only: no write, no patch, no process control.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
LIST_MODULES_ALL = 0x03

APP_BASE = 0x140000000

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
psapi.EnumProcessModulesEx.restype = wt.BOOL
psapi.EnumProcessModulesEx.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
                                       ctypes.POINTER(wt.DWORD), wt.DWORD]
psapi.GetModuleBaseNameW.restype = wt.DWORD
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]


class Proc:
    def __init__(self, pid: int):
        self.pid = pid
        self.handle = k32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, pid)
        if not self.handle:
            raise SystemExit(f"OpenProcess({pid}) failed, error {ctypes.get_last_error()}")
        self.modules: list[tuple[str, int, int]] = []  # name, base, size

    def read(self, address: int, size: int) -> bytes | None:
        buffer = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = k32.ReadProcessMemory(self.handle, ctypes.c_void_p(address), buffer,
                                   size, ctypes.byref(got))
        if not ok or got.value != size:
            return None
        return buffer.raw

    def qword(self, address: int) -> int | None:
        raw = self.read(address, 8)
        return None if raw is None else struct.unpack("<Q", raw)[0]

    def dword(self, address: int) -> int | None:
        raw = self.read(address, 4)
        return None if raw is None else struct.unpack("<I", raw)[0]

    def byte(self, address: int) -> int | None:
        raw = self.read(address, 1)
        return None if raw is None else raw[0]

    def flt(self, address: int) -> float | None:
        raw = self.read(address, 4)
        return None if raw is None else struct.unpack("<f", raw)[0]

    def close(self):
        if self.handle:
            k32.CloseHandle(self.handle)
            self.handle = None


def enumerate_modules(proc: Proc):
    needed = wt.DWORD(0)
    psapi.EnumProcessModulesEx(proc.handle, None, 0, ctypes.byref(needed), LIST_MODULES_ALL)
    count = needed.value // ctypes.sizeof(wt.HMODULE)
    if count == 0:
        return []
    array = (wt.HMODULE * count)()
    if not psapi.EnumProcessModulesEx(proc.handle, array, needed.value,
                                      ctypes.byref(needed), LIST_MODULES_ALL):
        return []

    class MODULEINFO(ctypes.Structure):
        _fields_ = [("lpBaseOfDll", wt.LPVOID), ("SizeOfImage", wt.DWORD),
                    ("EntryPoint", wt.LPVOID)]

    out = []
    for handle in array:
        name_buf = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(proc.handle, handle, name_buf, 260)
        info = MODULEINFO()
        psapi.GetModuleInformation = getattr(psapi, "GetModuleInformation", None)
        if psapi.GetModuleInformation is None:
            psapi.GetModuleInformation = ctypes.WinDLL("psapi").GetModuleInformation
        psapi.GetModuleInformation.restype = wt.BOOL
        psapi.GetModuleInformation.argtypes = [wt.HANDLE, wt.HMODULE, ctypes.POINTER(MODULEINFO),
                                               wt.DWORD]
        if psapi.GetModuleInformation(proc.handle, handle, ctypes.byref(info),
                                      ctypes.sizeof(info)):
            out.append((name_buf.value, info.lpBaseOfDll or 0, info.SizeOfImage))
    return out


def classify(modules, address: int) -> str:
    for name, base, size in modules:
        if base and base <= address < base + size:
            return f"{name}+0x{address - base:x}"
    return "unbacked/private"


def find_pid(image: str) -> int:
    """Match on the image name via toolhelp, so a stale pid cannot be probed."""
    TH32CS_SNAPPROCESS = 0x00000002

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD),
                    ("th32ProcessID", wt.DWORD), ("th32DefaultHeapID", ctypes.c_void_p),
                    ("th32ModuleID", wt.DWORD), ("cntThreads", wt.DWORD),
                    ("th32ParentProcessID", wt.DWORD), ("pcPriClassBase", ctypes.c_long),
                    ("dwFlags", wt.DWORD), ("szExeFile", wt.WCHAR * 260)]

    snapshot = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snapshot in (0, -1):
        return 0
    entry = PROCESSENTRY32W()
    entry.dwSize = ctypes.sizeof(entry)
    pid = 0
    ok = k32.Process32FirstW(snapshot, ctypes.byref(entry))
    while ok:
        if entry.szExeFile.lower() == image.lower():
            pid = entry.th32ProcessID
        ok = k32.Process32NextW(snapshot, ctypes.byref(entry))
    k32.CloseHandle(snapshot)
    return pid


def va(app_base: int, offset_from_140000000: int) -> int:
    return app_base + (offset_from_140000000 - APP_BASE)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", type=int, default=0, help="Matcha pid (default: find app.exe)")
    parser.add_argument("--slots", type=int, default=5)
    parser.add_argument("--roblox-pid", type=int, default=0,
                        help="Roblox pid (default: find RobloxPlayerBeta.exe)")
    args = parser.parse_args()

    pid = args.pid or find_pid("app.exe")
    if not pid:
        print("app.exe is not running")
        return 1
    if not args.roblox_pid:
        args.roblox_pid = find_pid("RobloxPlayerBeta.exe")

    proc = Proc(pid)
    proc.modules = enumerate_modules(proc)
    app = next((m for m in proc.modules if m[0].lower() == "app.exe"), None)
    roblox = next((m for m in proc.modules if m[0].lower() == "robloxplayerbeta.exe"), None)
    if app is None:
        print("app.exe module not found in the process")
        return 1
    app_base, app_size = app[1], app[2]
    print(f"# pid {pid}  app.exe base 0x{app_base:x} size 0x{app_size:x}")
    if roblox:
        print(f"# RobloxPlayerBeta base 0x{roblox[1]:x} size 0x{roblox[2]:x}")
    else:
        print("# Roblox not loaded in this process (expected: Matcha is external)")

    def rd_q(off, label):
        v = proc.qword(va(app_base, off))
        shown = "unreadable" if v is None else f"0x{v:016x}  {classify(proc.modules, v)}"
        print(f"  {label:<34} @0x{off:x} = {shown}")
        return v

    def rd_d(off, label, fmt="u"):
        v = proc.dword(va(app_base, off))
        print(f"  {label:<34} @0x{off:x} = {'unreadable' if v is None else (v if fmt == 'u' else f'0x{v:x}')}")
        return v

    def rd_b(off, label):
        v = proc.byte(va(app_base, off))
        print(f"  {label:<34} @0x{off:x} = {'unreadable' if v is None else v}")
        return v

    def rd_f(off, label):
        v = proc.flt(va(app_base, off))
        print(f"  {label:<34} @0x{off:x} = {'unreadable' if v is None else v}")
        return v

    print("\n## object lookup inputs")
    const_178 = rd_d(0x1409BF45C, "constant added to the handle")
    base_rt = rd_q(0x1409CCD38, "runtime base [0x1409ccd38]")
    instance = rd_q(0x1409D3A58, "bridge instance [0x1409d3a58]")
    if const_178 is not None and base_rt is not None:
        handle = (const_178 + base_rt) & 0xFFFFFFFFFFFFFFFF
        print(f"  -> lookup input = 0x{handle:x} "
              f"(0x{const_178:x} + 0x{base_rt:x})  {classify(proc.modules, handle)}")

    print("\n## silent-aim controls in force right now")
    rd_b(0x1409CB30E, "Enabled##s0")
    rd_b(0x1409BF130, "client gate")
    rd_b(0x1409CB31B, "Magic Bullet##s0")
    rd_b(0x1409CB31A, "Sticky Aim##s0")
    rd_d(0x1409BEFA0, "Key##s0m (magic bullet key)")
    rd_d(0x1409BDD00, "Distance##s1")
    rd_d(0x1409CB348, "Hit Part##s1")
    rd_f(0x1409BDCF0, "Head %")
    rd_f(0x1409BDCF4, "Body %")
    rd_f(0x1409BDCF8, "Legs %")
    rd_f(0x1409BDCFC, "Arms %")
    rd_d(0x1409BDD28, "Method##s1")
    rd_b(0x1409CB31F, "Enabled##s2p")
    rd_f(0x1409BDD38, "X##s2p")
    rd_f(0x1409BDD04, "Y##s2p")
    rd_b(0x1409CB30F, "Enabled##s2h (chance)")
    rd_f(0x1409BDD10, "Chance %")
    rd_f(0x1409BDD14, "Min Spread")
    rd_f(0x1409BDD24, "Max Spread")
    rd_b(0x1409CB209, "Enabled##s2f (hitbox?)")
    rd_d(0x1409BDD1C, "Size##s2f")

    print("\n## published outputs (writer 0x14010071d / 0x1401007b0)")
    point = [rd_f(0x1409CAEC8, "target.x"), rd_f(0x1409CAECC, "target.y"),
             rd_f(0x1409CAED0, "target.z")]
    rd_d(0x1409CAED4, "target valid")
    screen = [rd_f(0x1409CAEF0, "screen.x"), rd_f(0x1409CAEF4, "screen.y")]
    part = rd_q(0x1409CB968, "part pointer")
    print(f"  -> target point {point}   screen {screen}")
    if part:
        sample = proc.read(part, 8)
        print(f"  -> at part pointer: {'unreadable' if sample is None else sample.hex()}  "
              f"{classify(proc.modules, part)}")

    print("\n## 0x30 state record @0x1409cae18 {P,validP,V,validV,A,validA}")
    raw = proc.read(va(app_base, 0x1409CAE18), 0x30)
    if raw is None:
        print("  unreadable")
    else:
        # 0x30 bytes = three vec3 + three flags, one group of 16 bytes each.
        for i, name in enumerate(("P", "V", "A")):
            group = raw[i * 16:i * 16 + 16]
            vec = struct.unpack("<3f", group[:12])
            flag = struct.unpack("<I", group[12:16])[0]
            print(f"  {name:<2} {{{vec[0]:.4f}, {vec[1]:.4f}, {vec[2]:.4f}}}  flag={flag}")
        print(f"  raw: {raw.hex()}")

    print(f"\n## {args.slots} broadcast slots, raw (doc contradicts itself on the layout)")
    region = proc.read(va(app_base, 0x1409CAD40), 0x30 * args.slots)
    targets: list[int] = []
    if region is None:
        print("  unreadable")
    else:
        for i in range(args.slots):
            block = region[i * 0x30:(i + 1) * 0x30]
            quads = struct.unpack("<6Q", block)
            if 0x10000 <= quads[0] <= 0x7FFFFFFFFFFF:
                targets.append(quads[0])
            print(f"  slot {i} @0x{0x1409CAD40 + i * 0x30:x}:")
            for j, q in enumerate(quads):
                kind = ""
                if 0x10000 <= q <= 0x7FFFFFFFFFFF:
                    kind = "  " + classify(proc.modules, q)
                note = ""
                if j == 0:
                    note = "  <- target address"
                elif j == 1:
                    note = f"  <- enabled byte = {q & 0xFF}"
                print(f"    +0x{j * 8:02x} 0x{q:016x}{kind}{note}")

    # Read the same address in Roblox: that is where the 0x24/0x30 record would land if these
    # slots really are the property write targets.
    roblox_pid = args.roblox_pid
    if not roblox_pid and roblox is None:
        from_handle = 0
        del from_handle
    rb = None
    if roblox_pid:
        try:
            rb = Proc(roblox_pid)
            rb.modules = enumerate_modules(rb)
            print(f"\n## Roblox pid {roblox_pid} opened for reading")
        except SystemExit as exc:
            print(f"\n## Roblox not readable: {exc}")
            rb = None
    if rb is not None and targets:
        for address in sorted(set(targets)):
            sample = rb.read(address, 0x60)
            print(f"\n  Roblox 0x{address:x} ({classify(rb.modules, address)}):")
            if sample is None:
                print("    unreadable")
                continue
            for row in range(0, len(sample), 16):
                chunk = sample[row:row + 16]
                words = " ".join(f"{b:02x}" for b in chunk)
                floats = struct.unpack("<4f", chunk)
                fshow = " ".join(f"{f:>12.4f}" for f in floats)
                print(f"    +0x{row:02x}  {words:<48} {fshow}")
    if rb is not None:
        rb.close()

    proc.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
