"""Attach a minimal debugger and catch the protector decrypting a page.

The packer decrypts pages lazily. If we set a hardware *write* breakpoint on a page that
is still ciphertext, the first write to it comes from the decrypt routine, and the trap
gives us that routine's address (RIP). That address is the lever for full decryption:
with it we can see how pages are keyed, and optionally call it for pages nothing touched.

Two modes:

    python tools/dbg_writewatch.py --selftest
        Spawns a child that writes to its own module data, attaches, verifies that hits
        are reported and the RIP is plausible. Proves the debug plumbing on this machine.

    python tools/dbg_writewatch.py <pid> --pages-from matcha_live/encrypted_pages.txt \
        --section .text --max 4 --log matcha_live/decrypt_watch.log
        Attaches to the target, arms up to four 8-byte write breakpoints, logs every hit
        with RIP, DR index and faulting address, then detaches.

Read-only in effect: it never writes to the target's memory, and DebugSetProcessKillOnExit
(False) means detaching does not kill the process. It does pause the target briefly while
attached, which a self-protected process may notice - run it only when you accept that.
"""
import ctypes
import ctypes.wintypes as w
import os
import re
import struct
import subprocess
import sys
import tempfile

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
OUTPUT_DEBUG_STRING_EVENT = 8
RIP_EVENT = 9

STATUS_BREAKPOINT = 0x80000003
STATUS_SINGLE_STEP = 0x80000004
STATUS_GUARD_PAGE = 0x80000001

CONTEXT_AMD64 = 0x00100000
CONTEXT_CONTROL = CONTEXT_AMD64 | 0x1
CONTEXT_INTEGER = CONTEXT_AMD64 | 0x2
CONTEXT_DEBUG_REGISTERS = CONTEXT_AMD64 | 0x10
CONTEXT_FULL = CONTEXT_CONTROL | CONTEXT_INTEGER | 0x8

# x64 CONTEXT field offsets, stable across Windows versions
OFF_CONTEXT_FLAGS = 0x30
OFF_DR0, OFF_DR1, OFF_DR2, OFF_DR3 = 0x48, 0x50, 0x58, 0x60
OFF_DR6, OFF_DR7 = 0x68, 0x70
CONTEXT_SIZE = 1232

TH32CS_SNAPTHREAD = 0x00000004


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", w.DWORD), ("cntUsage", w.DWORD), ("th32ThreadID", w.DWORD),
                ("th32OwnerProcessID", w.DWORD), ("tpBasePri", ctypes.c_long),
                ("tpDeltaPri", ctypes.c_long), ("dwFlags", w.DWORD)]


class DEBUG_EVENT(ctypes.Structure):
    _fields_ = [("dwDebugEventCode", w.DWORD), ("dwProcessId", w.DWORD),
                ("dwThreadId", w.DWORD), ("u", ctypes.c_byte * 160)]


def pid_threads(pid):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(THREADENTRY32)
    out = []
    if k32.Thread32First(w.HANDLE(snap), ctypes.byref(te)):
        while True:
            if te.th32OwnerProcessID == pid:
                out.append(te.th32ThreadID)
            if not k32.Thread32Next(w.HANDLE(snap), ctypes.byref(te)):
                break
    k32.CloseHandle(w.HANDLE(snap))
    return out


