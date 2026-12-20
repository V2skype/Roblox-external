# Read-only probe for candidate offsets from the Skid-Hub dump (0.751.0.7511594) against the live
# client (version-c1f9d027352b4852, RobloxPlayerBeta 0.751.0.7511602). Prints raw values only.
import ctypes
import ctypes.wintypes as wt
import struct
import subprocess
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wt.BOOL

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400

out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq RobloxPlayerBeta.exe", "/FO", "CSV", "/NH"],
                     capture_output=True, text=True).stdout
pids = []
for line in out.splitlines():
    parts = [p.strip('"') for p in line.split('","')]
    if len(parts) >= 2 and parts[0] == "RobloxPlayerBeta.exe":
        pids.append(int(parts[1]))
if not pids:
    print("no RobloxPlayerBeta.exe running")
    sys.exit(1)
pid = pids[0]

h = k32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, pid)
if not h:
    print("OpenProcess failed", ctypes.get_last_error())
    sys.exit(1)

def rd(addr, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)) or got.value != size:
        return None
    return buf.raw

def u64(a):
    b = rd(a, 8)
    return struct.unpack("<Q", b)[0] if b else None

def i64(a):
    b = rd(a, 8)
    return struct.unpack("<q", b)[0] if b else None

def i32(a):
    b = rd(a, 4)
    return struct.unpack("<i", b)[0] if b else None

def u8(a):
    b = rd(a, 1)
    return b[0] if b else None

def f32(a):
    b = rd(a, 4)
    return struct.unpack("<f", b)[0] if b else None

def vec3(a):
    b = rd(a, 12)
    return struct.unpack("<3f", b) if b else None

# module base of RobloxPlayerBeta.exe
import ctypes.wintypes
class PROCESSENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)), ("th32ModuleID", wt.DWORD),
                ("cntThreads", wt.DWORD), ("th32ParentProcessID", wt.DWORD), ("pcPriClassBase", ctypes.c_long),
                ("dwFlags", wt.DWORD), ("szExeFile", ctypes.c_char * 260)]
class MODULEENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD), ("modBaseAddr", ctypes.c_void_p),
                ("modBaseSize", wt.DWORD), ("hModule", wt.HMODULE), ("szModule", ctypes.c_char * 256),
                ("szExePath", ctypes.c_char * 260)]
psapi = ctypes.WinDLL("psapi", use_last_error=True)
psapi.EnumProcessModulesEx.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD, ctypes.POINTER(wt.DWORD), wt.DWORD]
psapi.EnumProcessModulesEx.restype = wt.BOOL
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]
psapi.GetModuleInformation.argtypes = [wt.HANDLE, wt.HMODULE, ctypes.c_void_p, wt.DWORD]
mods = (wt.HMODULE * 512)()
needed = wt.DWORD(0)
if not psapi.EnumProcessModulesEx(h, mods, ctypes.sizeof(mods), ctypes.byref(needed), 0x03):
    print("EnumProcessModulesEx failed", ctypes.get_last_error())
    sys.exit(1)
