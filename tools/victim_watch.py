"""Watches every player's part positions at high rate and reports transient jumps.

Read-only. Resolves the same chain, children lists and primitive fields as src/game.cpp
(offsets are parsed from src/offsets_roblox.hpp, never duplicated here), then polls the
Primitive.Position of each player's parts and of the camera. A part that moves far in a
single sample and returns to where it was shortly after is a transient write, not physics.

For each such hop the tool reports whether the new position fell on the camera ray:

    HOP t=12.345 player=SomeOne part=HumanoidRootPart prev=(1.0,2.0,3.0)
        new=(41.2,7.8,19.4) move=38.6 studs ray_perp=0.42 ray_along=112.3 on_ray=yes
        back_after=13.2 ms

on_ray=yes means the part was moved onto the crosshair ray and then put back. That is the
magic-bullet mechanism (the client's own raycast then hits the moved part); the client needs
no camera or mouse change for it. on_ray=no with a large ray_along means the part was moved
somewhere else, which needs a different explanation.

Usage:
    python tools/victim_watch.py [seconds] [out.log] [--threshold 1.5] [--pid N]
"""

import ctypes
import ctypes.wintypes as wt
import math
import struct
import sys
import time

import silent_capture as sc

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010

# Offsets not in silent_capture.offsets()'s short list; parsed from the same header.
EXTRA_NAMES = [
    "DataModelServiceList", "ServiceEntryStride", "PlayersLocalPlayer", "PlayerModelInstance",
    "InstanceClassDescriptor", "ClassDescriptorName", "InstanceNameContainer", "StdStringSize",
    "StdStringCapacity", "InstanceChildrenStart", "ChildSlotStride", "ChildSlotObject",
    "BasePartPrimitive", "PrimitivePosition", "CameraPosition", "CameraRotation",
    "CameraViewport", "CameraViewportSize", "WorkspaceWorld",
]


def parse_offsets(path="src/offsets_roblox.hpp"):
    import re
    out = dict(sc.offsets(path))
    text = open(path, "r", encoding="utf-8", errors="ignore").read()
    for name in EXTRA_NAMES:
        m = re.search(r"inline\s+uintptr_t\s+" + name + r"\s*=\s*(0x[0-9A-Fa-f]+)", text)
        if m:
            out[name] = int(m.group(1), 16)
        else:
            raise SystemExit("offset %s not found in %s" % (name, path))
    return out


def canonical(p):
    return p is not None and 0x10000 < p < 0x800000000000


def read_ptr(h, address):
    d = sc.read(h, address, 8)
    return None if d is None else struct.unpack("<Q", d)[0]


def read_f32s(h, address, count):
    d = sc.read(h, address, 4 * count)
    return None if d is None else struct.unpack("<%df" % count, d)


def read_std_string(h, address, O):
    size = read_ptr(h, address + O["StdStringSize"])
    cap = read_ptr(h, address + O["StdStringCapacity"])
    if size is None or cap is None or size == 0 or size > 64:
        return None
    data = address
    if cap > 15:
        data = read_ptr(h, address)
        if not canonical(data):
            return None
    d = sc.read(h, data, size)
    if d is None:
        return None
    try:
        text = d.decode("ascii")
    except UnicodeDecodeError:
        return None
    if any(c < " " or c > "~" for c in text):
        return None
    return text


def class_name(h, inst, O):
    desc = read_ptr(h, inst + O["InstanceClassDescriptor"])
    if not canonical(desc):
        return None
    name_obj = read_ptr(h, desc + O["ClassDescriptorName"])
    if not canonical(name_obj):
        return None
    return read_std_string(h, name_obj, O)


def instance_name(h, inst, O):
    container = read_ptr(h, inst + O["InstanceNameContainer"])
    if canonical(container):
        text = read_std_string(h, container, O)
        if text:
            return text
    return read_std_string(h, inst + O["InstanceNameContainer"], O)


