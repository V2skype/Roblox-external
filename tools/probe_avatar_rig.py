"""Read-only probe of the local character's rig on the live client.

Lists every child of the local character Model: class, name, primitive size and position
(relative to HumanoidRootPart), so the ESP preview can render the real R15 / R6 avatar.

usage: python tools/probe_avatar_rig.py <pid>
"""

import struct
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
from live_probe import open_process, module_base, read, q, f32s, plausible_ptr

# Verified offsets for build version-c1f9d027352b4852 / 0.751.0.7511602 (offsets.live.ini, 2026-12-19)
VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_ENGINE_FAKE_DATA_MODEL = 0xAF0
FAKE_DATA_MODEL_REAL_DATA_MODEL = 0x1F8
PLAYERS_LOCAL_PLAYER = 0x118
PLAYER_MODEL_INSTANCE = 0x2D0
INSTANCE_CHILDREN_START = 0x70
INSTANCE_NAME_CONTAINER = 0x68
CLASS_DESCRIPTOR = 0x18
CLASS_DESCRIPTOR_NAME = 0x08
STD_STRING_SIZE = 0x10
STD_STRING_CAP = 0x18
BASE_PART_PRIMITIVE = 0x178
PRIMITIVE_POSITION = 0xD4
PRIMITIVE_SIZE = 0x1C4
PRIMITIVE_ROTATION = 0xB0
CHILD_SLOT_STRIDE = 0x10


def std_string(handle, address):
    size = q(handle, address + STD_STRING_SIZE)
    cap = q(handle, address + STD_STRING_CAP)
    if size is None or cap is None or size == 0 or size > 96:
        return None
    pointer = address
    if cap > 15:
        pointer = q(handle, address)
        if not plausible_ptr(pointer):
            return None
    data = read(handle, pointer, size)
    if data is None:
        return None
    try:
        return data.decode("ascii")
    except UnicodeDecodeError:
        return None


def instance_name(handle, instance):
    container = q(handle, instance + INSTANCE_NAME_CONTAINER)
    if plausible_ptr(container):
        name = std_string(handle, container)
        if name:
            return name
    return std_string(handle, instance + INSTANCE_NAME_CONTAINER)


def class_name(handle, instance):
    desc = q(handle, instance + CLASS_DESCRIPTOR)
    if not plausible_ptr(desc):
        return None
    obj = q(handle, desc + CLASS_DESCRIPTOR_NAME)
    if not plausible_ptr(obj):
        return None
    return std_string(handle, obj)


def children(handle, instance):
    container = q(handle, instance + INSTANCE_CHILDREN_START)
    if not plausible_ptr(container):
        return []
    begin = q(handle, container)
    end = q(handle, container + 8)
    if not plausible_ptr(begin) or not plausible_ptr(end) or end < begin:
        return []
    size = end - begin
    if size == 0 or size > 0x10000 or size % CHILD_SLOT_STRIDE:
        return []
    block = read(handle, begin, size)
    if block is None:
        return []
    out = []
    for i in range(size // CHILD_SLOT_STRIDE):
        obj = struct.unpack_from("<Q", block, i * CHILD_SLOT_STRIDE)[0]
        if plausible_ptr(obj):
            out.append(obj)
    return out


def vec3(handle, address):
    data = read(handle, address, 12)
    return None if data is None else struct.unpack("<3f", data)


def main():
    pid = int(sys.argv[1])
    handle = open_process(pid)
    base, _ = module_base(pid)
    visual = q(handle, base + VISUAL_ENGINE_POINTER)
    fake = q(handle, visual + VISUAL_ENGINE_FAKE_DATA_MODEL)
    dm = q(handle, fake + FAKE_DATA_MODEL_REAL_DATA_MODEL)
    players = None
    for child in children(handle, dm):
        if class_name(handle, child) == "Players":
            players = child
            break
    if players is None:
        print("Players service not found")
        return
    local = q(handle, players + PLAYERS_LOCAL_PLAYER)
    model = q(handle, local + PLAYER_MODEL_INSTANCE)
    print(f"pid={pid} base=0x{base:X}")
    print(f"localPlayer=0x{local:X} model=0x{model:X}")

    parts = []
    for child in children(handle, model):
        cls = class_name(handle, child)
        name = instance_name(handle, child)
        prim = q(handle, child + BASE_PART_PRIMITIVE) if cls in ("Part", "MeshPart", "WedgePart") else None
        if plausible_ptr(prim):
            pos = vec3(handle, prim + PRIMITIVE_POSITION)
            size = vec3(handle, prim + PRIMITIVE_SIZE)
            rot = f32s(handle, prim + PRIMITIVE_ROTATION, 9)
            parts.append((name or "?", cls, pos, size, rot))
        else:
            print(f"  child [{cls}] name={name!r} (no primitive)")

    root = next((p for p in parts if p[0] == "HumanoidRootPart"), None)
    origin = root[2] if root and root[2] else (0.0, 0.0, 0.0)
    print(f"root origin = ({origin[0]:.3f}, {origin[1]:.3f}, {origin[2]:.3f})")
    for name, cls, pos, size, rot in parts:
        if pos is None or size is None:
            print(f"  {name:20s} [{cls}] unreadable")
            continue
        rel = (pos[0] - origin[0], pos[1] - origin[1], pos[2] - origin[2])
        up = "up" if rot and rot[4] > 0.9 else "ROT"
        print(f"  {name:20s} [{cls:8s}] size=({size[0]:.3f},{size[1]:.3f},{size[2]:.3f}) "
              f"rel=({rel[0]:+.3f},{rel[1]:+.3f},{rel[2]:+.3f}) {up}")


if __name__ == "__main__":
    main()