class Debugger:
    def __init__(self, log_path=None, dump_on_hit=None):
        self.log_path = log_path
        self.dump_on_hit = dump_on_hit
        self.hits = []
        self.h_process = None
        self.armed = []          # virtual addresses being watched
        self._log_fh = open(log_path, "a", encoding="utf-8") if log_path else None

    def log(self, msg):
        print(msg)
        if self._log_fh:
            self._log_fh.write(msg + "\n")
            self._log_fh.flush()

    def close(self):
        if self._log_fh:
            self._log_fh.close()

    # ---- hardware breakpoints -------------------------------------------------
    def arm_thread(self, tid, addresses):
        h = k32.OpenThread(0x0002 | 0x0008 | 0x0010, False, tid)  # SET/GET/SUSPEND context
        if not h:
            return False
        try:
            buf = ctypes.create_string_buffer(CONTEXT_SIZE)
            struct.pack_into("<I", buf, OFF_CONTEXT_FLAGS, CONTEXT_DEBUG_REGISTERS)
            if not k32.GetThreadContext(w.HANDLE(h), buf):
                return False
            # DR7: per slot n: Ln (bit 2n), RWn = 01 write (bits 16+4n), LENn = 10 8 bytes (bits 18+4n)
            dr7 = 0
            for i, addr in enumerate(addresses[:4]):
                dr7 |= (1 << (2 * i))              # Ln: local enable
                dr7 |= (0b01 << (16 + 4 * i))      # RWn = 01 write
                dr7 |= (0b10 << (18 + 4 * i))      # LENn = 10 eight bytes
            for i, addr in enumerate(addresses[:4]):
                struct.pack_into("<Q", buf, OFF_DR0 + 8 * i, addr)
            struct.pack_into("<Q", buf, OFF_DR7, dr7)
            struct.pack_into("<Q", buf, OFF_DR6, 0)
            return bool(k32.SetThreadContext(w.HANDLE(h), buf))
        finally:
            k32.CloseHandle(w.HANDLE(h))

    def clear_thread(self, tid):
        h = k32.OpenThread(0x0002 | 0x0008, False, tid)
        if not h:
            return
        try:
            buf = ctypes.create_string_buffer(CONTEXT_SIZE)
            struct.pack_into("<I", buf, OFF_CONTEXT_FLAGS, CONTEXT_DEBUG_REGISTERS)
            if k32.GetThreadContext(w.HANDLE(h), buf):
                for i in range(4):
                    struct.pack_into("<Q", buf, OFF_DR0 + 8 * i, 0)
                struct.pack_into("<Q", buf, OFF_DR7, 0)
                k32.SetThreadContext(w.HANDLE(h), buf)
        finally:
            k32.CloseHandle(w.HANDLE(h))

    def get_ip(self, tid):
        h = k32.OpenThread(0x0008, False, tid)
        if not h:
            return None
        try:
            buf = ctypes.create_string_buffer(CONTEXT_SIZE)
            struct.pack_into("<I", buf, OFF_CONTEXT_FLAGS, CONTEXT_FULL)
            if k32.GetThreadContext(w.HANDLE(h), buf):
                # Rip lives at 0xF8 in the x64 CONTEXT
                return struct.unpack_from("<Q", buf, 0xF8)[0]
            return None
        finally:
            k32.CloseHandle(w.HANDLE(h))

    def get_dr6(self, tid):
        h = k32.OpenThread(0x0008, False, tid)
        if not h:
            return 0
        try:
            buf = ctypes.create_string_buffer(CONTEXT_SIZE)
            struct.pack_into("<I", buf, OFF_CONTEXT_FLAGS, CONTEXT_DEBUG_REGISTERS)
            if k32.GetThreadContext(w.HANDLE(h), buf):
                return struct.unpack_from("<Q", buf, OFF_DR6)[0]
            return 0
        finally:
            k32.CloseHandle(w.HANDLE(h))

    # ---- main loop ------------------------------------------------------------
    def run(self, attach_pid, addresses, max_hits=None, timeout_events=None):
        self.armed = addresses
        if not k32.DebugActiveProcess(attach_pid):
            raise SystemExit(f"DebugActiveProcess failed: {ctypes.get_last_error()}")
        k32.DebugSetProcessKillOnExit(False)
        self.log(f"attached to pid {attach_pid}, arming {len(addresses)} write breakpoint(s)")

        # existing threads are frozen while we are attached; arm them right away
        for tid in pid_threads(attach_pid):
            self.arm_thread(tid, addresses)

        de = DEBUG_EVENT()
        events = 0
        while True:
            if not k32.WaitForDebugEvent(ctypes.byref(de), 1000):
                if timeout_events is not None and events >= timeout_events:
                    break
                continue
            events += 1
            status = DBG_CONTINUE
            code = de.dwDebugEventCode
            if code == CREATE_THREAD_DEBUG_EVENT:
                self.arm_thread(de.dwThreadId, addresses)
            elif code == EXCEPTION_DEBUG_EVENT:
                info = struct.unpack_from("<IIQQ", bytes(de.u), 0)
                exc_code = info[0]
                rip = self.get_ip(de.dwThreadId)
                if exc_code == STATUS_SINGLE_STEP:
                    dr6 = self.get_dr6(de.dwThreadId)
                    slot = next((i for i in range(4) if dr6 & (1 << i)), None)
                    addr = addresses[slot] if slot is not None and slot < len(addresses) else None
                    self.hits.append((de.dwThreadId, rip, addr, dr6))
                    self.log(f"HIT tid={de.dwThreadId} rip={rip:#x} watched={addr:#x} dr6={dr6:#x}")
                    if self.dump_on_hit and addr:
                        self._dump(attach_pid, addr & ~0xFFF)
                    if max_hits and len(self.hits) >= max_hits:
                        k32.ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE)
                        break
                elif exc_code == STATUS_BREAKPOINT:
                    status = DBG_CONTINUE
                else:
                    status = DBG_EXCEPTION_NOT_HANDLED
            elif code == EXIT_PROCESS_DEBUG_EVENT:
                self.log("target exited")
                k32.ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE)
                break
            k32.ContinueDebugEvent(de.dwProcessId, de.dwThreadId, status)

        for tid in pid_threads(attach_pid):
            self.clear_thread(tid)
        k32.DebugActiveProcessStop(attach_pid)
        self.log(f"detached; {len(self.hits)} hit(s)")
        return self.hits

    def _dump(self, pid, page):
        h = k32.OpenProcess(0x0400 | 0x0010, False, pid)
        if not h:
            return
        buf = ctypes.create_string_buffer(0x1000)
        got = ctypes.c_size_t(0)
        if k32.ReadProcessMemory(w.HANDLE(h), ctypes.c_void_p(page), buf, 0x1000, ctypes.byref(got)):
            data = buf.raw[:got.value]
            from collections import Counter
            import math
            c = Counter(data)
            n = len(data)
            ent = -sum((v / n) * math.log2(v / n) for v in c.values())
            self.log(f"      page {page:#x} entropy after write: {ent:.3f}")
        k32.CloseHandle(w.HANDLE(h))