def children(h, inst, O):
    if not canonical(inst):
        return []
    container = read_ptr(h, inst + O["InstanceChildrenStart"])
    if not canonical(container):
        return []
    begin, end = read_ptr(h, container), read_ptr(h, container + 8)
    if not canonical(begin) or not canonical(end) or end < begin:
        return []
    size = end - begin
    stride = O["ChildSlotStride"]
    if size == 0 or size > 0x20000 or size % stride:
        return []
    raw = sc.read(h, begin, size)
    if raw is None:
        return []
    out = []
    for at in range(0, size, stride):
        obj = struct.unpack_from("<Q", raw, at + O["ChildSlotObject"])[0]
        if canonical(obj):
            out.append(obj)
    return out


def resolve(h, base, O):
    """Returns dict with datamodel, workspace, camera, players, local player, or None."""
    visual = read_ptr(h, base + O["VisualEnginePointer"])
    datamodel = None
    if canonical(visual):
        fake = read_ptr(h, visual + O["VisualEngineFakeDataModel"])
        if canonical(fake):
            datamodel = read_ptr(h, fake + O["FakeDataModelRealDataModel"])
    if not canonical(datamodel):
        return None
    workspace = read_ptr(h, datamodel + O["DataModelWorkspace"])
    if not canonical(workspace):
        return None
    camera = read_ptr(h, workspace + O["WorkspaceCurrentCamera"])

    vector = datamodel + O["DataModelServiceList"]
    begin, end = read_ptr(h, vector), read_ptr(h, vector + 8)
    players = 0
    if canonical(begin) and canonical(end) and 0 < end - begin <= 0x4000:
        raw = sc.read(h, begin, end - begin)
        if raw is not None:
            for at in range(0, len(raw) - 15, O["ServiceEntryStride"]):
                obj = struct.unpack_from("<Q", raw, at)[0]
                if not canonical(obj):
                    continue
                if class_name(h, obj, O) == "Players":
                    players = obj
                    break
    local = 0
    if players:
        local = read_ptr(h, players + O["PlayersLocalPlayer"]) or 0
    return {"visual": visual, "datamodel": datamodel, "workspace": workspace,
            "camera": camera, "players": players, "local": local}


def watch_targets(h, session, O):
    """Every player's parts, as (player name, part name, primitive+PrimitivePosition)."""
    targets = []
    for player in children(h, session["players"], O):
        if class_name(h, player, O) != "Player":
            continue
        name = instance_name(h, player, O) or "?"
        character = read_ptr(h, player + O["PlayerModelInstance"])
        if not canonical(character):
            continue
        for part in children(h, character, O):
            cls = class_name(h, part, O)
            if cls not in ("Part", "MeshPart"):
                continue
            primitive = read_ptr(h, part + O["BasePartPrimitive"])
            if not canonical(primitive):
                continue
            part_name = instance_name(h, part, O) or "?"
            targets.append({
                "player": name,
                "part": part_name,
                "prim": primitive,
                "pos": primitive + O["PrimitivePosition"],
                "local": player == session["local"],
                "last": None,
                "hop": None,
            })
    return targets


def ray_metrics(eye, look, point):
    v = (point[0] - eye[0], point[1] - eye[1], point[2] - eye[2])
    along = v[0] * look[0] + v[1] * look[1] + v[2] * look[2]
    perp2 = (v[0] ** 2 + v[1] ** 2 + v[2] ** 2) - along * along
    return along, math.sqrt(max(perp2, 0.0))


