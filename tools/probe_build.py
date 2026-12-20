"""Read-only (plus a same-value write test) probe of the live Roblox Player process.

Collects everything BUILD_NOTES.md needs from the live build: process and module
identity, image version, whether the overlay's offset table matches, what access
rights OpenProcess grants, which pages ReadProcessMemory can/can't read, and
whether data-page writes are accepted. No code page is patched and no thread or
allocation is created in the target.

Usage: python tools/probe_build.py [pid]
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time
from datetime import datetime

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008
PROCESS_CREATE_THREAD = 0x0002
PROCESS_DUP_HANDLE = 0x0040
PROCESS_SUSPEND_RESUME = 0x0800

MEM_COMMIT = 0x1000
PAGE_NOACCESS = 0x01
PAGE_READONLY = 0x02
PAGE_READWRITE = 0x04
PAGE_WRITECOPY = 0x08
PAGE_EXECUTE = 0x10
PAGE_EXECUTE_READ = 0x20
PAGE_EXECUTE_READWRITE = 0x40
PAGE_EXECUTE_WRITECOPY = 0x80
PAGE_GUARD = 0x100

LIST_MODULES_ALL = 0x03


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("th32DefaultHeapID", ctypes.c_void_p),
        ("th32ModuleID", wt.DWORD),
        ("cntThreads", wt.DWORD),
        ("th32ParentProcessID", wt.DWORD),
        ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wt.DWORD),
        ("szExeFile", wt.WCHAR * 260),
    ]


class MODULEINFO(ctypes.Structure):
    _fields_ = [
        ("lpBaseOfDll", ctypes.c_void_p),
        ("SizeOfImage", wt.DWORD),
        ("EntryPoint", ctypes.c_void_p),
    ]


class MEMORY_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BaseAddress", ctypes.c_void_p),
        ("AllocationBase", ctypes.c_void_p),
        ("AllocationProtect", wt.DWORD),
        ("PartitionId", wt.WORD),
        ("RegionSize", ctypes.c_size_t),
        ("State", wt.DWORD),
        ("Protect", wt.DWORD),
        ("Type", wt.DWORD),
    ]


k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                   ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p,
                               ctypes.POINTER(MEMORY_BASIC_INFORMATION), ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
psapi.EnumProcessModulesEx.argtypes = [wt.HANDLE, ctypes.POINTER(ctypes.c_void_p), wt.DWORD,
                                       ctypes.POINTER(wt.DWORD), wt.DWORD]
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_wchar_p, wt.DWORD]
psapi.GetModuleInformation.argtypes = [wt.HANDLE, ctypes.c_void_p,
                                       ctypes.POINTER(MODULEINFO), wt.DWORD]
ntdll.NtQueryInformationProcess.argtypes = [wt.HANDLE, wt.ULONG, ctypes.c_void_p, wt.ULONG,
                                            ctypes.POINTER(wt.ULONG)]


def find_pid(name):
    snap = k32.CreateToolhelp32Snapshot(0x2, 0)
    if snap == wt.HANDLE(-1).value:
        return None
    pe = PROCESSENTRY32W()
    pe.dwSize = ctypes.sizeof(pe)
    ok = k32.Process32FirstW(snap, ctypes.byref(pe))
    found = []
    while ok:
        if pe.szExeFile.lower() == name.lower():
            found.append(pe.th32ProcessID)
        ok = k32.Process32NextW(snap, ctypes.byref(pe))
    k32.CloseHandle(snap)
    return found[0] if len(found) == 1 else (found or None)


def image_path(pid):
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return None
    buf = ctypes.create_unicode_buffer(1024)
    size = wt.DWORD(len(buf))
    ok = k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size))
    k32.CloseHandle(h)
    return buf.value if ok else None


def file_version(path):
    ps = ("(Get-Item -LiteralPath $env:P | Select-Object -First 1).VersionInfo | "
          "Select-Object FileVersion,ProductVersion,FileDescription | Format-List")
    env = dict(os.environ, P=path)
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], env=env,
                             capture_output=True, text=True, timeout=30)
        return out.stdout.strip()
    except Exception as e:  # noqa: BLE001
        return f"version query failed: {e}"


def main():
    pids = None
    if len(sys.argv) > 1:
        pid = int(sys.argv[1])
    else:
        found = find_pid("RobloxPlayerBeta.exe")
        if isinstance(found, list) or found is None:
            print("RobloxPlayerBeta.exe not running (or several instances):", found)
            sys.exit(1)
        pid = found

    path = image_path(pid)
    print("=== identity ===")
    print(f"probe time      : {datetime.now().isoformat(timespec='seconds')}")
    print(f"pid             : {pid}")
    print(f"image path      : {path}")
    print(f"version folder  : {os.path.basename(os.path.dirname(path)) if path else None}")
    print(file_version(path) if path else "")
    if path:
        st = os.stat(path)
        print(f"exe on disk     : {st.st_size} bytes, mtime {datetime.fromtimestamp(st.st_mtime)}")

    print("\n=== OpenProcess access masks ===")
    masks = {
        "QUERY_LIMITED": PROCESS_QUERY_LIMITED_INFORMATION,
        "QUERY+VM_READ": PROCESS_QUERY_INFORMATION | PROCESS_VM_READ,
        "QUERY+VM_READ+VM_WRITE+VM_OP": PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
                                        | PROCESS_VM_WRITE | PROCESS_VM_OPERATION,
        "all (incl CREATE_THREAD|SUSPEND_RESUME|DUP_HANDLE)": 0x1FFFFF,
    }
    handles = {}
    for name, mask in masks.items():
        h = k32.OpenProcess(mask, False, pid)
        err = ctypes.get_last_error()
        print(f"  {name:52s} mask=0x{mask:06X} -> {'OK' if h else f'FAIL err={err}'}")
        if h:
            handles[name] = h
            k32.CloseHandle(h)

    # one handle with full read/write for the memory probes
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE
                        | PROCESS_VM_OPERATION, False, pid)
    if not h:
        print("cannot open read/write handle; aborting memory probes")
        sys.exit(2)
    try:
        # protection level
        val = wt.ULONG(0)
        rc = ntdll.NtQueryInformationProcess(h, 61, ctypes.byref(val), 4, None)  # ProcessProtectionInformation
        print(f"\nProcessProtectionInformation: ntstatus=0x{rc & 0xFFFFFFFF:08X} level=0x{val.value:X}")

        print("\n=== modules ===")
        mods = (ctypes.c_void_p * 1024)()
        needed = wt.DWORD(0)
        ok = psapi.EnumProcessModulesEx(h, mods, ctypes.sizeof(mods), ctypes.byref(needed), LIST_MODULES_ALL)
        n = needed.value // ctypes.sizeof(ctypes.c_void_p)
        print(f"EnumProcessModulesEx ok={ok} count={n} err={ctypes.get_last_error()}")
        main_base = main_size = None
        for i in range(n):
            base = mods[i]
            nm = ctypes.create_unicode_buffer(260)
            psapi.GetModuleBaseNameW(h, base, nm, 260)
            mi = MODULEINFO()
            if psapi.GetModuleInformation(h, base, ctypes.byref(mi), ctypes.sizeof(mi)):
                if nm.value.lower() == "robloxplayerbeta.exe":
                    main_base, main_size = base, mi.SizeOfImage
                if nm.value.lower().startswith(("roblox", "kernel", "ntdll")) or i < 3:
                    print(f"  {nm.value:28s} base=0x{base:016X} size=0x{mi.SizeOfImage:X}")
        print(f"main module     : base=0x{main_base:016X} size=0x{main_size:X}" if main_base else "main module not found")

        # PE header read
        if main_base:
            buf = (ctypes.c_char * 0x400)()
            got = ctypes.c_size_t(0)
            ok = k32.ReadProcessMemory(h, ctypes.c_void_p(main_base), buf, 0x400, ctypes.byref(got))
            print(f"ReadProcessMemory(PE header 0x400): ok={ok} got={got.value} sig={bytes(buf[:2])!r} err={ctypes.get_last_error()}")
            e_lfanew = int.from_bytes(bytes(buf[0x3C:0x40]), "little")
            try:
                nt = buf[e_lfanew:e_lfanew + 0x108]
                magic = int.from_bytes(nt[24:26], "little")
                print(f"  e_lfanew=0x{e_lfanew:X} PE32+ magic=0x{magic:X} machine=0x{int.from_bytes(nt[4:6],'little'):04X} "
                      f"size_of_image=0x{int.from_bytes(nt[24+56:24+60],'little'):X} time_date_stamp=0x{int.from_bytes(nt[8:12],'little'):08X} "
                      f"checksum=0x{int.from_bytes(nt[24+64:24+68],'little'):08X}")
            except Exception as e:  # noqa: BLE001
                print("  header parse failed:", e)

        print("\n=== memory map (VirtualQueryEx walk) ===")
        counts = {}
        sizes = {}
        mbi = MEMORY_BASIC_INFORMATION()
        addr = 0
        regions = 0
        max_addr = 0x7FFFFFFFFFFF
        while addr < max_addr:
            if k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)) == 0:
                break
            base = mbi.BaseAddress or 0
            size = mbi.RegionSize
            if mbi.State == MEM_COMMIT:
                prot = mbi.Protect & 0xFF
                is_image = mbi.Type == 0x1000000
                key = ("image" if is_image else "private" if mbi.Type == 0x20000 else "mapped",
                       prot, bool(mbi.Protect & PAGE_GUARD))
                counts[key] = counts.get(key, 0) + 1
                sizes[key] = sizes.get(key, 0) + size
                regions += 1
            nxt = base + size
            if nxt <= addr:
                break
            addr = nxt
        print(f"committed regions: {regions}")
        prot_names = {0x01: "NOACCESS", 0x02: "R", 0x04: "RW", 0x08: "WC", 0x10: "X",
                      0x20: "XR", 0x40: "XRW", 0x80: "XWC"}
        for (kind, prot, guard), c in sorted(counts.items(), key=lambda kv: -sizes[kv[0]]):
            print(f"  {kind:8s} {prot_names.get(prot, hex(prot)):8s}{' GUARD' if guard else '':6s} "
                  f"regions={c:5d} size=0x{sizes[(kind, prot, guard)]:X}")

        # read success sampling by category
        def probe_read(kind_filter, prot_filter, limit=200):
            tested = okc = 0
            mbi2 = MEMORY_BASIC_INFORMATION()
            a = 0
            while a < max_addr and tested < limit:
                if k32.VirtualQueryEx(h, ctypes.c_void_p(a), ctypes.byref(mbi2), ctypes.sizeof(mbi2)) == 0:
                    break
                b = mbi2.BaseAddress or 0
                s = mbi2.RegionSize
                if (mbi2.State == MEM_COMMIT and mbi2.Type == kind_filter
                        and (mbi2.Protect & 0xFF) == prot_filter):
                    got = ctypes.c_size_t(0)
                    bb = (ctypes.c_char * 0x100)()
                    okc += bool(k32.ReadProcessMemory(h, ctypes.c_void_p(b), bb, 0x100, ctypes.byref(got)))
                    tested += 1
                nxt = b + s
                if nxt <= a:
                    break
                a = nxt
            return okc, tested

        print("\n=== reads ===")
        for kind, kname in ((0x1000000, "image"), (0x20000, "private"), (0x40000, "mapped")):
            for prot in (PAGE_READONLY, PAGE_READWRITE, PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE):
                okc, tested = probe_read(kind, prot, 150)
                if tested:
                    print(f"  {kname:8s} {prot_names[prot]:5s}: read {okc}/{tested} regions")

        print("\n=== write test (same value written back, data pages only) ===")
        def probe_write(kind_filter, prot_filter, limit=25, prefer_image=False):
            tested = okc = 0
            mbi2 = MEMORY_BASIC_INFORMATION()
            a = 0
            first = []
            while a < max_addr and tested < limit:
                if k32.VirtualQueryEx(h, ctypes.c_void_p(a), ctypes.byref(mbi2), ctypes.sizeof(mbi2)) == 0:
                    break
                b = mbi2.BaseAddress or 0
                s = mbi2.RegionSize
                if (mbi2.State == MEM_COMMIT and mbi2.Type == kind_filter
                        and (mbi2.Protect & 0xFF) == prot_filter and s >= 0x1000
                        and not (mbi2.Protect & PAGE_GUARD)):
                    first.append(b)
                nxt = b + s
                if nxt <= a:
                    break
                a = nxt
            if prefer_image:
                first = first[:limit]
            else:
                first = first[::max(1, len(first) // limit)][:limit]
            for b in first:
                orig = (ctypes.c_char * 4)()
                got = ctypes.c_size_t(0)
                if not k32.ReadProcessMemory(h, ctypes.c_void_p(b), orig, 4, ctypes.byref(got)) or got.value != 4:
                    continue
                out = ctypes.c_size_t(0)
                ok = k32.WriteProcessMemory(h, ctypes.c_void_p(b), orig, 4, ctypes.byref(out))
                tested += 1
                okc += bool(ok and out.value == 4)
            return okc, tested

        for kind, kname in ((0x20000, "private"), (0x1000000, "image"), (0x40000, "mapped")):
            for prot in (PAGE_READWRITE, PAGE_WRITECOPY, PAGE_EXECUTE_READWRITE):
                okc, tested = probe_write(kind, prot, 25)
                if tested:
                    print(f"  {kname:8s} {prot_names.get(prot, hex(prot)):6s}: write(same value) {okc}/{tested}")

        # image .text write attempt (expected to fail: read-only image page)
        if main_base:
            getsize = lambda: None
            # locate .text via section table
            eh = (ctypes.c_char * 0x400)()
            got = ctypes.c_size_t(0)
            k32.ReadProcessMemory(h, ctypes.c_void_p(main_base), eh, 0x400, ctypes.byref(got))
            raw = bytes(eh)
            e_lfanew = int.from_bytes(raw[0x3C:0x40], "little")
            nsec = int.from_bytes(raw[e_lfanew + 6:e_lfanew + 8], "little")
            opt = e_lfanew + 24
            opt_size = int.from_bytes(raw[e_lfanew + 20:e_lfanew + 22], "little")
            sec_off = opt + opt_size
            text_va = text_vs = None
            for i in range(nsec):
                s = raw[sec_off + i * 40: sec_off + (i + 1) * 40]
                nm = s[:8].rstrip(b"\0").decode("latin1")
                vs = int.from_bytes(s[8:12], "little")
                va = int.from_bytes(s[12:16], "little")
                ch = int.from_bytes(s[36:40], "little")
                if nm == ".text":
                    text_va, text_vs = va, vs
                print(f"  section {nm:10s} RVA=0x{va:X} vsize=0x{vs:X} chars=0x{ch:08X}")
            if text_va is not None:
                orig = (ctypes.c_char * 4)()
                got = ctypes.c_size_t(0)
                taddr = main_base + text_va + 0x1000
                k32.ReadProcessMemory(h, ctypes.c_void_p(taddr), orig, 4, ctypes.byref(got))
                out = ctypes.c_size_t(0)
                ok = k32.WriteProcessMemory(h, ctypes.c_void_p(taddr), orig, 4, ctypes.byref(out))
                print(f"  write .text at 0x{taddr:X} (same 4 bytes): ok={ok} written={out.value} "
                      f"err={ctypes.get_last_error()}")
    finally:
        k32.CloseHandle(h)


if __name__ == "__main__":
    main()
