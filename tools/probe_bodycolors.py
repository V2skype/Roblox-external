"""Read-only probe of the local character's appearance instances on the live client.

usage: python tools/probe_bodycolors.py <pid>
"""

import ctypes as C
import struct
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
from live_probe import open_process, module_base, read, q, u32, f32s, std_string, class_name, plausible_ptr

# Verified offsets for build version-c1f9d027352b4852 (offsets.live.ini, 2026-12-19)
VISUAL_ENGINE_POINTER = 0x8E87878
VISUAL_ENGINE_FAKE_DATA_MODEL = 0xAF0
FAKE_DATA_MODEL_REAL_DATA_MODEL = 0x1F8
PLAYERS_LOCAL_PLAYER = 0x118
PLAYER_MODEL_INSTANCE = 0x2D0
INSTANCE_CHILDREN_START = 0x70
CHILD_SLOT_STRIDE = 0x10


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


def main():
    pid = int(sys.argv[1])
    handle = open_process(pid)
    base, size = module_base(pid)
    print(f"pid={pid} base=0x{base:X} size={size}")
    visual = q(handle, base + VISUAL_ENGINE_POINTER)
    fake = q(handle, visual + VISUAL_ENGINE_FAKE_DATA_MODEL)
    dm = q(handle, fake + FAKE_DATA_MODEL_REAL_DATA_MODEL)
    print(f"visual=0x{visual:X} fake=0x{fake:X} dm=0x{dm:X} [{class_name(handle, dm)}]")
    players = None
    for child in children(handle, dm):
        if class_name(handle, child) == "Players":
            players = child
            break
    print(f"players=0x{players:X}" if players else "players not found")
    local = q(handle, players + PLAYERS_LOCAL_PLAYER)
    print(f"localPlayer=0x{local:X}")
    model = q(handle, local + PLAYER_MODEL_INSTANCE)
    print(f"model=0x{model:X}")
    for child in children(handle, model):
        cls = class_name(handle, child)
        name = std_string(handle, child + 0x68)
        print(f"  child 0x{child:X} [{cls}] {name!r}")
        if cls in ("BodyColors", "Shirt", "Pants", "ShirtGraphic", "Humanoid"):
            raw = read(handle, child, 0x140)
            if raw is None:
                print("    unreadable")
                continue
            for off in range(0, len(raw), 16):
                chunk = raw[off:off + 16]
                hexs = " ".join(f"{b:02X}" for b in chunk)
                floats = struct.unpack("<4f", chunk)
                fs = " ".join(f"{v: .4f}" for v in floats)
                print(f"    +0x{off:03X}: {hexs:<47} {fs}")


if __name__ == "__main__":
    main()