base = 0
for i in range(needed.value // ctypes.sizeof(wt.HMODULE)):
    nb = ctypes.create_unicode_buffer(260)
    psapi.GetModuleBaseNameW(h, mods[i], nb, 260)
    if nb.value.lower() == "robloxplayerbeta.exe":
        base = mods[i] or 0
        break
print(f"pid {pid} base 0x{base:X}")

def read_std_string(obj):
    size = u64(obj + 0x10)
    cap = u64(obj + 0x18)
    if size is None or cap is None or size == 0 or size > 64:
        return None
    addr = obj if cap <= 15 else u64(obj)
    b = rd(addr, size)
    if not b:
        return None
    try:
        return b.decode("ascii")
    except Exception:
        return None

def class_name(obj):
    d = u64(obj + 0x18)
    if not d or d < 0x10000:
        return None
    n = u64(d + 0x08)
    if not n or n < 0x10000:
        return None
    return read_std_string(n)

def children(obj):
    c = u64(obj + 0x70)
    if not c or c < 0x10000:
        return []
    begin = u64(c)
    end = u64(c + 8)
    if not begin or not end or end <= begin or (end - begin) > 0x10000 or (end - begin) % 0x10:
        return []
    res = []
    for off in range(begin, end, 0x10):
        v = u64(off)
        if v and v > 0x10000:
            res.append(v)
    return res

visual = u64(base + 0x8E87878)
fake = u64(visual + 0xAF0) if visual else None
dm = u64(fake + 0x1F8) if fake else None
print(f"visual 0x{visual:X} fake 0x{fake:X} datamodel 0x{dm:X} class={class_name(dm) if dm else None}")
if not dm:
    sys.exit(1)

print("--- DataModel dump fields ---")
print("CreatorId +0x198 :", i64(dm + 0x198))
print("GameId    +0x1A0 :", i64(dm + 0x1A0))
print("PlaceId   +0x1A8 :", i64(dm + 0x1A8))
print("PlaceVersion +0x1C4 :", i32(dm + 0x1C4))

svc = children(dm)
names = {}
for c in svc:
    cl = class_name(c)
    if cl:
        names.setdefault(cl, c)
print("services:", ", ".join(sorted(names.keys())))
workspace = names.get("Workspace") or u64(dm + 0x168)
lighting = names.get("Lighting")
players = names.get("Players")

if lighting:
    print("--- Lighting ---")
    print("ClockTime +0xB0 :", f32(lighting + 0xB0))
    print("Brightness +0x104 :", f32(lighting + 0x104))
    print("Ambient +0xB8 :", vec3(lighting + 0xB8))

if workspace:
    print("--- Workspace ---")
    print("GravityDirection +0x3A0 :", vec3(workspace + 0x3A0))
    cam = u64(workspace + 0x4D0)
    if cam:
        print(f"camera 0x{cam:X} class={class_name(cam)}")
        print("Camera.FieldOfView +0x128 :", f32(cam + 0x128), "(radians)")
        print("Camera.ViewportPoint +0x284 :", rd(cam + 0x284, 8).hex() if rd(cam + 0x284, 8) else None)
        print("Camera.CFrame@0xC0 :", vec3(cam + 0xC0), vec3(cam + 0xCC), vec3(cam + 0xD8), vec3(cam + 0xE4))
        print("camera children:", [class_name(x) for x in children(cam)][:10])

if players:
    lp = u64(players + 0x118)
    print(f"--- Player local 0x{lp:X} class={class_name(lp)} ---")
    print("Team +0x310 :", u64(lp + 0x310))
    print("TeamColor +0x3EC :", i32(lp + 0x3EC))
    print("CameraFov +0x39C :", f32(lp + 0x39C))
    model = u64(lp + 0x2D0)
    print(f"Model 0x{model:X}" if model else "model none")
    if model:
        kids = children(model)
        classes = {}
        for k in kids:
            cl = class_name(k)
            classes[cl] = classes.get(cl, 0) + 1
        print("model children:", classes)
        for k in kids:
            cl = class_name(k)
            if cl == "Humanoid":
                print(f"--- Humanoid 0x{k:X} ---")
                for name, off, kind in [("HipHeight", 0x188, "f"), ("JumpHeight", 0x198, "f"),
                                        ("JumpPower", 0x19C, "f"), ("WalkSpeed", 0x1C8, "f"),
                                        ("UseJumpPower", 0x1D9, "b"), ("Jump", 0x1D4, "b"),
                                        ("PlatformStand", 0x1D5, "b"), ("EvaluateStateMachine", 0x1D1, "b")]:
                    if kind == "f":
                        print(f"  {name} +0x{off:X} : {f32(k + off)}")
                    else:
                        print(f"  {name} +0x{off:X} : {u8(k + off)}")
                print("  WalkDirection +0x14C :", vec3(k + 0x14C))
                print("  TargetPoint +0x140 :", vec3(k + 0x140))
                print("  raw +0x1D0..0x1E0 :", rd(k + 0x1D0, 16).hex() if rd(k + 0x1D0, 16) else None)
            if cl == "BodyColors":
                print(f"--- BodyColors 0x{k:X} ---")
                for i in range(6):
                    rec = k + 0xA8 + i * 0x10
                    b = rd(rec, 16)
                    if not b:
                        print(f"  rec{i} unreadable")
                        continue
                    bid = struct.unpack("<I", b[:4])[0]
                    rgb = struct.unpack("<3f", b[4:16])
                    print(f"  rec{i} 0x{rec - k:X} brick={bid} rgb=({rgb[0]:.4f},{rgb[1]:.4f},{rgb[2]:.4f})")
