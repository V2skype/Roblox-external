import ctypes, ctypes.wintypes as wt, struct, subprocess
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL
out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq RobloxPlayerBeta.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
pid = 0
for line in out.splitlines():
    p = [x.strip('"') for x in line.split('","')]
    if len(p) >= 2 and p[0] == "RobloxPlayerBeta.exe": pid = int(p[1]); break
h = k32.OpenProcess(0x0410, False, pid)
def rd(a,n):
    b=ctypes.create_string_buffer(n); g=ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(a), b, n, ctypes.byref(g)) or g.value!=n: return None
    return b.raw
def u64(a): b=rd(a,8); return struct.unpack("<Q",b)[0] if b else None
class ME32(ctypes.Structure):
    _fields_=[("dwSize",wt.DWORD),("th32ModuleID",wt.DWORD),("th32ProcessID",wt.DWORD),("GlblcntUsage",wt.DWORD),("ProccntUsage",wt.DWORD),("modBaseAddr",ctypes.c_void_p),("modBaseSize",wt.DWORD),("hModule",wt.HMODULE),("szModule",ctypes.c_char*256),("szExePath",ctypes.c_char*260)]
psapi=ctypes.WinDLL("psapi",use_last_error=True)
psapi.EnumProcessModulesEx.argtypes=[wt.HANDLE,ctypes.POINTER(wt.HMODULE),wt.DWORD,ctypes.POINTER(wt.DWORD),wt.DWORD]
psapi.GetModuleBaseNameW.argtypes=[wt.HANDLE,wt.HMODULE,wt.LPWSTR,wt.DWORD]
mods=(wt.HMODULE*512)(); need=wt.DWORD(0)
psapi.EnumProcessModulesEx(h,mods,ctypes.sizeof(mods),ctypes.byref(need),0x03)
base=0
for i in range(need.value//ctypes.sizeof(wt.HMODULE)):
    nb=ctypes.create_unicode_buffer(260); psapi.GetModuleBaseNameW(h,mods[i],nb,260)
    if nb.value.lower()=="robloxplayerbeta.exe": base=mods[i]; break
dm=u64(u64(base+0x940D350)+0x1F8); ws=u64(dm+0x168); cam=u64(ws+0x4D0)
u32=ctypes.WinDLL("user32")
best=[0,0]
@ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
def visit(hwnd,_):
    o=wt.DWORD(); u32.GetWindowThreadProcessId(hwnd, ctypes.byref(o))
    if o.value==pid and u32.IsWindowVisible(hwnd):
        r=wt.RECT(); u32.GetClientRect(hwnd, ctypes.byref(r))
        a=(r.right-r.left)*(r.bottom-r.top)
        if a>best[0]: best[0]=a; best[1]=hwnd
    return True
u32.EnumWindows(visit,0)
hwnd=best[1]
# find input object: scan children of dm for class 'MouseService'
def stdstr(o):
    size=u64(o+0x10); cap=u64(o+0x18)
    if size is None or cap is None or size==0 or size>64: return None
    a=o if cap<=15 else u64(o); b=rd(a,size); return b.decode('ascii','replace') if b else None
def cname(o):
    d=u64(o+0x18)
    if not d or d<0x10000: return None
    n=u64(d+0x08)
    if not n or n<0x10000: return None
    return stdstr(n)
def children(o):
    cont=u64(o+0x70)
    if not cont: return []
    b=u64(cont); e=u64(cont+8)
    if not (b and e and e>=b and (e-b)%0x10==0 and (e-b)<=0x10000): return []
    return [v for i in range((e-b)//0x10) if (v:=u64(b+i*0x10)) and v>0x10000]
io=0
for k in children(dm):
    if cname(k)=="MouseService":
        io=u64(k+0xE8) or 0
r=wt.RECT(); u32.GetClientRect(hwnd, ctypes.byref(r)); pt=wt.POINT(0,0); u32.ClientToScreen(hwnd, ctypes.byref(pt))
print(f"PID={pid} HWND={hwnd} CAM={hex(cam)} IO={hex(io)} CLIENT={r.right-r.left}x{r.bottom-r.top} AT={pt.x},{pt.y}")
