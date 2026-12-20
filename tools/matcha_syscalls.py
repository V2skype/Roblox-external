"""Decode Matcha's syscall table and prove what it talks to.

Matcha never calls an exported Win32/ntdll function. Every memory operation goes through a
ten-entry table of syscall numbers, and a stub that jumps straight to the `syscall`
instruction inside ntdll:

    mov r10, rcx
    movzx eax, word ptr [0x1406f9000 + 2*i]     ; the syscall number
    jmp qword ptr [0x1406f9014]                 ; -> ntdll's `syscall`

That is why a breakpoint on WriteProcessMemory / NtWriteVirtualMemory never fires: the
instruction is executed, but the exported stub is never entered.

This tool, run against a live `app.exe`, prints

  * each table cell and the syscall it maps to, resolved by reading the *local* ntdll's
    export stubs (`mov r10, rcx; mov eax, imm32`) rather than from a hardcoded list, so the
    names are correct for this Windows build,
  * what each indirect-call cell outside the table points at,
  * and the process that the handle in the instance slot belongs to, by duplicating it and
    calling GetProcessId.

    python tools/matcha_syscalls.py            # finds app.exe itself
    python tools/matcha_syscalls.py 36392

Read-only against the target: QUERY_INFORMATION | VM_READ. The handle check needs
PROCESS_DUP_HANDLE; if that is refused the tool says so and prints the raw handle value.
"""
import ctypes
import ctypes.wintypes as w
import struct
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = w.HANDLE
k32.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.DuplicateHandle.argtypes = [w.HANDLE, w.HANDLE, w.HANDLE, ctypes.POINTER(w.HANDLE),
                                w.DWORD, w.BOOL, w.DWORD]
k32.GetProcessId.argtypes = [w.HANDLE]
k32.GetProcessId.restype = w.DWORD
k32.CloseHandle.argtypes = [w.HANDLE]

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
PROCESS_DUP_HANDLE = 0x0040
TH32CS_SNAPPROCESS = 0x2
TH32CS_SNAPMODULE = 0x8 | 0x10

TABLE = 0x1406F9000          # ten u16 syscall numbers
DISPATCH_EXTRA = (0x1406F9028, 0x1406F9038, 0x1406F9040)
HANDLE_SLOT = 0x1409D3A58


class PROCESSENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", w.DWORD), ("cntUsage", w.DWORD), ("th32ProcessID", w.DWORD),
                ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
                ("th32ModuleID", w.DWORD), ("cntThreads", w.DWORD),
                ("th32ParentProcessID", w.DWORD), ("pcPriClassBase", ctypes.c_long),
                ("dwFlags", w.DWORD), ("szExeFile", w.CHAR * 260)]


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", w.DWORD), ("th32ModuleID", w.DWORD), ("th32ProcessID", w.DWORD),
                ("GlblcntUsage", w.DWORD), ("ProccntUsage", w.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", w.DWORD),
                ("hModule", w.HMODULE), ("szModule", w.CHAR * 256), ("szExePath", w.CHAR * 260)]


def find_pid(image):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    pe = PROCESSENTRY32()
    pe.dwSize = ctypes.sizeof(PROCESSENTRY32)
    ok = k32.Process32First(w.HANDLE(snap), ctypes.byref(pe))
    while ok:
        if pe.szExeFile.decode(errors="replace").lower() == image.lower():
            k32.CloseHandle(w.HANDLE(snap))
            return pe.th32ProcessID
        ok = k32.Process32Next(w.HANDLE(snap), ctypes.byref(pe))
    k32.CloseHandle(w.HANDLE(snap))
    return None


def module_base(pid, name):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid)
    me = MODULEENTRY32()
    me.dwSize = ctypes.sizeof(MODULEENTRY32)
    ok = k32.Module32First(w.HANDLE(snap), ctypes.byref(me))
    while ok:
        if me.szModule.decode(errors="replace").lower() == name.lower():
            base = me.modBaseAddr or 0
            k32.CloseHandle(w.HANDLE(snap))
            return base
        ok = k32.Module32Next(w.HANDLE(snap), ctypes.byref(me))
    k32.CloseHandle(w.HANDLE(snap))
    return None


class Reader:
    def __init__(self, pid, rights=PROCESS_QUERY_INFORMATION | PROCESS_VM_READ):
        self.h = k32.OpenProcess(rights, False, pid)
        if not self.h:
            raise SystemExit(f"OpenProcess failed: {ctypes.get_last_error()}")

    def read(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got))
        return buf.raw[:got.value] if ok else b""

    def u16(self, addr):
        b = self.read(addr, 2)
        return struct.unpack("<H", b)[0] if len(b) == 2 else None

    def u64(self, addr):
        b = self.read(addr, 8)
        return struct.unpack("<Q", b)[0] if len(b) == 8 else None


