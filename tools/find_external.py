"""Locate a third-party external that is running next to the Roblox client.

Externals almost never run under their product name, so this enumerates every
top-level window (class, title, process) and every process image path, and flags
the ones that look like a user-dropped tool: exe outside Program Files/Windows,
or a window whose title/class mentions the product.

    python tools/find_external.py [keyword ...]
"""
import ctypes
import ctypes.wintypes as wt
import sys

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

user32.EnumWindows.argtypes = [ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM), wt.LPARAM]
user32.GetWindowTextLengthW.argtypes = [wt.HWND]
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.IsWindowVisible.argtypes = [wt.HWND]

kernel32.OpenProcess.restype = wt.HANDLE
kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]

ENUM_PROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def image_path(pid):
    h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return ""
    buf = ctypes.create_unicode_buffer(1024)
    size = wt.DWORD(1024)
    ok = kernel32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size))
    kernel32.CloseHandle(h)
    return buf.value if ok else ""


def windows():
    out = []

    def cb(hwnd, _):
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        n = user32.GetWindowTextLengthW(hwnd)
        title = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(hwnd, title, n + 1)
        cls = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, cls, 256)
        out.append((pid.value, hwnd, cls.value, title.value, bool(user32.IsWindowVisible(hwnd))))
        return True

    user32.EnumWindows(ENUM_PROC(cb), 0)
    return out


SUSPECT = ("\\downloads\\", "\\desktop\\", "\\appdata\\", "\\temp\\", "default project")


def main():
    keywords = [k.lower() for k in sys.argv[1:]] or ["matcha", "matrix", "silent"]
    rows = windows()
    seen = set()
    print("windows of interest:")
    for pid, hwnd, cls, title, visible in rows:
        if not title:
            continue
        path = image_path(pid)
        low = (title + " " + cls + " " + path).lower()
        hit = any(k in low for k in keywords) or any(s in path.lower() for s in SUSPECT)
        if not hit:
            continue
        key = (pid, cls, title)
        if key in seen:
            continue
        seen.add(key)
        print(f"  pid {pid:6d}  vis={int(visible)}  cls={cls!r:34} title={title!r}")
        print(f"          path: {path}")

    print("\nprocesses whose image sits in a user folder:")
    seen_pid = set()
    for pid, hwnd, cls, title, visible in rows:
        if pid in seen_pid:
            continue
        seen_pid.add(pid)
        path = image_path(pid)
        if any(s in path.lower() for s in SUSPECT) and ".exe" in path.lower():
            print(f"  pid {pid:6d}  {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
