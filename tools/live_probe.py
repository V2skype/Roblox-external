"""Live structure probe for the external cheat.

Reads the client's own memory with ctypes so a new structure can be mapped before any
C++ is written. Everything it prints is measured on the running build, nothing is assumed.

usage: python tools/live_probe.py <pid> children|vm|parts
"""

import ctypes as C
import struct
import sys

kernel32 = C.WinDLL("kernel32", use_last_error=True)
psapi = C.WinDLL("psapi", use_last_error=True)

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
LIST_MODULES_ALL = 0x03

kernel32.OpenProcess.restype = C.c_void_p
kernel32.OpenProcess.argtypes = [C.c_uint32, C.c_int, C.c_uint32]
kernel32.ReadProcessMemory.argtypes = [
    C.c_void_p, C.c_void_p, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t)]


class MODULEENTRY32(C.Structure):
    _fields_ = [
        ("dwSize", C.c_uint32),
        ("th32ModuleID", C.c_uint32),
        ("th32ProcessID", C.c_uint32),
        ("GlblcntUsage", C.c_uint32),
        ("ProccntUsage", C.c_uint32),
        ("modBaseAddr", C.c_void_p),
        ("modBaseSize", C.c_uint32),
        ("hModule", C.c_void_p),
        ("szModule", C.c_char * 256),
        ("szExePath", C.c_char * 260),
    ]


def open_process(pid):
    handle = kernel32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, 0, pid)
    if not handle:
        raise OSError(C.get_last_error(), "OpenProcess failed")
    return handle


def module_base(pid, name=b"RobloxPlayerBeta.exe"):
    snap = kernel32.CreateToolhelp32Snapshot(0x00000008, pid)
    entry = MODULEENTRY32()
    entry.dwSize = C.sizeof(MODULEENTRY32)
    ok = kernel32.Module32First(snap, C.byref(entry))
    base = size = 0
    while ok:
        if entry.szModule.lower() == name.lower():
            base, size = entry.modBaseAddr, entry.modBaseSize
            break
        ok = kernel32.Module32Next(snap, C.byref(entry))
    kernel32.CloseHandle(snap)
    return base, size


def read(handle, address, size):
    buffer = C.create_string_buffer(size)
    got = C.c_size_t()
    if not kernel32.ReadProcessMemory(handle, C.c_void_p(address), buffer, size, C.byref(got)):
        return None
    if got.value != size:
        return None
    return buffer.raw


def q(handle, address):
    data = read(handle, address, 8)
    return None if data is None else struct.unpack("<Q", data)[0]


def u32(handle, address):
    data = read(handle, address, 4)
    return None if data is None else struct.unpack("<I", data)[0]


def f32s(handle, address, count):
    data = read(handle, address, 4 * count)
    return None if data is None else struct.unpack("<%df" % count, data)


def std_string(handle, address):
    """Roblox keeps instance names as a std::string at instance+0x68 (SSO or heap)."""
    size = q(handle, address + 0x10)
    cap = q(handle, address + 0x18)
    if size is None or cap is None or size == 0 or size > 96:
        return None
    pointer = address
    if cap > 15:
        pointer = q(handle, address)
        if not pointer:
            return None
    data = read(handle, pointer, size)
    if data is None:
        return None
    try:
        return data.decode("ascii")
    except UnicodeDecodeError:
        return None


def class_name(handle, instance):
    desc = q(handle, instance + 0x18)
    if not desc or desc < 0x10000:
        return None
    name_obj = q(handle, desc + 0x08)
    if not name_obj:
        return None
    return std_string(handle, name_obj)


CANON = 0x10000


def plausible_ptr(value):
    return value is not None and CANON < value < 0x7FFFFFFFFFFF


def chain(handle, base):
    visual = q(handle, base + 0x8A07518)
    if not plausible_ptr(visual):
        raise SystemExit("VisualEngine pointer did not resolve")
    fake = q(handle, visual + 0xAF0)
    data_model = q(handle, fake + 0x1F8) if plausible_ptr(fake) else None
    workspace = q(handle, data_model + 0x168) if plausible_ptr(data_model) else None
    camera = q(handle, workspace + 0x4A8) if plausible_ptr(workspace) else None
    return visual, fake, data_model, workspace, camera


def cmd_children(handle, base):
    visual, fake, data_model, workspace, camera = chain(handle, base)
    print(f"visual=0x{visual:X} fake=0x{fake:X} dm=0x{data_model:X} "
          f"ws=0x{workspace:X} cam=0x{camera:X}")
    for label, obj in (("DataModel", data_model), ("Workspace", workspace)):
        print(f"\n== {label} 0x{obj:X} [{class_name(handle, obj)}] ==")
        for start, end_off, cap_off in ((0x70, 0x78, 0x80), (0x70, 0x80, 0x78)):
            begin = q(handle, obj + start)
            end = q(handle, obj + end_off)
            cap = q(handle, obj + cap_off)
            if not plausible_ptr(begin) or not plausible_ptr(end):
                print(f"  layout begin=0x{start:X} end=0x{end_off:X}: not pointers")
                continue
            count = (end - begin) // 8
            if count < 0 or count > 0x4000:
                print(f"  layout begin=0x{start:X} end=0x{end_off:X}: count {count} rejected")
                continue
            names = []
            for index in range(min(count, 400)):
                child = q(handle, begin + index * 8)
                if not plausible_ptr(child):
                    names.append("<bad>")
                    continue
                names.append(f"{class_name(handle, child)}:{std_string(handle, child + 0x68)}")
            print(f"  layout begin=0x{start:X} end=0x{end_off:X} cap=0x{cap_off:X}: "
                  f"count={count} cap={cap}")
            print("   ", names[:40])


def cmd_vm(handle, base):
    visual, fake, data_model, workspace, camera = chain(handle, base)
    values = f32s(handle, visual + 0x1B0, 32)
    print("VisualEngine +0x1B0, 32 floats:")
    for row in range(8):
        chunk = values[row * 4:(row + 1) * 4]
        print("  ", "  ".join(f"{v: .5f}" for v in chunk))
    dims = f32s(handle, visual + 0xB10, 4)
    print("Dimensions +0xB10:", dims)
    print("Camera viewport size +0x2C4:", f32s(handle, camera + 0x2C4, 2) if camera else None)
    print("Camera FOV +0x128:", f32s(handle, camera + 0x128, 1) if camera else None)
    print("Camera subject +0xB0: 0x%X" % (q(handle, camera + 0xB0) or 0))


if __name__ == "__main__":
    pid = int(sys.argv[1])
    command = sys.argv[2] if len(sys.argv) > 2 else "children"
    process = open_process(pid)
    base, size = module_base(pid)
    print(f"pid={pid} base=0x{base:X} size={size}")
    if command == "children":
        cmd_children(process, base)
    elif command == "vm":
        cmd_vm(process, base)
