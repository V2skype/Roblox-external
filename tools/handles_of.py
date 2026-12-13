"""List the process handles a given process holds (access rights included).

Answers one question: does the external actually open the client for write access,
and through which handle. Needs SeDebugPrivilege, i.e. an elevated shell.

    python tools/handles_of.py <owner_pid> [target_pid]
"""
import ctypes
import ctypes.wintypes as wt
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")

k32.GetCurrentProcess.restype = wt.HANDLE
k32.OpenProcess.restype = wt.HANDLE
k32.GetProcessId.restype = wt.DWORD
k32.GetProcessId.argtypes = [wt.HANDLE]
k32.DuplicateHandle.argtypes = [wt.HANDLE, wt.HANDLE, wt.HANDLE,
                                ctypes.POINTER(wt.HANDLE), wt.DWORD, wt.BOOL, wt.DWORD]
k32.DuplicateHandle.restype = wt.BOOL
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD,
                                           ctypes.c_wchar_p, ctypes.POINTER(wt.DWORD)]
advapi32.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
ctypes.windll.shell32.IsUserAnAdmin.restype = wt.BOOL

STATUS_INFO_LENGTH_MISMATCH = 0xC0000004
SystemExtendedHandleInformation = 64

PROCESS_DUP_HANDLE = 0x0040


class LUID(ctypes.Structure):
    _fields_ = [("LowPart", wt.DWORD), ("HighPart", wt.LONG)]


class LUID_AND_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Luid", LUID), ("Attributes", wt.DWORD)]


class TOKEN_PRIVILEGES(ctypes.Structure):
    _fields_ = [("PrivilegeCount", wt.DWORD), ("Privileges", LUID_AND_ATTRIBUTES * 1)]


def is_elevated():
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def enable_debug():
    """Enable SeDebugPrivilege; returns (ok, detail)."""
    luid = LUID()
    if not advapi32.LookupPrivilegeValueW(None, "SeDebugPrivilege", ctypes.byref(luid)):
        return False, f"LookupPrivilegeValue failed {ctypes.get_last_error()}"

    tok = wt.HANDLE()
    TOKEN_ADJUST_PRIVILEGES = 0x20
    TOKEN_QUERY = 0x08
    if not advapi32.OpenProcessToken(k32.GetCurrentProcess(),
                                     TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                                     ctypes.byref(tok)):
        return False, f"OpenProcessToken failed {ctypes.get_last_error()}"

    tp = TOKEN_PRIVILEGES()
    tp.PrivilegeCount = 1
    tp.Privileges[0].Luid = luid
    tp.Privileges[0].Attributes = 2  # SE_PRIVILEGE_ENABLED
    ctypes.set_last_error(0)
    ok = advapi32.AdjustTokenPrivileges(tok, False, ctypes.byref(tp), 0, None, None)
    err = ctypes.get_last_error()
    k32.CloseHandle(tok)
    if not ok:
        return False, f"AdjustTokenPrivileges failed {err}"
    if err == 1300:  # ERROR_NOT_ALL_ASSIGNED
        return False, "privilege not held by this token (not elevated?)"
    return True, "enabled"


class SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX(ctypes.Structure):
    _fields_ = [("Object", ctypes.c_void_p), ("UniqueProcessId", ctypes.c_void_p),
                ("HandleValue", ctypes.c_void_p), ("GrantedAccess", wt.DWORD),
                ("CreatorBackTraceIndex", wt.WORD), ("ObjectTypeIndex", wt.WORD),
                ("HandleAttributes", wt.DWORD), ("Reserved", wt.DWORD)]


ACCESS = {
    0x0001: "QUERY_LIMITED", 0x0002: "QUERY_INFORMATION", 0x0008: "VM_OPERATION",
    0x0010: "VM_READ", 0x0020: "VM_WRITE", 0x0040: "DUP_HANDLE",
    0x0400: "QUERY_INFORMATION", 0x0800: "SUSPEND_RESUME", 0x1000: "SET_INFORMATION",
    0x100000: "SYNCHRONIZE",
}


def describe(access):
    if access == 0x1FFFFF:
        return "ALL_ACCESS(0x1FFFFF)"
    names = [n for bit, n in ACCESS.items() if access & bit]
    return ",".join(names) or f"0x{access:X}"


def main():
    owner = int(sys.argv[1])
    target = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    print(f"elevated: {is_elevated()}")
    ok, detail = enable_debug()
    print(f"SeDebugPrivilege: {ok} ({detail})")

    size = 1 << 20
    buf = None
    count = 0
    for _ in range(24):
        buf = ctypes.create_string_buffer(size)
        needed = wt.DWORD()
        status = ntdll.NtQuerySystemInformation(SystemExtendedHandleInformation, buf,
                                               size, ctypes.byref(needed))
        status &= 0xFFFFFFFF
        if status == STATUS_INFO_LENGTH_MISMATCH:
            size = max(size * 2, needed.value + 0x10000)
            continue
        if status != 0:
            print(f"NtQuerySystemInformation failed 0x{status:08X} (buffer {size})")
            return 1
        count = ctypes.c_size_t.from_buffer(buf).value
        break
    else:
        print("NtQuerySystemInformation kept returning INFO_LENGTH_MISMATCH")
        return 1

    entries = (SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX * count).from_buffer(buf, 16)
    print(f"system handles: {count}")

    mine = [e for e in entries if (e.UniqueProcessId or 0) == owner]
    print(f"handles held by pid {owner}: {len(mine)}")
    if not mine:
        print("nothing to inspect (wrong pid, or process exited)")
        return 0

    k32.OpenProcess.restype = wt.HANDLE
    ph = k32.OpenProcess(PROCESS_DUP_HANDLE, False, owner)
    if not ph:
        print(f"OpenProcess(DUP_HANDLE) on pid {owner} failed {ctypes.get_last_error()}")
        return 1

    found = 0
    dup_failed = 0
    non_process = 0
    self_handle = wt.HANDLE(k32.GetCurrentProcess() or 0)
    for e in mine:
        dup = wt.HANDLE()
        if not k32.DuplicateHandle(ph, wt.HANDLE(e.HandleValue),
                                   self_handle, ctypes.byref(dup),
                                   0, False, 0x2):
            dup_failed += 1
            continue
        got = k32.GetProcessId(dup)
        if not got:
            non_process += 1
            k32.CloseHandle(dup)
            continue
        name = ctypes.create_unicode_buffer(512)
        size2 = wt.DWORD(512)
        if k32.QueryFullProcessImageNameW(dup, 0, name, ctypes.byref(size2)):
            mark = "*" if (target == 0 or got == target) else " "
            print(f" {mark} handle 0x{e.HandleValue:X} -> pid {got} {name.value}")
            print(f"       access {describe(e.GrantedAccess)} (0x{e.GrantedAccess:X})")
            if target == 0 or got == target:
                found += 1
        else:
            print(f"  handle 0x{e.HandleValue:X} -> pid {got} (name unavailable)")
            found += 1 if (target == 0 or got == target) else 0
        k32.CloseHandle(dup)
    k32.CloseHandle(ph)
    print(f"duplicates failed: {dup_failed}, non-process handles: {non_process}")
    print(f"process handles reported: {found}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
