#!/usr/bin/env python3
"""Attribute Matrix's native features to code by watching its memory writes.

Matrix resolves its Win32 pointers at startup, so there is no ``call [iat]`` to
walk up from and no static (name -> code) table. What is left is dynamic: every
native feature (aimbot, silent aim, triggerbot, movement, hitbox) ends in a
write to the game process. Breaking on that write and recording the return
address gives, per feature, the exact call site inside the mapped image.

The tool is a minimal debugger:

* attaches with ``DebugOnlyThisProcess`` and never kills the target on exit
  (``DebugSetProcessKillOnExit(False)``);
* puts a one-byte ``int3`` on the resolved write APIs, keeps the original byte
  and restores it before every single-step and on detach;
* for each hit records the return address, the written target address and size,
  then maps the return address into the mapped image window;
* after detaching, disassembles the function around every distinct call site
  from the healed image and writes the listings next to the log.

It re-launches itself elevated (one UAC click), because the target is elevated.

    python tools/write_watch.py 24852 --seconds 120

Then arm exactly one feature at a time in Matrix and fire / move.
"""

from __future__ import annotations

import argparse
import ctypes
import os
import struct
import sys
import time
import atexit
from ctypes import wintypes
from pathlib import Path

# ---- debug API constants -------------------------------------------------

DEBUG_ONLY_THIS_PROCESS = 0x00000002
DBG_CONTINUE = 0x00010002
DBG_EXCEPTION_NOT_HANDLED = 0x80010001

EXCEPTION_DEBUG_EVENT = 1
CREATE_THREAD_DEBUG_EVENT = 2
CREATE_PROCESS_DEBUG_EVENT = 3
EXIT_THREAD_DEBUG_EVENT = 4
EXIT_PROCESS_DEBUG_EVENT = 5
LOAD_DLL_DEBUG_EVENT = 6

EXCEPTION_BREAKPOINT = 0x80000003
EXCEPTION_SINGLE_STEP = 0x80000004

CONTEXT_AMD64 = 0x00100000
CONTEXT_CONTROL = CONTEXT_AMD64 | 0x1
CONTEXT_INTEGER = CONTEXT_AMD64 | 0x2
CONTEXT_SEGMENTS = CONTEXT_AMD64 | 0x4
CONTEXT_FLOATING_POINT = CONTEXT_AMD64 | 0x8
CONTEXT_DEBUG_REGISTERS = CONTEXT_AMD64 | 0x10
CONTEXT_FULL = (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT
                | CONTEXT_SEGMENTS | CONTEXT_DEBUG_REGISTERS)

TH32CS_SNAPPROCESS = 0x00000002
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010

PROCESS_ALL_ACCESS = 0x001FFFFF
THREAD_ALL_ACCESS = 0x001FFFFF
MEM_COMMIT = 0x1000
PAGE_EXECUTE_READWRITE = 0x40

# x64 CONTEXT offsets (winnt.h). The buffer is 1232 bytes and we only touch
# these fields, so the struct is handled as a raw buffer.
CTX_EFLAGS = 0x44
CTX_RAX = 0x78
CTX_RCX = 0x80
CTX_RDX = 0x88
CTX_R8 = 0xB8
CTX_R9 = 0xC0
CTX_RSP = 0x98
CTX_RIP = 0xF8
CONTEXT_SIZE = 1232


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD), ("th32ModuleID", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD), ("GlblcntUsage", wintypes.DWORD),
        ("ProccntUsage", wintypes.DWORD), ("modBaseAddr", ctypes.c_void_p),
        ("modBaseSize", wintypes.DWORD), ("hModule", wintypes.HMODULE),
        ("szModule", wintypes.WCHAR * 256), ("szExePath", wintypes.WCHAR * 260),
    ]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.c_void_p),
        ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
        ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wintypes.DWORD), ("szExeFile", wintypes.WCHAR * 260),
    ]


