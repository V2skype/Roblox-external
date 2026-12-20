#!/usr/bin/env python3
"""Find the code that *reads* a global, with a hardware read breakpoint.

The silent-aim target point lives at a fixed global inside the mapped image. We
already know the writer (a verified call site), but not the consumer: a byte-wise
disp32 xref scan only finds the store, because the reader sits in a page that was
still ciphertext in our static image. This tool settles it dynamically.

Mechanism: attach as debugger, put DR0 on the address with RW=11 (read/write) and
LEN=10 (8 bytes, address must be 8-byte aligned), on every thread. The first
instruction that touches the address raises a data breakpoint; Windows reports it
as EXCEPTION_SINGLE_STEP and the reported RIP is the instruction *after* the
accessing one. We therefore record RIP, the general registers and the bytes in
[RIP-96, RIP+64) so the exact reader can be identified offline, then dump the
whole page.

Details that matter:

* x64 DEBUG_EVENT has a padding DWORD before the union, so ExceptionAddress is at
  offset 16 of ``u``, not 8.
* DR6 is sticky; it is cleared after every hit, otherwise detection gets
  unreliable.
* A data breakpoint reports faulting RIP; do *not* decrement it (that is only
  correct for int3 patches).
* Every hit costs an exception in the target, so a per-thread hit budget disarms
  the offending thread after N hits and lets the game run at full speed again.
* Detach never kills the target (DebugSetProcessKillOnExit(False)) and DR
  registers are zeroed on the way out.

    python tools/read_watch.py 15524 --addr 0x1409caec8 --seconds 180

Then fire with the feature armed at least once.
"""

from __future__ import annotations

import argparse
import atexit
import ctypes
import math
import os
import struct
import sys
import time
from collections import Counter
from ctypes import wintypes
from pathlib import Path

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

DEBUG_ONLY_THIS_PROCESS = 0x00000002
DBG_CONTINUE = 0x00010002
DBG_EXCEPTION_NOT_HANDLED = 0x80010001

EXCEPTION_DEBUG_EVENT = 1
CREATE_THREAD_DEBUG_EVENT = 2
CREATE_PROCESS_DEBUG_EVENT = 3
EXIT_THREAD_DEBUG_EVENT = 4
EXIT_PROCESS_DEBUG_EVENT = 5
LOAD_DLL_DEBUG_EVENT = 6
UNLOAD_DLL_DEBUG_EVENT = 7

EXCEPTION_BREAKPOINT = 0x80000003
EXCEPTION_SINGLE_STEP = 0x80000004

CONTEXT_AMD64 = 0x00100000
CONTEXT_CONTROL = CONTEXT_AMD64 | 0x1
CONTEXT_INTEGER = CONTEXT_AMD64 | 0x2
CONTEXT_SEGMENTS = CONTEXT_AMD64 | 0x4
CONTEXT_FLOATING_POINT = CONTEXT_AMD64 | 0x8
CONTEXT_DEBUG_REGISTERS = CONTEXT_AMD64 | 0x10
CONTEXT_FULL = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS

TH32CS_SNAPPROCESS = 0x00000002
TH32CS_SNAPTHREAD = 0x00000004
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010

PROCESS_ALL_ACCESS = 0x001FFFFF
THREAD_ALL_ACCESS = 0x001FFFFF
STILL_ACTIVE = 259

# x64 CONTEXT, raw buffer of 1232 bytes; only these fields are touched.
CTX_CONTEXT_FLAGS = 0x30
CTX_EFLAGS = 0x44
CTX_RAX, CTX_RCX, CTX_RDX, CTX_RBX = 0x78, 0x80, 0x88, 0x90
CTX_RSP, CTX_RBP, CTX_RSI, CTX_RDI = 0x98, 0xA0, 0xA8, 0xB0
CTX_R8, CTX_R9, CTX_R10, CTX_R11 = 0xB8, 0xC0, 0xC8, 0xD0
CTX_DR0, CTX_DR1, CTX_DR2, CTX_DR3 = 0x48, 0x50, 0x58, 0x60
CTX_DR6, CTX_DR7 = 0x68, 0x70
CTX_RIP = 0xF8
CONTEXT_SIZE = 1232
TF = 0x100


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                ("th32ThreadID", wintypes.DWORD), ("th32OwnerProcessID", wintypes.DWORD),
                ("tpBasePri", ctypes.c_long), ("tpDeltaPri", ctypes.c_long),
                ("dwFlags", wintypes.DWORD)]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.c_void_p),
                ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
                ("dwFlags", wintypes.DWORD), ("szExeFile", wintypes.WCHAR * 260)]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("th32ModuleID", wintypes.DWORD),
                ("th32ProcessID", wintypes.DWORD), ("GlblcntUsage", wintypes.DWORD),
                ("ProccntUsage", wintypes.DWORD), ("modBaseAddr", ctypes.c_void_p),
                ("modBaseSize", wintypes.DWORD), ("hModule", wintypes.HMODULE),
                ("szModule", wintypes.WCHAR * 256), ("szExePath", wintypes.WCHAR * 260)]


