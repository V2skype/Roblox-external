"""Verify a stored image page against the live process, byte for byte.

Why this exists: a stored image can be *tampered*, not just incomplete. Matcha's
image was collected from a running process, and parts of it contain byte runs that cannot
execute - e.g. straight-line code that reads `mov eax, 0xd0958d48` followed by
`add byte [rax], al`, which would fault with rax holding that immediate. Either the
protector rewrites those bytes between execution and the dump, or the page was captured
mid-patch. A single dump cannot tell which; a second read of the same page can.

This tool reads the given virtual addresses from the live process, compares them against
`image.bin`, and prints every differing byte with both decodings, so a tampered page is
obvious. Read-only: QUERY_INFORMATION | VM_READ. It re-launches itself elevated when
needed, because the target runs as administrator.

    python tools/pageverify.py <image.bin> <module.exe> 0x1400ffe00 0x140100200
    python tools/pageverify.py <image.bin> <module.exe> --range 0x1400ff000 0x140100000

Exit status: 0 when every requested page matches, 1 when any byte differs.
"""
import ctypes
import ctypes.wintypes as w
import os
import struct
import sys

try:
    import capstone
except ImportError:
    raise SystemExit("capstone missing: python -m pip install capstone")

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = w.HANDLE
k32.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.CloseHandle.argtypes = [w.HANDLE]
k32.CreateToolhelp32Snapshot.restype = w.HANDLE

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
TH32CS_SNAPMODULE = 0x8
TH32CS_SNAPMODULE32 = 0x10
PAGE = 0x1000


class MODULEENTRY32(ctypes.Structure):
    _fields_ = [
        ("dwSize", w.DWORD), ("th32ModuleID", w.DWORD), ("th32ProcessID", w.DWORD),
        ("GlblcntUsage", w.DWORD), ("ProccntUsage", w.DWORD),
        ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", w.DWORD),
        ("hModule", w.HMODULE), ("szModule", w.CHAR * 256), ("szExePath", w.CHAR * 260),
    ]


def is_admin():
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def relaunch_elevated():
    params = " ".join(f'"{a}"' for a in sys.argv)
    rc = ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, params,
                                             os.getcwd(), 1)
    if rc <= 32:
        print(f"elevation failed (ShellExecuteW rc={rc})")
        return 2
    return 0


def find_module(pid, name):
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    if not snap or snap == w.HANDLE(-1).value:
        return None
    me = MODULEENTRY32()
    me.dwSize = ctypes.sizeof(MODULEENTRY32)
    try:
        ok = k32.Module32First(w.HANDLE(snap), ctypes.byref(me))
        while ok:
            if me.szModule.decode(errors="replace").lower() == name.lower():
                return me.modBaseAddr or 0, me.modBaseSize
            ok = k32.Module32Next(w.HANDLE(snap), ctypes.byref(me))
    finally:
        k32.CloseHandle(w.HANDLE(snap))
    return None


def find_pid(image):
    snap = k32.CreateToolhelp32Snapshot(2, 0)  # TH32CS_SNAPPROCESS
    if not snap or snap == w.HANDLE(-1).value:
        return None
    class PE(ctypes.Structure):
        _fields_ = [("dwSize", w.DWORD), ("cntUsage", w.DWORD), ("th32ProcessID", w.DWORD),
                    ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
                    ("th32ModuleID", w.DWORD), ("cntThreads", w.DWORD),
                    ("th32ParentProcessID", w.DWORD), ("pcPriClassBase", ctypes.c_long),
                    ("dwFlags", w.DWORD), ("szExeFile", w.CHAR * 260)]
    pe = PE()
    pe.dwSize = ctypes.sizeof(PE)
    found = None
    ok = k32.Process32First(w.HANDLE(snap), ctypes.byref(pe))
    while ok:
        if pe.szExeFile.decode(errors="replace").lower() == image.lower():
            found = pe.th32ProcessID
            break
        ok = k32.Process32Next(w.HANDLE(snap), ctypes.byref(pe))
    k32.CloseHandle(w.HANDLE(snap))
    return found


def read_mem(handle, addr, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t(0)
    ok = k32.ReadProcessMemory(handle, ctypes.c_void_p(addr), buf, size, ctypes.byref(got))
    return buf.raw[:got.value] if ok else b""


def first_insn(blob, va):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    for ins in md.disasm(blob, va):
        return f"{ins.mnemonic} {ins.op_str}".strip()
    return "<undecodable>"


def main(argv):
    if len(argv) < 4:
        raise SystemExit(__doc__)
    image_path, module = argv[1], argv[2]
    targets = []
    if argv[3] == "--range":
        lo, hi = int(argv[4], 16), int(argv[5], 16)
        targets = list(range(lo & ~0xFFF, hi, PAGE))
    else:
        seen = set()
        for a in argv[3:]:
            page = int(a, 16) & ~0xFFF
            if page not in seen:
                seen.add(page)
                targets.append(page)

    # Check the target exists first: elevating for a process that is not running just
    # leaves a UAC prompt on screen for nothing.
    pid = find_pid(module)
    if not pid:
        raise SystemExit(f"{module} is not running")

    handle = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not handle and not is_admin():
        # Only now is elevation actually required (ERROR_ACCESS_DENIED = 5).
        print(f"OpenProcess failed ({ctypes.get_last_error()}), elevating ...")
        return relaunch_elevated()
    if not handle:
        raise SystemExit(f"OpenProcess failed: {ctypes.get_last_error()}")
    mod = find_module(pid, module)
    if not mod:
        raise SystemExit(f"cannot locate module {module} in pid {pid}")
    base, size = mod
    print(f"pid {pid}, {module} base {base:#x} size {size:#x}")

    stored = open(image_path, "rb").read()
    bad = 0
    try:
        for page in targets:
            rva = page - base
            if rva < 0 or rva + PAGE > size:
                print(f"{page:#x}: outside module, skipped")
                continue
            old = stored[rva:rva + PAGE]
            new = read_mem(handle, page, PAGE)
            if not new:
                print(f"{page:#x}: unreadable (page not committed?)")
                continue
            diffs = [(i, old[i], new[i]) for i in range(min(len(old), len(new))) if old[i] != new[i]]
            print(f"\n=== page {page:#x}  stored {len(old)} B, live {len(new)} B, "
                  f"{len(diffs)} differing byte(s)")
            if not diffs:
                continue
            bad += 1
            runs = []
            for i, a, b in diffs:
                if runs and i == runs[-1][1] + 1:
                    runs[-1][1] = i
                else:
                    runs.append([i, i])
            for start, end in runs[:40]:
                live_run = new[max(0, start - 8):end + 9]
                live_va = page + max(0, start - 8)
                stored_run = old[max(0, start - 8):end + 9]
                print(f"  +{start:#06x}..{end:#06x} ({end - start + 1} B)")
                print(f"    stored {stored_run.hex()}")
                print(f"    live   {live_run.hex()}")
                print(f"    stored@{-8 if start >= 8 else 0} -> {first_insn(stored_run, live_va)}")
                print(f"    live  @{-8 if start >= 8 else 0} -> {first_insn(live_run, live_va)}")
            if len(runs) > 40:
                print(f"  ... {len(runs) - 40} more runs")
    finally:
        k32.CloseHandle(handle)
    print(f"\n{len(targets)} page(s) checked, {bad} differ")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