class DEBUG_EVENT(ctypes.Structure):
    # x64 pads the union to offset 16; see the union in winnt.h
    _fields_ = [
        ("dwDebugEventCode", wintypes.DWORD),
        ("dwProcessId", wintypes.DWORD),
        ("dwThreadId", wintypes.DWORD),
        ("dwPad", wintypes.DWORD),
        ("u", ctypes.c_byte * 160),
    ]


k32 = ctypes.WinDLL("kernel32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll", use_last_error=True)

k32.OpenProcess.restype = wintypes.HANDLE
k32.OpenThread.restype = wintypes.HANDLE
k32.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
k32.Module32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
k32.Module32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
k32.GetModuleHandleW.restype = ctypes.c_void_p
k32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
k32.LoadLibraryW.restype = ctypes.c_void_p
k32.LoadLibraryW.argtypes = [wintypes.LPCWSTR]
k32.GetProcAddress.restype = ctypes.c_void_p
k32.GetProcAddress.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
k32.VirtualProtectEx.restype = wintypes.BOOL
k32.VirtualProtectEx.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_size_t,
                                 wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
k32.ReadProcessMemory.restype = wintypes.BOOL
k32.ReadProcessMemory.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.restype = wintypes.BOOL
k32.WriteProcessMemory.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                   ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.GetThreadContext.restype = wintypes.BOOL
k32.GetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
k32.SetThreadContext.restype = wintypes.BOOL
k32.SetContextThread = k32.SetThreadContext
k32.SetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
k32.WaitForDebugEvent.argtypes = [ctypes.POINTER(DEBUG_EVENT), wintypes.DWORD]
k32.ContinueDebugEvent.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.DWORD]
k32.DebugActiveProcess.argtypes = [wintypes.DWORD]
k32.GetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
k32.SetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def relaunch_elevated() -> int:
    params = " ".join(f'"{a}"' for a in sys.argv)
    exe = sys.executable
    rc = ctypes.windll.shell32.ShellExecuteW(
        None, "runas", exe, params, os.getcwd(), 1)
    if rc <= 32:
        print(f"elevation failed (ShellExecuteW rc={rc})")
        return 2
    return 0


def find_pid(image: str) -> int | None:
    """First pid whose image name matches, so no manual pid is needed."""
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snap in (None, 0xFFFFFFFFFFFFFFFF):
        return None
    pe = PROCESSENTRY32W()
    pe.dwSize = ctypes.sizeof(PROCESSENTRY32W)
    ok = k32.Process32FirstW(snap, ctypes.byref(pe))
    found = None
    while ok:
        if pe.szExeFile.lower() == image.lower():
            found = pe.th32ProcessID
            break
        ok = k32.Process32NextW(snap, ctypes.byref(pe))
    k32.CloseHandle(snap)
    return found


def module_map(pid: int) -> dict[str, int]:
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    out: dict[str, int] = {}
    if snap in (None, wintypes.HANDLE(-1).value):
        return out
    me = MODULEENTRY32W()
    me.dwSize = ctypes.sizeof(MODULEENTRY32W)
    ok = k32.Module32FirstW(snap, ctypes.byref(me))
    while ok:
        out[me.szModule.lower()] = int(me.modBaseAddr or 0)
        ok = k32.Module32NextW(snap, ctypes.byref(me))
    k32.CloseHandle(snap)
    return out


def local_rva(dll_name: str, func: str) -> int | None:
    h = k32.GetModuleHandleW(dll_name)
    if not h:
        h = k32.LoadLibraryW(dll_name)
    if not h:
        return None
    addr = k32.GetProcAddress(h, func.encode())
    if not addr:
        return None
    return addr - h


def read_mem(hproc, addr: int, size: int) -> bytes | None:
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(hproc, ctypes.c_void_p(addr), buf, size,
                                 ctypes.byref(got)):
        return None
    return buf.raw[:got.value]


def protect(hproc, addr: int, size: int, new_prot: int) -> int | None:
    old = wintypes.DWORD(0)
    if not k32.VirtualProtectEx(hproc, ctypes.c_void_p(addr), size, new_prot,
                                ctypes.byref(old)):
        return None
    return old.value