class DEBUG_EVENT(ctypes.Structure):
    _fields_ = [("dwDebugEventCode", wintypes.DWORD), ("dwProcessId", wintypes.DWORD),
                ("dwThreadId", wintypes.DWORD), ("dwPad", wintypes.DWORD),
                ("u", ctypes.c_byte * 160)]


k32.OpenProcess.restype = wintypes.HANDLE
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenThread.restype = wintypes.HANDLE
k32.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
k32.Thread32First.argtypes = [wintypes.HANDLE, ctypes.POINTER(THREADENTRY32)]
k32.Thread32Next.argtypes = [wintypes.HANDLE, ctypes.POINTER(THREADENTRY32)]
k32.Module32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
k32.Module32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
k32.ReadProcessMemory.restype = wintypes.BOOL
k32.ReadProcessMemory.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.GetThreadContext.restype = wintypes.BOOL
k32.GetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
k32.SetThreadContext.restype = wintypes.BOOL
k32.SetThreadContext.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
k32.WaitForDebugEvent.argtypes = [ctypes.POINTER(DEBUG_EVENT), wintypes.DWORD]
k32.ContinueDebugEvent.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.DWORD]
k32.DebugActiveProcess.argtypes = [wintypes.DWORD]
k32.DebugActiveProcessStop.argtypes = [wintypes.DWORD]
k32.DebugSetProcessKillOnExit.argtypes = [wintypes.BOOL]
k32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
k32.ResumeThread.argtypes = [wintypes.HANDLE]


# ---- small helpers -------------------------------------------------------

def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def relaunch_elevated() -> int:
    params = " ".join(f'"{a}"' for a in sys.argv)
    rc = ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, params,
                                             os.getcwd(), 1)
    if rc <= 32:
        print(f"elevation failed (rc={rc})")
        return 2
    return 0


def pid_threads(pid: int) -> list[int]:
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    if not snap or snap == wintypes.HANDLE(-1).value:
        return []
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(THREADENTRY32)
    out: list[int] = []
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            out.append(te.th32ThreadID)
        ok = k32.Thread32Next(snap, ctypes.byref(te))
    k32.CloseHandle(snap)
    return out


def modules(pid: int) -> list[tuple[int, int, str]]:
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    out: list[tuple[int, int, str]] = []
    if not snap or snap == wintypes.HANDLE(-1).value:
        return out
    me = MODULEENTRY32W()
    me.dwSize = ctypes.sizeof(MODULEENTRY32W)
    ok = k32.Module32FirstW(snap, ctypes.byref(me))
    while ok:
        out.append((int(me.modBaseAddr or 0), int(me.modBaseSize), me.szModule))
        ok = k32.Module32NextW(snap, ctypes.byref(me))
    k32.CloseHandle(snap)
    return out


def what_module(mods, addr: int) -> str:
    for base, size, name in mods:
        if base <= addr < base + max(size, 0x1000):
            return f"{name}+{addr - base:#x}"
    return "?"


def read_mem(hproc, addr: int, size: int) -> bytes | None:
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(hproc, ctypes.c_void_p(addr), buf, size,
                                 ctypes.byref(got)):
        return None
    return buf.raw[:got.value]


def u64(buf, off: int) -> int:
    return struct.unpack_from("<Q", buf, off)[0]


def entropy(data: bytes) -> float:
    if not data:
        return 0.0
    c = Counter(data)
    n = len(data)
    return -sum((v / n) * math.log2(v / n) for v in c.values())


def get_ctx(hthread, flags: int = CONTEXT_FULL):
    buf = ctypes.create_string_buffer(CONTEXT_SIZE)
    struct.pack_into("<I", buf, CTX_CONTEXT_FLAGS, flags)
    if not k32.GetThreadContext(hthread, buf):
        return None
    return buf


