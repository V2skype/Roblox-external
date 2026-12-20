"""Find every process handle in the system that points at one target pid.

Answers a question an API breakpoint cannot: a tool that keeps one process handle
from startup and then writes through it never shows up in a per-call hook on the
wrong process, and a tool that writes through a mapped view makes no call at all.
The handle itself is the evidence.

    python tools/who_holds.py <target_pid> [--min-access 0x10]

Access rights of interest: 0x8 VM_OPERATION, 0x10 VM_WRITE, 0x20 VM_READ,
0x400 PROCESS_SUSPEND_RESUME, 0x1FFFFF all access. Needs SeDebugPrivilege
(elevated). Read-only: every handle is duplicated for inspection and closed.
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys

ntdll = ctypes.WinDLL("ntdll")
k32 = ctypes.WinDLL("kernel32", use_last_error=True)

SystemExtendedHandleInformation = 64
STATUS_INFO_LENGTH_MISMATCH = 0xC0000004
PROCESS_DUP_HANDLE = 0x0040
DUPLICATE_SAME_ACCESS = 0x0002

k32.GetCurrentProcess.restype = wt.HANDLE
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.GetProcessId.restype = wt.DWORD
k32.GetProcessId.argtypes = [wt.HANDLE]
k32.DuplicateHandle.argtypes = [wt.HANDLE, wt.HANDLE, wt.HANDLE,
                                ctypes.POINTER(wt.HANDLE), wt.DWORD, wt.BOOL, wt.DWORD]
k32.DuplicateHandle.restype = wt.BOOL
k32.CloseHandle.argtypes = [wt.HANDLE]


class HandleEntry(ctypes.Structure):
    _fields_ = [("ObjectAddress", ctypes.c_void_p),
                ("UniqueProcessId", ctypes.c_size_t),
                ("HandleValue", ctypes.c_size_t),
                ("GrantedAccess", ctypes.c_uint32),
                ("CreatorBackTraceIndex", ctypes.c_uint16),
                ("ObjectTypeIndex", ctypes.c_uint8),
                ("HandleAttributes", ctypes.c_uint32),
                ("Reserved", ctypes.c_uint32)]


class HandleTable(ctypes.Structure):
    _fields_ = [("NumberOfHandles", ctypes.c_size_t),
                ("Reserved", ctypes.c_size_t),
                ("Handles", HandleEntry * 1)]


def enable_debug_privilege() -> bool:
    adv = ctypes.WinDLL("advapi32")
    adv.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
    adv.OpenProcessToken.restype = wt.BOOL
    adv.LookupPrivilegeValueW.argtypes = [wt.LPCWSTR, wt.LPCWSTR, ctypes.c_void_p]
    adv.LookupPrivilegeValueW.restype = wt.BOOL
    adv.AdjustTokenPrivileges.argtypes = [wt.HANDLE, wt.BOOL, ctypes.c_void_p,
                                          wt.DWORD, ctypes.c_void_p, ctypes.c_void_p]
    adv.AdjustTokenPrivileges.restype = wt.BOOL
    tok = wt.HANDLE()
    if not adv.OpenProcessToken(k32.GetCurrentProcess(), 0x20 | 0x8, ctypes.byref(tok)):
        return False

    class LUID(ctypes.Structure):
        _fields_ = [("LowPart", wt.DWORD), ("HighPart", wt.LONG)]

    class LUID_AND_ATTRIBUTES(ctypes.Structure):
        _fields_ = [("Luid", LUID), ("Attributes", wt.DWORD)]

    class TOKEN_PRIVILEGES(ctypes.Structure):
        _fields_ = [("PrivilegeCount", wt.DWORD),
                    ("Privileges", LUID_AND_ATTRIBUTES * 1)]

    luid = LUID()
    if not adv.LookupPrivilegeValueW(None, "SeDebugPrivilege", ctypes.byref(luid)):
        return False
    tp = TOKEN_PRIVILEGES()
    tp.PrivilegeCount = 1
    tp.Privileges[0].Luid = luid
    tp.Privileges[0].Attributes = 0x2  # SE_PRIVILEGE_ENABLED
    ok = adv.AdjustTokenPrivileges(tok, False, ctypes.byref(tp), 0, None, None)
    k32.CloseHandle(tok)
    return bool(ok)


def snapshot_handles() -> tuple[bytes, int]:
    """Return the raw table and entry count, growing the buffer until it fits."""
    size = 1 << 22
    for _ in range(12):
        buf = ctypes.create_string_buffer(size)
        returned = wt.ULONG(0)
        st = ntdll.NtQuerySystemInformation(SystemExtendedHandleInformation,
                                            buf, size, ctypes.byref(returned))
        st &= 0xFFFFFFFF   # the call returns NTSTATUS; ctypes hands back a signed int
        if st == STATUS_INFO_LENGTH_MISMATCH:
            size = max(returned.value + (1 << 20), size * 2)
            continue
        if st != 0:
            raise OSError(f"NtQuerySystemInformation 0x{st & 0xFFFFFFFF:08x}")
        count = ctypes.c_size_t.from_buffer(buf).value
        return buf.raw, count
    raise OSError("handle table did not fit in the buffer")


def image_of(pid: int) -> str:
    h = k32.OpenProcess(0x1000, False, pid)
    if not h:
        return "?"
    buf = ctypes.create_unicode_buffer(1024)
    n = wt.DWORD(1024)
    k32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD,
                                               ctypes.c_wchar_p, ctypes.POINTER(wt.DWORD)]
    k32.QueryFullProcessImageNameW.restype = wt.BOOL
    name = "?"
    if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)):
        name = buf.value.rsplit("\\", 1)[-1]
    k32.CloseHandle(h)
    return name


def main(argv: list[str]) -> int:
    if len(argv) < 2 or not argv[1].isdigit():
        print(__doc__)
        return 1
    target = int(argv[1])
    min_access = 0x0008
    if "--min-access" in argv:
        min_access = int(argv[argv.index("--min-access") + 1], 0)

    if not enable_debug_privilege():
        print("warning: SeDebugPrivilege not enabled, results will be incomplete")

    raw, count = snapshot_handles()
    print(f"target pid {target} ({image_of(target)}), {count} handles system-wide")
    # Walk the raw table by offset. HandleTable.from_buffer_copy would copy only
    # the 56-byte header while the entries run past it.
    entry_size = 40
    fit = (len(raw) - 16) // entry_size
    if count > fit:
        print(f"warning: table claims {count} entries, buffer fits {fit}")
        count = fit

    self_proc = k32.GetCurrentProcess()
    me = k32.GetCurrentProcessId()
    dup_owner: dict[int, wt.HANDLE] = {}
    found: dict[tuple[int, int], int] = {}
    examined = 0
    for i in range(count):
        off = 16 + i * entry_size
        owner = struct.unpack_from("<Q", raw, off + 8)[0]
        handle_value = struct.unpack_from("<Q", raw, off + 16)[0]
        access = struct.unpack_from("<I", raw, off + 24)[0]
        if owner == 0 or owner == me or access == 0:
            continue
        if access & min_access != min_access:
            continue
        howner = dup_owner.get(owner)
        if howner is None:
            if owner in dup_owner:
                continue
            howner = k32.OpenProcess(PROCESS_DUP_HANDLE, False, owner)
            dup_owner[owner] = howner
            if not howner:
                continue
        dup = wt.HANDLE()
        if not k32.DuplicateHandle(howner, wt.HANDLE(handle_value), self_proc,
                                   ctypes.byref(dup), 0, False, DUPLICATE_SAME_ACCESS):
            continue
        examined += 1
        got = k32.GetProcessId(dup)
        k32.CloseHandle(dup)
        if got == target:
            key = (owner, access)
            found[key] = found.get(key, 0) + 1

    for h in dup_owner.values():
        if h:
            k32.CloseHandle(h)

    print(f"{examined} candidate handles inspected")
    if not found:
        print("NO process handle points at the target")
        return 0
    for (owner, access), n in sorted(found.items(), key=lambda x: -x[1]):
        rights = []
        if access & 0x0010:
            rights.append("VM_WRITE")
        if access & 0x0008:
            rights.append("VM_OPERATION")
        if access & 0x0020:
            rights.append("VM_READ")
        if access & 0x0400:
            rights.append("SUSPEND_RESUME")
        if access & 0x1FFFFF == 0x1FFFFF:
            rights.append("ALL_ACCESS")
        print(f"  pid {owner:<6} {image_of(owner):<28} access={access:#08x} "
              f"{','.join(rights) or '-'} x{n}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
