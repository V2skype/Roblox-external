# Read-only: local-player chain on the live client (pid 34956 at time of writing).
import ctypes, ctypes.wintypes as wt, struct, subprocess
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL
out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq RobloxPlayerBeta.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
pids = []
for line in out.splitlines():
    p = [x.strip('"') for x in line.split('","')]
    if len(p) >= 2 and p[0] == "RobloxPlayerBeta.exe": pids.append(int(p[1]))
if not pids: raise SystemExit("not running")
pid = pids[0]
h = k32.OpenProcess(0x0410, False, pid)
def rd(a, n):
    b = ctypes.create_string_buffer(n); g = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(a), b, n, ctypes.byref(g)) or g.value != n: return None
    return b.raw
def u64(a): b = rd(a,8); return struct.unpack("<Q", b)[0] if b else None
def s16(a): b = rd(a,2); return struct.unpack("<h", b)[0] if b else None
def f32(a): b = rd(a,4); return struct.unpack("<f", b)[0] if b else None
class ME32(ctypes.Structure):
    _fields_ = [("dwSize",wt.DWORD),("th32ModuleID",wt.DWORD),("th32ProcessID",wt.DWORD),("GlblcntUsage",wt.DWORD),("ProccntUsage",wt.DWORD),("modBaseAddr",ctypes.c_void_p),("modBaseSize",wt.DWORD),("hModule",wt.HMODULE),("szModule",ctypes.c_char*256),("szExePath",ctypes.c_char*260)]
psapi = ctypes.WinDLL("psapi", use_last_error=True)
psapi.EnumProcessModulesEx.argtypes=[wt.HANDLE,ctypes.POINTER(wt.HMODULE),wt.DWORD,ctypes.POINTER(wt.DWORD),wt.DWORD]
psapi.GetModuleBaseNameW.argtypes=[wt.HANDLE,wt.HMODULE,wt.LPWSTR,wt.DWORD]
mods=(wt.HMODULE*512)(); need=wt.DWORD(0)
psapi.EnumProcessModulesEx(h,mods,ctypes.sizeof(mods),ctypes.byref(need),0x03)
base=0
for i in range(need.value//ctypes.sizeof(wt.HMODULE)):
    nb=ctypes.create_unicode_buffer(260); psapi.GetModuleBaseNameW(h,mods[i],nb,260)
    if nb.value.lower()=="robloxplayerbeta.exe": base=mods[i]; break
def stdstr(o):
    size=u64(o+0x10); cap=u64(o+0x18)
    if size is None or cap is None or size==0 or size>64: return None
    addr=o if cap<=15 else u64(o)
    b=rd(addr,size)
    return b.decode('ascii','replace') if b else None
def cname(o):
    d=u64(o+0x18)
    if not d or d<0x10000: return None
    n=u64(d+0x08)
    if not n or n<0x10000: return None
    return stdstr(n)
def name(o):
    return stdstr(o+0x68)
def children(o):
    cont=u64(o+0x70)
    if not cont: return []
    b=u64(cont); e=u64(cont+8)
    if not (b and e and e>=b and (e-b)%0x10==0 and (e-b)<=0x10000): return []
    outl=[]
    for i in range((e-b)//0x10):
        v=u64(b+i*0x10)
        if v and v>0x10000: outl.append(v)
    return outl
print("pid",pid,"base",hex(base))
dm=u64(u64(base+0x940D350)+0x1F8)
print("datamodel",hex(dm) if dm else None, "class", cname(dm) if dm else None, "name", name(dm) if dm else None)
ws=u64(dm+0x168) if dm else None
print("workspace",hex(ws) if ws else None)
kids=children(dm) if dm else []
players=None
for k in kids:
    if cname(k)=="Players": players=k; break
print("players",hex(players) if players else None)
if players:
    lp=u64(players+0x118)
    print("localplayer",hex(lp) if lp else None, "class", cname(lp) if lp else None, "name", name(lp) if lp else None)
    if lp:
        for off in (0x2D0, 0x310, 0x3EC, 0x39C):
            v=u64(lp+off) if off!=0x3EC and off!=0x39C else None
            if off==0x3EC:
                b=rd(lp+off,4); print(f"  +0x{off:X} int", struct.unpack('<i',b)[0] if b else None)
            elif off==0x39C:
                print(f"  +0x{off:X} fov", f32(lp+off))
            else:
                print(f"  +0x{off:X}", hex(v) if v else v, cname(v) if v and v>0x10000 else None, name(v) if v and v>0x10000 else None)
        m=u64(lp+0x2D0)
        if m:
            print("  model children:", [(hex(c), cname(c), name(c)) for c in children(m)[:10]])
    # is the local player in the children list? dump Player class names
    print("players children:", len(kids))
cam=u64(ws+0x4D0) if ws else None
if cam:
    r=rd(cam+0x284,4); w=struct.unpack('<I',r)[0] if r else 0
    print("camera",hex(cam),"viewport pair:",struct.unpack('<hh',struct.pack('<I',w)) if r else None,
          "dims", f32(cam+0x2C4), f32(cam+0x2C8), "type", rd(cam+0x120,1)[0] if rd(cam+0x120,1) else None,
          "subject", hex(u64(cam+0xB0) or 0), cname(u64(cam+0xB0)) if u64(cam+0xB0) else None)

# extra: all children of local model with classes, plus looking for Tool class and Backpack
if players:
    lp=u64(players+0x118)
    m=u64(lp+0x2D0) if lp else None
    if m:
        cs=children(m)
        print("local model children classes:", [(cname(c), (stdstr(c+0x68) if stdstr(c+0x68) else None)) for c in cs])
    for c in children(players):
        cn=cname(c)
        if cn in ("Backpack","PlayerGui","PlayerScripts"):
            print("player child", cn, "->", [ (cname(x), stdstr(x+0x68)) for x in children(c)[:12]])
    for k in children(u64(base+0x940D350) and dm):
        cn=cname(k)
        if cn in ("StarterPack",):
            print("starterpack ->", [ (cname(x), stdstr(x+0x68)) for x in children(k)[:12]])

for k in kids:
    if cname(k)=="MouseService":
        io=u64(k+0xE8)
        print("mouseservice",hex(k),"inputobj",hex(io) if io else None)
        if io:
            bb=rd(io+0xBC,8)
            print("  input+0xBC", struct.unpack('<2f',bb) if bb else None)
