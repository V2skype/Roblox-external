"""Look for injected code in a target process.

Two independent footprints, both read-only:
  * private, executable memory committed into the target (no file backing)
  * threads whose start address is not inside any loaded module

Either one is evidence that an external stopped being purely external and put
code into the client, which is what an in-process silent-aim hook looks like.

    python tools/injection_check.py [pid]
"""
import ctypes
import ctypes.wintypes as wt
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.OpenThread.restype = wt.HANDLE
k32.OpenThread.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
THREAD_QUERY_INFORMATION = 0x0040
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010
TH32CS_SNAPTHREAD = 0x00000004
MEM_COMMIT = 0x1000
MEM_PRIVATE = 0x20000
MEM_IMAGE = 0x1000000
MEM_MAPPED = 0x40000
PAGE_EXECUTE = 0x10
PAGE_EXECUTE_READ = 0x20
PAGE_EXECUTE_READWRITE = 0x40
PAGE_EXECUTE_WRITECOPY = 0x80
EXECUTABLE = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY
PAGE_GUARD = 0x100
PAGE_NOACCESS = 0x01


class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", wt.DWORD), ("__alignment1", wt.DWORD),
                ("RegionSize", ctypes.c_size_t), ("State", wt.DWORD),
                ("Protect", wt.DWORD), ("Type", wt.DWORD), ("__alignment2", wt.DWORD)]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
                ("hModule", wt.HMODULE), ("szModule", wt.WCHAR * 256),
                ("szExePath", wt.WCHAR * 260)]


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ThreadID", wt.DWORD),
                ("th32OwnerProcessID", wt.DWORD), ("tpBasePri", wt.LONG),
                ("tpDeltaPri", wt.LONG), ("dwFlags", wt.DWORD)]


def modules(pid):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    out = []
    e = MODULEENTRY32W()
    e.dwSize = ctypes.sizeof(MODULEENTRY32W)
    ok = k32.Module32FirstW(snap, ctypes.byref(e))
    while ok:
        out.append(((e.modBaseAddr or 0), e.modBaseSize, e.szModule))
        ok = k32.Module32NextW(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


def owner_of(address, mods):
    for base, size, name in mods:
        if base <= address < base + size:
            return name
    return None


def executable_regions(handle):
    """Yield (base, size, protect, type) for committed executable regions."""
    address = 0
    mbi = MEMORY_BASIC_INFORMATION()
    limit = 0x7FFFFFFF0000
    while address < limit:
        got = k32.VirtualQueryEx(handle, ctypes.c_void_p(address), ctypes.byref(mbi),
                                 ctypes.sizeof(mbi))
        if not got:
            break
        base = mbi.BaseAddress or 0
        size = mbi.RegionSize or 0
        if size == 0:
            break
        if (mbi.State == MEM_COMMIT and (mbi.Protect & EXECUTABLE)
                and not (mbi.Protect & PAGE_GUARD) and mbi.Protect != PAGE_NOACCESS):
            yield base, size, mbi.Protect, mbi.Type
        address = base + size
        if address <= base:
            break


def thread_start(tid):
    h = k32.OpenThread(THREAD_QUERY_INFORMATION, False, tid)
    if not h:
        return None
    addr = ctypes.c_void_p()
    ret = wt.ULONG()
    status = ntdll.NtQueryInformationThread(wt.HANDLE(h), 9,  # ThreadQuerySetWin32StartAddress
                                           ctypes.byref(addr), ctypes.sizeof(addr),
                                           ctypes.byref(ret))
    k32.CloseHandle(h)
    if status != 0:
        return None
    return addr.value or 0


def threads(pid):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    out = []
    e = THREADENTRY32()
    e.dwSize = ctypes.sizeof(THREADENTRY32)
    ok = k32.Thread32First(snap, ctypes.byref(e))
    while ok:
        if e.th32OwnerProcessID == pid:
            out.append(e.th32ThreadID)
        ok = k32.Thread32Next(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


PROTECT = {PAGE_EXECUTE: "X", PAGE_EXECUTE_READ: "RX", PAGE_EXECUTE_READWRITE: "RWX",
           PAGE_EXECUTE_WRITECOPY: "RWC"}
TYPES = {MEM_PRIVATE: "PRIVATE", MEM_IMAGE: "IMAGE", MEM_MAPPED: "MAPPED"}


def main():
    pid = int(sys.argv[1]) if len(sys.argv) > 1 else 24448
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        print(f"OpenProcess {pid} failed {ctypes.get_last_error()}")
        return 1
    mods = modules(pid)
    print(f"pid {pid}: {len(mods)} modules")

    private_exec = []
    for base, size, protect, mtype in executable_regions(h):
        tag = TYPES.get(mtype, f"type0x{mtype:X}")
        if mtype in (MEM_IMAGE, MEM_MAPPED):
            continue
        if base < 0x10000:
            continue
        # JIT and .NET heaps show up as private executable too; those are usually
        # write+exec and mapped from a file section, so keep the raw list for
        # manual review instead of declaring an injection outright.
        private_exec.append((base, size, protect, tag))

    print(f"private executable regions: {len(private_exec)}")
    for base, size, protect, tag in private_exec[:40]:
        print(f"  0x{base:012X} size 0x{size:X} {PROTECT.get(protect, hex(protect))} {tag}")

    print("threads:")
    suspicious = 0
    for tid in threads(pid):
        addr = thread_start(tid)
        if addr is None:
            print(f"  tid {tid}: start unknown")
            continue
        mod = owner_of(addr, mods)
        if mod is None:
            suspicious += 1
            print(f"  tid {tid}: start 0x{addr:012X}  <-- NOT in any module")
        else:
            print(f"  tid {tid}: start 0x{addr:012X}  {mod}")
    print(f"threads with unbacked start address: {suspicious}")
    k32.CloseHandle(h)
    return 0


if __name__ == "__main__":
    sys.exit(main())