def ntdll_ssn_map(reader, ntdll):
    """SSN -> export name, read out of the live ntdll's stubs (correct for this build)."""
    pe = reader.read(ntdll, 0x400)
    if len(pe) < 0x200:
        return {}
    e = struct.unpack_from("<I", pe, 0x3C)[0]
    opt = e + 24
    exp_rva = struct.unpack_from("<I", pe, opt + 112)[0]
    exp = reader.read(ntdll + exp_rva, 40)
    if len(exp) < 40:
        return {}
    nnames = struct.unpack_from("<I", exp, 24)[0]
    af = struct.unpack_from("<I", exp, 28)[0]
    an = struct.unpack_from("<I", exp, 32)[0]
    ao = struct.unpack_from("<I", exp, 36)[0]
    out = {}
    for i in range(nnames):
        nb = reader.read(ntdll + an + i * 4, 4)
        ob = reader.read(ntdll + ao + i * 2, 2)
        if len(nb) != 4 or len(ob) != 2:
            continue
        name_rva = struct.unpack("<I", nb)[0]
        ordinal = struct.unpack("<H", ob)[0]
        raw = reader.read(ntdll + name_rva, 64)
        if not raw:
            continue
        name = raw.split(b"\0")[0].decode("ascii", "replace")
        fb = reader.read(ntdll + af + ordinal * 4, 4)
        if len(fb) != 4:
            continue
        func_rva = struct.unpack("<I", fb)[0]
        stub = reader.read(ntdll + func_rva, 8)
        if len(stub) == 8 and stub[:3] == b"\x4c\x8b\xd1" and stub[3] == 0xB8:
            ssn = struct.unpack_from("<I", stub, 4)[0]
            # prefer the Nt spelling, which is what a caller would say
            if ssn not in out or (name.startswith("Nt") and not out[ssn].startswith("Nt")):
                out[ssn] = name
    return out


def main(argv):
    pid = int(argv[1], 0) if len(argv) > 1 else find_pid("app.exe")
    if not pid:
        raise SystemExit("app.exe is not running")
    reader = Reader(pid)
    ntdll = module_base(pid, "ntdll.dll")
    if not ntdll:
        raise SystemExit("ntdll not found in target")
    ssn_names = ntdll_ssn_map(reader, ntdll)

    dispatcher = reader.u64(0x1406F9014)
    print(f"pid {pid}, ntdll {ntdll:#x}")
    print(f"dispatch cell [0x1406f9014] = {dispatcher:#x} "
          f"({'inside ntdll' if ntdll <= dispatcher < ntdll + 0x300000 else 'outside ntdll'})")
    probe = reader.read(dispatcher - 4, 12)
    has_syscall = b"\x0f\x05" in probe
    print(f"  bytes around it: {probe.hex()}  "
          f"({'contains the syscall instruction (0f 05)' if has_syscall else 'no 0f 05 nearby'})")

    print("\nsyscall table:")
    for i in range(10):
        ssn = reader.u16(TABLE + 2 * i)
        if ssn is None:
            continue
        print(f"  cell {i}  @0x{TABLE + 2 * i:x}  ssn 0x{ssn:03x} ({ssn:3d})  "
              f"{ssn_names.get(ssn, '<no matching ntdll stub>')}")

    print("\nother indirect cells (in-process thunks, not syscalls):")
    for cell in DISPATCH_EXTRA:
        target = reader.u64(cell)
        sec = "app.exe image" if 0x140000000 <= target < 0x140000000 + 0x5c61000 else "?"
        print(f"  [0x{cell:x}] = {target:#x}  ({sec})")

    handle = reader.u64(HANDLE_SLOT)
    print(f"\ninstance handle [0x{0x1409d3a58:x}] = {handle:#x}" if handle else
          f"\ninstance handle [0x{0x1409d3a58:x}] unreadable")
    if handle:
        dup_rights = PROCESS_DUP_HANDLE
        hp = k32.OpenProcess(dup_rights, False, pid)
        if not hp:
            print("  cannot open the target for PROCESS_DUP_HANDLE; handle value only")
        else:
            out = w.HANDLE(0)
            ok = k32.DuplicateHandle(hp, ctypes.c_void_p(handle), k32.GetCurrentProcess(),
                                     ctypes.byref(out), 0x1000, False, 0)
            if ok:
                owner = k32.GetProcessId(out)
                print(f"  duplicated successfully -> belongs to pid {owner}")
                k32.CloseHandle(out)
            else:
                print(f"  DuplicateHandle failed, err {ctypes.get_last_error()} "
                      f"(not a valid handle in this process)")
            k32.CloseHandle(hp)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