def set_ctx(hthread, buf) -> bool:
    return bool(k32.SetThreadContext(hthread, buf))


def clear_dr6(ctx) -> None:
    struct.pack_into("<Q", ctx, CTX_DR6, 0)


# ---- hardware breakpoint plumbing ---------------------------------------

def arm(tid: int, addr: int, log=None) -> bool:
    """DR0 = addr, RW=11 (read/write), LEN=10 (8 bytes).

    DR7 reserved bits 10..11 stay 1 as the CPU expects; Ln/LGn enable slot 0.
    """
    h = k32.OpenThread(THREAD_ALL_ACCESS, False, tid)
    if not h:
        return False
    try:
        ctx = get_ctx(h, CONTEXT_DEBUG_REGISTERS)
        if ctx is None:
            return False
        dr7 = 0
        dr7 |= 1 << 0          # L0: local enable
        dr7 |= 1 << 1          # G0: global enable
        dr7 |= 0b11 << 16      # RW0 = read/write
        dr7 |= 0b10 << 18      # LEN0 = 8 bytes
        dr7 |= 0b11 << 10      # reserved, must be 1
        struct.pack_into("<Q", ctx, CTX_DR0, addr)
        struct.pack_into("<Q", ctx, CTX_DR1, 0)
        struct.pack_into("<Q", ctx, CTX_DR2, 0)
        struct.pack_into("<Q", ctx, CTX_DR3, 0)
        struct.pack_into("<Q", ctx, CTX_DR6, 0)
        struct.pack_into("<Q", ctx, CTX_DR7, dr7)
        ok = set_ctx(h, ctx)
        if not ok and log:
            log(f"  arm tid={tid} SetThreadContext failed err={ctypes.get_last_error()}")
        return ok
    finally:
        k32.CloseHandle(h)


def disarm(tid: int) -> bool:
    h = k32.OpenThread(THREAD_ALL_ACCESS, False, tid)
    if not h:
        return False
    try:
        ctx = get_ctx(h, CONTEXT_DEBUG_REGISTERS)
        if ctx is None:
            return False
        for off in (CTX_DR0, CTX_DR1, CTX_DR2, CTX_DR3, CTX_DR6):
            struct.pack_into("<Q", ctx, off, 0)
        struct.pack_into("<Q", ctx, CTX_DR7, 0)
        return set_ctx(h, ctx)
    finally:
        k32.CloseHandle(h)


def parse_exception(ev: DEBUG_EVENT):
    rec = bytes(ev.u)
    code = struct.unpack_from("<I", rec, 0)[0]
    flags = struct.unpack_from("<I", rec, 4)[0]
    addr = struct.unpack_from("<Q", rec, 16)[0]   # x64 union starts at 16
    nparams = struct.unpack_from("<I", rec, 24)[0]
    params = struct.unpack_from("<15Q", rec, 32) if nparams else ()
    return code, flags, addr, nparams, params


# ---- listing output -----------------------------------------------------

REG_SIZES = {"rax": 8, "eax": 4, "ax": 2, "al": 1, "ah": 1,
             "rbx": 8, "ebx": 4, "bx": 2, "bl": 1, "bh": 1,
             "rcx": 8, "ecx": 4, "cx": 2, "cl": 1, "ch": 1,
             "rdx": 8, "edx": 4, "dx": 2, "dl": 1, "dh": 1,
             "rsi": 8, "esi": 4, "si": 2, "sil": 1,
             "rdi": 8, "edi": 4, "di": 2, "dil": 1,
             "rbp": 8, "ebp": 4, "bp": 2, "bpl": 1,
             "rsp": 8, "esp": 4, "sp": 2, "spl": 1,
             "r8": 8, "r8d": 4, "r8w": 2, "r8b": 1,
             "r9": 8, "r9d": 4, "r9w": 2, "r9b": 1,
             "r10": 8, "r10d": 4, "r10w": 2, "r10b": 1,
             "r11": 8, "r11d": 4, "r11w": 2, "r11b": 1,
             "r12": 8, "r12d": 4, "r12w": 2, "r12b": 1,
             "r13": 8, "r13d": 4, "r13w": 2, "r13b": 1,
             "r14": 8, "r14d": 4, "r14w": 2, "r14b": 1,
             "r15": 8, "r15d": 4, "r15w": 2, "r15b": 1}