def dist(a, b):
    return math.sqrt((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2)


def main():
    args = [a for a in sys.argv[1:]]
    threshold = 1.5
    pid = 0
    if "--threshold" in args:
        i = args.index("--threshold")
        threshold = float(args[i + 1])
        del args[i:i + 2]
    if "--pid" in args:
        i = args.index("--pid")
        pid = int(args[i + 1])
        del args[i:i + 2]
    seconds = float(args[0]) if len(args) > 0 else 30.0
    out_path = args[1] if len(args) > 1 else "matcha_victim.log"

    if not pid:
        pid = sc.pid_of()
    if not pid:
        raise SystemExit("RobloxPlayerBeta.exe is not running")
    base = sc.module_base(pid)
    O = parse_offsets()
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        raise SystemExit("OpenProcess failed (error %d)" % ctypes.get_last_error())

    session = resolve(h, base, O)
    if session is None:
        raise SystemExit("chain did not resolve (client at a loading screen?)")
    if not canonical(session["camera"]):
        raise SystemExit("Workspace.CurrentCamera is null")

    targets = watch_targets(h, session, O)
    if not targets:
        raise SystemExit("no player parts resolved (empty server or still loading)")
    players = sorted({t["player"] for t in targets if not t["local"]})
    print("pid %d  camera %#x  players %d (%s)  parts %d"
          % (pid, session["camera"], len(players), ", ".join(players[:12]), len(targets)))

    # The camera ray: eye from Camera.Position, look from the third row of the rotation.
    def camera_ray():
        eye = read_f32s(h, session["camera"] + O["CameraPosition"], 3)
        rot = read_f32s(h, session["camera"] + O["CameraRotation"], 9)
        if eye is None or rot is None:
            return None
        look = (rot[2], rot[5], rot[8])
        norm = math.sqrt(look[0] ** 2 + look[1] ** 2 + look[2] ** 2)
        if norm < 1e-4 or not all(map(math.isfinite, eye)):
            return None
        return eye, (look[0] / norm, look[1] / norm, look[2] / norm)

    startup_ray = camera_ray()
    if startup_ray is None:
        raise SystemExit("camera ray unreadable (dumped offsets do not match this build?)")
    print("eye (%.1f, %.1f, %.1f) look (%.3f, %.3f, %.3f)"
          % (startup_ray[0] + startup_ray[1]))

    print("watching %.1f s, hop threshold %.2f studs -- fire at players now" % (seconds, threshold))
    log = open(out_path, "w", encoding="utf-8")
    log.write("# victim part watch, pid %d, threshold %.2f\n" % (pid, threshold))

    hops = 0
    on_ray = 0
    aborted = 0
    samples = 0
    started = time.perf_counter()
    deadline = started + seconds
    last_report = started
    while time.perf_counter() < deadline:
        now = time.perf_counter()
        ray = camera_ray()
        if ray is None:
            continue
        eye, look = ray
        samples += 1
        for t in targets:
            values = read_f32s(h, t["pos"], 3)
            if values is None or not all(map(math.isfinite, values)):
                continue
            point = tuple(values)
            prev = t["last"]
            t["last"] = point
            if prev is None:
                continue

            if t["hop"] is None:
                moved = dist(prev, point)
                if moved > threshold:
                    along, perp = ray_metrics(eye, look, point)
                    t["hop"] = {"t": now, "prev": prev, "new": point, "moved": moved,
                                "along": along, "perp": perp}
            else:
                hop = t["hop"]
                back = dist(hop["prev"], point)
                age = (now - hop["t"]) * 1000.0
                if age > 500.0 and back > threshold * 0.5:
                    # Moved and stayed moved: locomotion, a respawn or a physics pop, not a write
                    # that was put back. Counted, not logged.
                    aborted += 1
                    t["hop"] = None
                elif back <= threshold * 0.5:
                    hops += 1
                    hit = hop["perp"] <= 2.0 and hop["along"] > 0.0
                    on_ray += 1 if hit else 0
                    line = ("HOP t=%.3f player=%s part=%s prev=(%.1f,%.1f,%.1f) "
                            "new=(%.1f,%.1f,%.1f) move=%.1f studs ray_perp=%.2f "
                            "ray_along=%.1f on_ray=%s back_after=%.1f ms"
                            % (now - started, t["player"], t["part"],
                               hop["prev"][0], hop["prev"][1], hop["prev"][2],
                               hop["new"][0], hop["new"][1], hop["new"][2],
                               hop["moved"], hop["perp"], hop["along"],
                               "yes" if hit else "no", age))
                    print(line)
                    log.write(line + "\n")
                    log.flush()
                    t["hop"] = None
        if now - last_report > 5.0:
            last_report = now
            rate = samples / (now - started)
            print("  %.0f s  %.0f Hz  parts %d  hops %d" % (now - started, rate, len(targets), hops))
            log.flush()

    elapsed = time.perf_counter() - started
    summary = ("# %.1f s, %d samples (%.0f Hz), %d moves that returned, %d on the camera ray, "
               "%d moves that stayed"
               % (elapsed, samples, samples / elapsed, hops, on_ray, aborted))
    print(summary)
    log.write(summary + "\n")
    log.close()
    k32.CloseHandle(h)


if __name__ == "__main__":
    main()