def write_mem(hproc, addr: int, data: bytes) -> bool:
    got = ctypes.c_size_t(0)
    return bool(k32.WriteProcessMemory(hproc, ctypes.c_void_p(addr), data,
                                       len(data), ctypes.byref(got)))


def get_ctx(hthread) -> ctypes.Array | None:
    buf = ctypes.create_string_buffer(CONTEXT_SIZE)
    struct.pack_into("<I", buf, 0x30, CONTEXT_FULL)
    if not k32.GetThreadContext(hthread, buf):
        return None
    return buf


def set_ctx(hthread, buf) -> None:
    k32.SetThreadContext(hthread, buf)


def ctx_u64(buf, off: int) -> int:
    return struct.unpack_from("<Q", buf.raw, off)[0]


def parse_exception(ev: DEBUG_EVENT):
    rec = bytes(ev.u)
    code, flags = struct.unpack_from("<II", rec, 0)
    addr = struct.unpack_from("<Q", rec, 16)[0]
    nparams = struct.unpack_from("<I", rec, 24)[0]
    params = struct.unpack_from("<15Q", rec, 32) if nparams else ()
    return code, flags, addr, nparams, params


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pid", help="pid or image name, e.g. newuiv3.exe")
    ap.add_argument("--seconds", type=float, default=120.0,
                    help="how long to watch before detaching")
    ap.add_argument("--image-base", default="0x3890000")
    ap.add_argument("--image-size", default="0x144F000")
    ap.add_argument("--healed", type=Path, default=Path("matrix_live2/matrix_healed.exe"))
    ap.add_argument("--out", type=Path, default=Path("matrix_live2/writewatch"))
    ap.add_argument("--no-elevate", action="store_true")
    ap.add_argument("--apis", default="",
                    help="comma separated subset, e.g. NtReadVirtualMemory,DeviceIoControl")
    ap.add_argument("--attach-only", action="store_true",
                    help="patch nothing, only try to attach - separates anti-debug from transient denial")
    ap.add_argument("--attach-retries", type=int, default=10)
    ap.add_argument("--attach-delay", type=float, default=1.0)
    args = ap.parse_args(argv[1:])

    class _Tee:
        def __init__(self, path):
            self.f = open(path, "w", encoding="utf-8")
            self.o = sys.stdout

        def write(self, text):
            self.f.write(text)
            self.o.write(text)
            self.f.flush()

        def flush(self):
            self.o.flush()
            self.f.flush()

    try:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        sys.stdout = _Tee(str(args.out) + ".console.txt")
    except Exception:
        pass

    if not is_admin() and not args.no_elevate:
        print("not elevated - relaunching through UAC; approve the prompt")
        return relaunch_elevated()

    if str(args.pid).isdigit():
        args.pid = int(args.pid)
    else:
        resolved = find_pid(str(args.pid))
        if not resolved:
            print(f"no running process named {args.pid}")
            return 1
        print(f"{args.pid} -> pid {resolved}")
        args.pid = resolved

    img_base = int(args.image_base, 16)
    img_hi = img_base + int(args.image_size, 16)

    wanted = {x.strip() for x in args.apis.split(",") if x.strip()}
    api_rvas = {}
    for dll, func in (("kernel32.dll", "WriteProcessMemory"),
                      ("ntdll.dll", "NtWriteVirtualMemory"),
                      ("ntdll.dll", "NtReadVirtualMemory"),
                      ("kernel32.dll", "DeviceIoControl"),
                      ("ntdll.dll", "NtDeviceIoControlFile"),
                      ("user32.dll", "GetAsyncKeyState"),
                      ("user32.dll", "GetCursorPos"),
                      ("ntdll.dll", "NtReadFile"),
                      ("ntdll.dll", "NtWriteFile"),
                      ("ntdll.dll", "NtFsControlFile"),
                      ("kernel32.dll", "OpenFileMappingW"),
                      ("kernel32.dll", "MapViewOfFile"),
                      # A section view of the client needs no per-access API call, so
                      # the mapping itself is the only observable event.
                      ("ntdll.dll", "NtMapViewOfSection"),
                      ("ntdll.dll", "NtCreateSection"),
                      ("ntdll.dll", "NtOpenSection"),
                      ("ntdll.dll", "NtOpenProcess"),
                      ("ntdll.dll", "NtAllocateVirtualMemory"),
                      ("kernel32.dll", "DuplicateHandle")):
        if wanted and func not in wanted:
            continue
        rva = local_rva(dll, func)
        if rva is not None:
            api_rvas[(dll, func)] = rva

    mods = module_map(args.pid)
    if not mods:
        print("cannot enumerate target modules")
        return 1
    k32base = mods.get("kernel32.dll") or 0
    ntdllbase = mods.get("ntdll.dll") or 0
    if not k32base or not ntdllbase:
        print("kernel32/ntdll not found in target")
        return 1

    api_addrs: dict[int, str] = {}
    for (dll, func), rva in api_rvas.items():
        base = k32base if dll == "kernel32.dll" else (
            ntdllbase if dll == "ntdll.dll" else mods.get(dll, 0))
        if not base:
            continue
        api_addrs[base + rva] = func
    print(f"target pid {args.pid}: kernel32={k32base:#x} ntdll={ntdllbase:#x}")
    for a, n in api_addrs.items():
        print(f"  {n:<22} {a:#x}")
    print(f"image window {img_base:#x}-{img_hi:#x}")

    hproc = k32.OpenProcess(PROCESS_ALL_ACCESS, False, args.pid)
    if not hproc:
        print(f"OpenProcess failed: {ctypes.get_last_error()}")
        return 1

    originals: dict[int, int] = {}
    protections: dict[int, int] = {}

    def remove_all():
        for addr, byte in originals.items():
            write_mem(hproc, addr, bytes([byte]))
            if addr in protections:
                protect(hproc, addr, 1, protections[addr])

    detached = False

    def cleanup():
        nonlocal detached
        if detached:
            return
        detached = True
        remove_all()
        k32.DebugActiveProcessStop(args.pid)

    atexit.register(cleanup)

    attached = False
    for attempt in range(1, max(1, args.attach_retries) + 1):
        if k32.DebugActiveProcess(args.pid):
            attached = True
            break
        err = ctypes.get_last_error()
        code = wintypes.DWORD(0)
        alive = k32.GetExitCodeProcess(hproc, ctypes.byref(code)) and code.value == 259
        print(f"DebugActiveProcess attempt {attempt}: err {err}, target alive={alive}")
        if not alive or err == 87:
            break
        time.sleep(args.attach_delay)
    if not attached:
        print("attach refused. error 5 also translates STATUS_PORT_ALREADY_SET: a "
              "debug object already exists on the target. This is not a privilege "
              "problem, since we could already read, unprotect and patch its memory.")
        remove_all()
        return 1
    k32.DebugSetProcessKillOnExit(False)
    print("attached")

    # Patch only after the debug object exists. A live int3 in a routine the target
    # polls (GetAsyncKeyState at ~540 Hz) is an unhandled breakpoint and kills it.
    if not args.attach_only:
        for addr in api_addrs:
            b = read_mem(hproc, addr, 1)
            if b is None:
                print(f"cannot read {addr:#x}")
                continue
            old_prot = protect(hproc, addr, 1, PAGE_EXECUTE_READWRITE)
            if old_prot is None:
                print(f"cannot unprotect {addr:#x}")
                continue
            if write_mem(hproc, addr, b"\xcc"):
                originals[addr] = b[0]
                protections[addr] = old_prot
            else:
                print(f"cannot patch {addr:#x} (err {ctypes.get_last_error()})")
                protect(hproc, addr, 1, old_prot)
        if not originals:
            print("no breakpoints installed")
            return 1
        print(f"{len(originals)} breakpoints armed")
    else:
        print("attach-only: nothing patched in the target")
    print("watching; arm ONE feature at a time and fire / move\n")

    args.out.parent.mkdir(parents=True, exist_ok=True)
    log = open(args.out.with_suffix(".txt"), "w", encoding="utf-8")

    def logline(text: str):
        print(text)
        log.write(text + "\n")
        log.flush()

    logline(f"# attached to pid {args.pid}, watching {args.seconds:.0f}s")
    for a, n in api_addrs.items():
        if a in originals:
            logline(f"# armed {n} at {a:#x} (orig {originals[a]:#04x})")
    logline(f"# image window {img_base:#x}-{img_hi:#x}")

    hits: list[tuple[str, int, int, int, int]] = []
    restep: int | None = None
    started = time.time()
    ev = DEBUG_EVENT()

    # A thread stopped at an int3 has already advanced RIP past it. Without the
    # -1 the target resumes in the middle of the patched instruction. And a thread
    # left with TF set when we detach takes an unhandled single-step and dies, so
    # the watch window is followed by a drain phase that consumes pending events.
    deadline = started + args.seconds
    drain_until = deadline + 1.5

    while time.time() < drain_until:
        watching = time.time() < deadline
        left = max(1, int(drain_until + 0.4 - time.time()))
        wait_ms = min(left * 1000, 250)
        if not k32.WaitForDebugEvent(ctypes.byref(ev), wait_ms):
            continue
        code = ev.dwDebugEventCode
        cont = DBG_CONTINUE

        if code == EXCEPTION_DEBUG_EVENT:
            ecode, _eflags, eaddr, nparams, params = parse_exception(ev)
            if ecode == EXCEPTION_BREAKPOINT and eaddr in originals:
                hthread = k32.OpenThread(THREAD_ALL_ACCESS, False, ev.dwThreadId)
                if hthread:
                    ctx = get_ctx(hthread)
                    if ctx is not None:
                        rsp = ctx_u64(ctx, CTX_RSP)
                        ret_bytes = read_mem(hproc, rsp, 8)
                        ret = struct.unpack("<Q", ret_bytes)[0] if ret_bytes else 0
                        rcx = ctx_u64(ctx, CTX_RCX)
                        rdx = ctx_u64(ctx, CTX_RDX)
                        r8 = ctx_u64(ctx, CTX_R8)
                        r9 = ctx_u64(ctx, CTX_R9)
                        api = api_addrs[eaddr]
                        where = ""
                        if img_base <= ret < img_hi:
                            where = f"  MATRIX rva={ret - img_base:#x}"
                            if watching:
                                hits.append((api, ret, rdx, r9, rsp))
                        if watching:
                            logline(f"{api:<20} ret={ret:#012x}{where} "
                                    f"arg0={rcx:#x} arg1={rdx:#x} arg2={r8:#x} arg3={r9:#x}")
                        write_mem(hproc, eaddr, bytes([originals[eaddr]]))
                        struct.pack_into("<Q", ctx, CTX_RIP, ctx_u64(ctx, CTX_RIP) - 1)
                        struct.pack_into("<I", ctx, CTX_EFLAGS,
                                         struct.unpack_from("<I", ctx, CTX_EFLAGS)[0] | 0x100)
                        set_ctx(hthread, ctx)
                        restep = eaddr
                    k32.CloseHandle(hthread)
                cont = DBG_CONTINUE
            elif ecode == EXCEPTION_SINGLE_STEP:
                # Never forward this: an unexpected single-step reaching the
                # target is fatal there. Re-arm whatever is pending and clear TF
                # on the thread that stepped, always.
                if restep is not None:
                    write_mem(hproc, restep, b"\xcc")
                hthread = k32.OpenThread(THREAD_ALL_ACCESS, False, ev.dwThreadId)
                if hthread:
                    ctx = get_ctx(hthread)
                    if ctx is not None:
                        struct.pack_into("<I", ctx, CTX_EFLAGS,
                                         struct.unpack_from("<I", ctx, CTX_EFLAGS)[0] & ~0x100)
                        set_ctx(hthread, ctx)
                    k32.CloseHandle(hthread)
                restep = None
                cont = DBG_CONTINUE
            elif ecode == EXCEPTION_BREAKPOINT:
                cont = DBG_CONTINUE   # initial system breakpoint: swallow
            else:
                logline(f"exception {ecode:#010x} at {eaddr:#x} (forwarded to target)")
                cont = DBG_EXCEPTION_NOT_HANDLED
        elif code == EXIT_PROCESS_DEBUG_EVENT:
            logline("target exited")
            log.close()
            return 0

        k32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont)

    # Restore the original bytes, then keep servicing the debuggee briefly so any
    # last single-step is consumed while a debugger still exists.
    remove_all()
    tail_until = time.time() + 0.4
    while time.time() < tail_until:
        if not k32.WaitForDebugEvent(ctypes.byref(ev), 100):
            continue
        if ev.dwDebugEventCode == EXCEPTION_DEBUG_EVENT:
            ecode, _f, _a, _n, _p = parse_exception(ev)
            if ecode == EXCEPTION_SINGLE_STEP:
                hthread = k32.OpenThread(THREAD_ALL_ACCESS, False, ev.dwThreadId)
                if hthread:
                    ctx = get_ctx(hthread)
                    if ctx is not None:
                        struct.pack_into("<I", ctx, CTX_EFLAGS,
                                         struct.unpack_from("<I", ctx, CTX_EFLAGS)[0] & ~0x100)
                        set_ctx(hthread, ctx)
                    k32.CloseHandle(hthread)
        k32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, DBG_CONTINUE)

    cleanup()
    k32.CloseHandle(hproc)
    logline(f"\ndetached after {args.seconds:.0f}s, {len(hits)} in-image hits")
    log.close()

    uniq = sorted({h[1] for h in hits})
    print(f"{len(uniq)} distinct call sites")
    for r in uniq:
        print(f"  rva {r - img_base:#x}")

    # disassemble around every call site
    if uniq and args.healed.exists():
        try:
            from capstone import CS_ARCH_X86, CS_MODE_64, Cs
            img = args.healed.read_bytes()
            e = struct.unpack_from("<I", img, 0x3C)[0]
            nsec = struct.unpack_from("<H", img, e + 6)[0]
            optsz = struct.unpack_from("<H", img, e + 20)[0]
            base = struct.unpack_from("<Q", img, e + 24 + 24)[0]
            hdr = e + 24 + optsz
            secs = []
            for i in range(nsec):
                h = hdr + i * 40
                nm = img[h:h + 8].rstrip(b"\0").decode("latin-1")
                vsz, va, rawsz, raw = struct.unpack_from("<IIII", img, h + 8)
                secs.append((nm, va, vsz, raw, rawsz))

            def off_of(rva):
                for nm, va, vsz, raw, rawsz in secs:
                    if va <= rva < va + max(vsz, rawsz):
                        return raw + (rva - va)
                return None

            md = Cs(CS_ARCH_X86, CS_MODE_64)
            outdir = args.out.parent / "feature_callsites"
            outdir.mkdir(parents=True, exist_ok=True)
            for rva in (r - img_base for r in uniq):
                o = off_of(rva)
                if o is None:
                    continue
                # walk back to a plausible function start: previous int3 run
                start = rva
                probe = o
                for _ in range(0x600):
                    if probe >= 3 and img[probe - 1] == 0xCC and img[probe - 2] == 0xCC:
                        break
                    probe -= 1
                    start -= 1
                listing = [f"; call site rva {rva:#x}  function start {start:#x}",
                           f"; image base {base:#x}, live base {img_base:#x}"]
                off = off_of(start)
                for ins in md.disasm(img[off:off + 0x300], base + start):
                    mark = "  <=== write call" if (ins.address - base) == rva else ""
                    listing.append(f"  {ins.address:#012x}  {ins.mnemonic:<7s} {ins.op_str}{mark}")
                (outdir / f"site_{rva:08x}.asm").write_text("\n".join(listing), encoding="utf-8")
            print(f"listings written to {outdir}")
        except ImportError:
            print("capstone missing, no listings")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
