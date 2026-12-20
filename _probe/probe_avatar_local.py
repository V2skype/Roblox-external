"""Read-only probe of the local character's parts in the character's own upright frame.

Reads each body part's primitive position/size and the HumanoidRootPart's rotation, then
projects each part's offset into the character's yaw frame (x right, y up, z back) so the
ESP preview can mirror the live avatar's pose without the world rotation.

usage: python _probe/probe_avatar_local.py <pid>
"""

import math
import struct
import sys

import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
from live_probe import open_process, module_base, read, q, plausible_ptr

VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_ENGINE_FAKE_DATA_MODEL = 0xAF0
FAKE_DATA_MODEL_REAL_DATA_MODEL = 0x1F8
PLAYERS_LOCAL_PLAYER = 0x118
PLAYER_MODEL_INSTANCE = 0x2D0
INSTANCE_CHILDREN_START = 0x70
INSTANCE_NAME_CONTAINER = 0x68
CLASS_DESCRIPTOR = 0x18
CLASS_DESCRIPTOR_NAME = 0x08
BASE_PART_PRIMITIVE = 0x178
PRIMITIVE_POSITION = 0xD4
PRIMITIVE_SIZE = 0x1C4
PRIMITIVE_ROTATION = 0xB0
CHILD_SLOT_STRIDE = 0x10


def std_string(handle, address):
    size = q(handle, address + 0x10)
    cap = q(handle, address + 0x18)
    if size is None or cap is None or size == 0 or size > 96:
        return None
    pointer = q(handle, address) if cap > 15 else address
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
    return std_string(handle, obj) if plausible_ptr(obj) else None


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


def f32s(handle, address, count):
    data = read(handle, address, 4 * count)
    return None if data is None else struct.unpack("<%df" % count, data)


def main():
    pid = int(sys.argv[1])
    handle = open_process(pid)
    base, _ = module_base(pid)
    visual = q(handle, base + VISUAL_ENGINE_POINTER)
    fake = q(handle, visual + VISUAL_ENGINE_FAKE_DATA_MODEL)
    dm = q(handle, fake + FAKE_DATA_MODEL_REAL_DATA_MODEL)
    players = next((c for c in children(handle, dm) if class_name(handle, c) == "Players"), None)
    local = q(handle, players + PLAYERS_LOCAL_PLAYER)
    model = q(handle, local + PLAYER_MODEL_INSTANCE)
    print(f"pid={pid} model=0x{model:X}")

    parts = []
    for child in children(handle, model):
        cls = class_name(handle, child)
        if cls not in ("Part", "MeshPart"):
            continue
        prim = q(handle, child + BASE_PART_PRIMITIVE)
        if not plausible_ptr(prim):
            continue
        pos = f32s(handle, prim + PRIMITIVE_POSITION, 3)
        size = f32s(handle, prim + PRIMITIVE_SIZE, 3)
        rot = f32s(handle, prim + PRIMITIVE_ROTATION, 9)
        parts.append((instance_name(handle, child) or "?", pos, size, rot))

    root = next((p for p in parts if p[0] == "HumanoidRootPart"), None)
    if root is None:
        print("no HumanoidRootPart")
        return
    origin = root[1]
    rot = root[3]
    # Roblox CFrame rotation is row-major: right = column 0, up = column 1, back = column 2.
    right = (rot[0], rot[3], rot[6])
    up = (rot[1], rot[4], rot[7])
    back = (rot[2], rot[5], rot[8])
    # Drop the vertical component so a tilted character still projects onto the yaw frame.
    rx, rz = right[0], right[2]
    rl = math.hypot(rx, rz) or 1.0
    rx, rz = rx / rl, rz / rl
    fx, fz = rz, -rx  # forward = right rotated -90 degrees in xz

    print(f"root=({origin[0]:.3f},{origin[4] if False else origin[1]:.3f},{origin[2]:.3f}) "
          f"right=({rx:.3f},{rz:.3f}) up=({up[0]:.2f},{up[1]:.2f},{up[2]:.2f})")
    for name, pos, size, _ in parts:
        dx, dy, dz = pos[0] - origin[0], pos[1] - origin[1], pos[2] - origin[2]
        lx = dx * rx + dz * rz
        lz = dx * fx + dz * fz
        print(f"  {name:16s} local=({lx:+.3f},{dy:+.3f},{lz:+.3f}) size=({size[0]:.3f},{size[1]:.3f},{size[2]:.3f})")


if __name__ == "__main__":
    main()