def access_hits(ins, watched: int, regs: dict) -> bool:
    """True when a memory operand of ``ins`` plausibly covers the watched address.

    A hardware data breakpoint gives us RIP after the access only, so the reader
    is identified from its operand: resolve ``[reg + disp]`` and ``[rip + disp]``
    with the register values captured at the trap.
    """
    text = ins.op_str
    if "[" not in text:
        return False
    for part in text[text.index("[") + 1:text.rindex("]")].split("+"):
        token = part.strip()
        if token.startswith("rip"):
            base = ins.address + ins.size
        elif token in REG_SIZES:
            base = regs.get(token)
            if base is None:
                return False
        else:
            continue
        disp = 0
        if "*" in part:
            return False
        if "-" in part:
            try:
                disp = -int(part.split("-")[-1].strip(), 0)
            except ValueError:
                disp = 0
        addr = base + disp if not token.startswith("rip") else base + disp
        if addr <= watched < addr + 8:
            return True
    return False


def disasm_window(code: bytes, base_va: int, mark_va: int, ctx_vals: dict,
                  watched: int = 0) -> str:
    lines = [f"# region {base_va:#x}..{base_va + len(code):#x}, trap RIP {mark_va:#x}",
             f"# registers: " + " ".join(f"{k}={v:#x}" for k, v in ctx_vals.items()), ""]
    try:
        import capstone
    except ImportError:
        lines.append("# capstone not installed - raw bytes only")
        for i in range(0, len(code), 16):
            va = base_va + i
            chunk = code[i:i + 16]
            flag = "  <-- RIP" if va <= mark_va < va + 16 else ""
            lines.append(f"{va:#012x}  {chunk.hex(' '):<47}{flag}")
        return "\n".join(lines)

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = False
    start = 0
    # Resync: hard data breakpoints report the instruction after the access, so
    # the reader is somewhere before mark_va. Try every offset and keep the
    # stream that covers mark_va with the fewest undecodable gaps.
    best = None
    for off in range(0, min(96, len(code))):
        insns = list(md.disasm(code[off:], base_va + off))
        if not insns:
            continue
        covered = [i for i in insns if i.address <= mark_va < i.address + i.size]
        if not covered:
            continue
        scored = (len([i for i in insns if i.size]), -off)
        if best is None or scored > best[0]:
            best = (scored, insns)
    if best is None:
        lines.append("# resync failed - raw bytes only")
        for i in range(0, len(code), 16):
            va = base_va + i
            lines.append(f"{va:#012x}  {code[i:i + 16].hex(' ')}")
        return "\n".join(lines)

    regs = {k: v for k, v in ctx_vals.items()}
    insns = best[1]
    reader = None
    if watched:
        for i, ins in enumerate(insns):
            if ins.address < mark_va and mark_va - ins.address <= 16 and access_hits(ins, watched, regs):
                reader = ins.address
    for idx, ins in enumerate(insns):
        flag = ""
        if reader is not None and ins.address == reader:
            flag = "   ; <== reads the watched address"
        elif ins.address <= mark_va < ins.address + ins.size:
            flag = "   ; trap RIP (access already executed)"
        lines.append(f"{ins.address:#012x}  {ins.bytes.hex():<32} "
                     f"{ins.mnemonic} {ins.op_str}{flag}")
    if watched and reader is None:
        lines.append(f"")
        lines.append(f"# no operand matched the watched address {watched:#x} in this window; "
                     f"the access used an indirect operand. Compare the register "
                     f"values above against {watched:#x}.")
    return "\n".join(lines)


# ---- main debugger loop -------------------------------------------------