CHILD = r'''
import ctypes, sys, time
buf = ctypes.create_string_buffer(4096)
addr = ctypes.addressof(buf)
print(hex(addr), flush=True)
for i in range(200):
    ctypes.memset(addr, i & 0xFF, 8)
    time.sleep(0.02)
'''


def selftest():
    tmp = tempfile.NamedTemporaryFile("w", suffix=".py", delete=False, encoding="utf-8")
    tmp.write(CHILD)
    tmp.close()
    proc = subprocess.Popen([sys.executable, tmp.name], stdout=subprocess.PIPE, text=True)
    try:
        line = proc.stdout.readline().strip()
        addr = int(line, 16)
        print(f"child address {addr:#x}")
        dbg = Debugger(log_path=None)
        hits = dbg.run(proc.pid, [addr], max_hits=1, timeout_events=200)
        dbg.close()
        ok = bool(hits) and hits[0][1] is not None
        print(f"selftest {'PASS' if ok else 'FAIL'}: {len(hits)} hit(s)")
        if hits:
            print(f"  first hit: tid={hits[0][0]} rip={hits[0][1]:#x} watched={hits[0][2]:#x}")
        return 0 if ok else 1
    finally:
        try:
            proc.kill()
        except OSError:
            pass
        os.unlink(tmp.name)


def load_pages(path, section=".text", limit=4):
    out = []
    if not os.path.exists(path):
        raise SystemExit(f"{path} not found - run tools/dump_matcha.py first")
    for line in open(path, encoding="utf-8"):
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split()
        if len(parts) >= 3 and parts[2] == section:
            out.append(int(parts[0], 16) + 0x800)  # middle of the page
            if len(out) >= limit:
                break
    return out


def main(argv):
    if len(argv) > 1 and argv[1] == "--selftest":
        return selftest()
    if len(argv) < 2:
        raise SystemExit(__doc__)
    pid = int(argv[1])
    pages_from = "matcha_live/encrypted_pages.txt"
    section = ".text"
    limit = 4
    log = None
    dump = False
    for i, a in enumerate(argv):
        if a == "--pages-from":
            pages_from = argv[i + 1]
        elif a == "--section":
            section = argv[i + 1]
        elif a == "--max":
            limit = int(argv[i + 1])
        elif a == "--log":
            log = argv[i + 1]
        elif a == "--dump-on-hit":
            dump = True
    addrs = load_pages(pages_from, section, limit)
    if not addrs:
        raise SystemExit(f"no ciphertext pages for section {section} in {pages_from}")
    print("watching:", ", ".join(f"{a:#x}" for a in addrs))
    dbg = Debugger(log_path=log, dump_on_hit=dump)
    hits = dbg.run(pid, addrs, max_hits=limit, timeout_events=2000)
    dbg.close()
    for tid, rip, addr, dr6 in hits:
        print(f"  rip={rip:#x} watched={addr:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