def run(args) -> int:
    pid = args.pid
    addr = args.addr
    if addr % 8 and not args.force:
        print(f"{addr:#x} is not 8-byte aligned; 8-byte watch needs alignment. "
              f"Use --len 4 or align the address (or pass --force).")
        return 2

    hproc = k32.OpenProcess(PROCESS_ALL_ACCESS, False, pid)
    if not hproc:
        print(f"OpenProcess failed err={ctypes.get_last_error()}")
        return 1

    code = wintypes.DWORD(0)
    if not k32.GetExitCodeProcess(hproc, ctypes.byref(code)) or code.value != STILL_ACTIVE:
        print("target is not running")
        return 1

    mods = modules(pid)
    print(f"target pid {pid}: {len(mods)} module(s)")
    for base, size, name in mods[:6]:
        print(f"  {name:<28} {base:#x} size {size:#x}")

    args.out.mkdir(parents=True, exist_ok=True)
    logpath = args.out / "read_watch.log"
    logfh = open(logpath, "w", encoding="utf-8")

    def log(text: str):
        print(text)
        logfh.write(text + "\n")
        logfh.flush()

    attached = False
    for attempt in range(1, args.attach_retries + 1):
        if k32.DebugActiveProcess(pid):
            attached = True
            break
        err = ctypes.get_last_error()
        alive = k32.GetExitCodeProcess(hproc, ctypes.byref(code)) and code.value == STILL_ACTIVE
        log(f"DebugActiveProcess attempt {attempt}: err {err}, alive={alive}")
        if not alive or err == 87:
            break
        time.sleep(1.0)
    if not attached:
        log("attach refused (err 5 can mean a debug object already exists on the target)")
        return 1
    k32.DebugSetProcessKillOnExit(False)
    log(f"attached to {pid}; arming DR0={addr:#x} RW=read/write LEN=8")

    armed: set[int] = set()

    def cleanup():
        for tid in list(armed):
            disarm(tid)
        armed.clear()
        k32.DebugActiveProcessStop(pid)

    atexit.register(cleanup)

    def arm_now(tid: int):
        if arm(tid, addr, log):
            armed.add(tid)

    for tid in pid_threads(pid):
        arm_now(tid)
    log(f"armed {len(armed)} thread(s)")

    ev = DEBUG_EVENT()
    hits: list[dict] = []
    per_thread: Counter = Counter()
    site_seen: set[int] = set()
    start = time.time()
    deadline = start + args.seconds
    drain_until = deadline + 1.0

    while time.time() < drain_until:
        watching = time.time() < deadline
        if not k32.WaitForDebugEvent(ctypes.byref(ev), 200):
            continue
        evcode = ev.dwDebugEventCode
        cont = DBG_CONTINUE

        if evcode == CREATE_THREAD_DEBUG_EVENT:
            if watching:
                arm_now(ev.dwThreadId)
            cont = DBG_CONTINUE

        elif evcode == EXCEPTION_DEBUG_EVENT:
            ecode, _ef, eaddr, _np, _p = parse_exception(ev)
            if ecode == EXCEPTION_SINGLE_STEP:
                h = k32.OpenThread(THREAD_ALL_ACCESS, False, ev.dwThreadId)
                if h:
                    ctx = get_ctx(h, CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)
                    if ctx is not None:
                        dr6 = u64(ctx, CTX_DR6)
                        rip = u64(ctx, CTX_RIP)
                        if dr6 & 1 and watching:
                            regs = {"rax": u64(ctx, CTX_RAX), "rcx": u64(ctx, CTX_RCX),
                                    "rdx": u64(ctx, CTX_RDX), "rbx": u64(ctx, CTX_RBX),
                                    "rsp": u64(ctx, CTX_RSP), "rbp": u64(ctx, CTX_RBP),
                                    "rsi": u64(ctx, CTX_RSI), "rdi": u64(ctx, CTX_RDI),
                                    "r8": u64(ctx, CTX_R8), "r9": u64(ctx, CTX_R9)}
                            where = what_module(mods, rip)
                            first = rip not in site_seen
                            site_seen.add(rip)
                            hits.append({"tid": ev.dwThreadId, "rip": rip, "where": where,
                                         "regs": regs, "dr6": dr6, "t": time.time() - start})
                            per_thread[ev.dwThreadId] += 1
                            log(f"HIT tid={ev.dwThreadId} trapRIP={rip:#x} [{where}] "
                                f"dr6={dr6:#x} rax={regs['rax']:#x} rbx={regs['rbx']:#x} "
                                f"rcx={regs['rcx']:#x} rsi={regs['rsi']:#x} "
                                f"rdi={regs['rdi']:#x} rsp={regs['rsp']:#x}{' FIRST' if first else ''}")

                            if first or args.dump_every:
                                lo = max(0, rip - 96)
                                blob = read_mem(hproc, lo, 96 + 64)
                                if blob:
                                    binp = args.out / f"site_{rip:#x}.bin"
                                    binp.write_bytes(blob)
                                    page = rip & ~0xFFF
                                    pageb = read_mem(hproc, page, 0x1000)
                                    if pageb:
                                        (args.out / f"page_{page:#x}.bin").write_bytes(pageb)
                                        log(f"  page {page:#x} entropy {entropy(pageb):.3f}, "
                                            f"page bytes dumped")
                                    listing = args.out / f"site_{rip:#x}.asm"
                                    listing.write_text(
                                        disasm_window(blob, lo, rip, regs, watched=addr),
                                        encoding="utf-8")
                                    log(f"  window + listing written for {rip:#x}")
                            # clear DR6 so the next access traps again
                            clear_dr6(ctx)
                            if per_thread[ev.dwThreadId] >= args.per_thread_max:
                                struct.pack_into("<Q", ctx, CTX_DR0, 0)
                                struct.pack_into("<Q", ctx, CTX_DR7, 0)
                                armed.discard(ev.dwThreadId)
                                log(f"  thread {ev.dwThreadId} hit budget reached, disarmed")
                        else:
                            clear_dr6(ctx)
                        set_ctx(h, ctx)
                    k32.CloseHandle(h)
                cont = DBG_CONTINUE
            elif ecode == EXCEPTION_BREAKPOINT:
                # Attach-time breakpoints and thread-start breakpoints: swallow.
                cont = DBG_CONTINUE
            else:
                # A real fault in the target must reach its own handler.
                cont = DBG_EXCEPTION_NOT_HANDLED
        elif evcode == EXIT_PROCESS_DEBUG_EVENT:
            log("target exited during the run")
            logfh.close()
            return 0

        k32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont)

        if args.max_hits and len(hits) >= args.max_hits:
            log(f"hit cap {args.max_hits} reached")
            break

    for tid in list(armed):
        disarm(tid)
    armed.clear()

    # Drain: consume events that are still queued before the debug object goes away.
    tail = time.time() + 0.5
    while time.time() < tail:
        if not k32.WaitForDebugEvent(ctypes.byref(ev), 100):
            continue
        if ev.dwDebugEventCode == EXCEPTION_DEBUG_EVENT:
            ecode, _f, _a, _n, _p = parse_exception(ev)
            if ecode == EXCEPTION_SINGLE_STEP:
                h = k32.OpenThread(THREAD_ALL_ACCESS, False, ev.dwThreadId)
                if h:
                    ctx = get_ctx(h, CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)
                    if ctx is not None:
                        clear_dr6(ctx)
                        set_ctx(h, ctx)
                    k32.CloseHandle(h)
        k32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, DBG_CONTINUE)

    k32.DebugActiveProcessStop(pid)
    atexit.unregister(cleanup)

    log("")
    log(f"detached after {time.time() - start:.1f}s, {len(hits)} read hit(s), "
        f"{len(site_seen)} distinct trap site(s)")
    if not hits:
        log("No hit: either nothing read the address during the window, or the "
            "watched thread never ran the reader. Re-run with the feature armed "
            "and the game actually playing (not paused in a menu).")
    else:
        by_site: dict[tuple[int, str], int] = {}
        for h_ in hits:
            k = (h_["rip"], h_["where"])
            by_site[k] = by_site.get(k, 0) + 1
        log("sites, most frequent first:")
        for (rip, where), n in sorted(by_site.items(), key=lambda kv: -kv[1]):
            log(f"  {rip:#x}  [{where}]  x{n}")

    logfh.close()
    k32.CloseHandle(hproc)
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="hardware read-breakpoint watcher")
    ap.add_argument("pid", type=int)
    ap.add_argument("--addr", required=True, type=lambda s: int(s, 0))
    ap.add_argument("--seconds", type=float, default=120.0)
    ap.add_argument("--out", type=Path, default=Path("matcha_live/readwatch"))
    ap.add_argument("--per-thread-max", type=int, default=12)
    ap.add_argument("--max-hits", type=int, default=400)
    ap.add_argument("--dump-every", action="store_true")
    ap.add_argument("--attach-retries", type=int, default=5)
    ap.add_argument("--len", type=int, default=8, choices=[1, 2, 4, 8])
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--no-elevate", action="store_true")
    args = ap.parse_args(argv[1:])

    if args.len != 8:
        print("only LEN=8 is implemented; shorten the address or use 8")
        return 2

    if not is_admin() and not args.no_elevate:
        print("re-launching elevated (one UAC prompt)")
        return relaunch_elevated()

    return run(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
