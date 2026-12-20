"""Turn the recovered Matcha image into a structured feature inventory.

Walks the UI string block in .rdata in address order - the same order the settings
function consumes it - and emits a Markdown inventory: section headers, then each
control with its label, its ImGui id suffix (the "##xx" part) and the widget kind the
tool uses for it. Only strings that are present in the image are emitted; nothing is
inferred from memory of other cheats.

    python tools/extract_features.py matcha_live/app.exe.rebuilt.exe docs/reference/MATCHA_FEATURE_INVENTORY.md

Strings that look like widget ids ("Enabled##a0", "Key##s0k") identify the panel they
belong to by suffix family: a0/a1/a2 aimbot, s0/s1/s2 silent, t0/t1 trigger, e* ESP,
m* movement/hitbox/desync, w* camera/lighting/freecam, x* crosshair/radar/arrows,
o* overlay, np* NPC editor, tm* teams, af* auto fish.
"""
import re
import struct
import sys

BASE = 0x140000000

# Section headers Matcha uses as panel titles, in the order they appear.
SECTIONS = {
    "AUTO FISH", "MAIN", "SELECTION", "OTHER", "TIMER", "ENEMY", "ENEMY MODEL",
    "CROSSHAIR", "RADAR", "OOF ARROW", "AFTERMATH", "MISC", "CAMERA", "LIGHTING",
    "FREECAM", "MOVEMENT", "HITBOX", "CONFIG", "TEAMS", "NPC LIST", "EDITOR",
    "EDITOR - DIRECTORY", "EDITOR - MODEL", "GENERAL", "OVERLAY", "PREVIEW",
    "QUICK ACTIONS", "CONFIGS", "RENDERING", "FILTERS",
}

FAMILY = [
    (re.compile(r"##[as]\d"), "aimbot/silent main"),
    (re.compile(r"##[at]0"), "toggle block"),
    (re.compile(r"##s\dh"), "hit chance"),
    (re.compile(r"##t1"), "trigger timing"),
    (re.compile(r"##e\d"), "ESP"),
    (re.compile(r"##m\d"), "movement/hitbox/desync"),
    (re.compile(r"##w\d"), "camera/lighting/freecam"),
    (re.compile(r"##x\d"), "crosshair/radar/arrow/HUD"),
    (re.compile(r"##o\d"), "overlay/general"),
    (re.compile(r"##np\d"), "NPC editor"),
    (re.compile(r"##tm\d"), "teams"),
    (re.compile(r"##af"), "auto fish"),
    (re.compile(r"##pf"), "profile"),
    (re.compile(r"##cfg"), "configs"),
    (re.compile(r"##hybrid|##block"), "hybrid/blocking"),
]


def load_pe(path):
    d = open(path, "rb").read()
    e = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, e + 6)[0]
    optsz = struct.unpack_from("<H", d, e + 20)[0]
    sec = e + 24 + optsz
    secs = {}
    order = []
    for i in range(n):
        h = sec + i * 40
        name = d[h:h + 8].rstrip(b"\0").decode(errors="replace")
        vsz, va, rawsz, raw = struct.unpack_from("<IIII", d, h + 8)
        secs[name] = {"va": va, "vsz": vsz, "raw": raw, "rawsz": rawsz}
        order.append(name)
    return d, secs, order


def strings_in(data, va, lo=2, hi=64):
    """Yield (address, text) for NUL-terminated printable strings."""
    i, n = 0, len(data)
    while i < n:
        j = i
        while j < n and 0x20 <= data[j] < 0x7F:
            j += 1
        if j < n and data[j] == 0 and lo <= j - i <= hi:
            yield va + i, data[i:j].decode(errors="replace")
            i = j + 1
            continue
        i += 1


PANEL_OF = {
    ("a", "0"): "Aimbot - main", ("a", "1"): "Aimbot - selection",
    ("a", "2"): "Aimbot - prediction / smoothing / FOV",
    ("s", "0"): "Silent aim - main (incl. Magic Bullet)",
    ("s", "1"): "Silent aim - selection (hit part %, method)",
    ("s", "2"): "Silent aim - prediction / hit chance / FOV",
    ("t", "0"): "Triggerbot - timing", ("t", "1"): "Triggerbot - hitbox / release",
    ("e", "0"): "ESP - enemy filters", ("e", "1"): "ESP - enemy model",
    ("m", "0"): "Movement", ("m", "1"): "Hitbox", ("m", "2"): "Desync / timer",
    ("w", "0"): "Camera / third person", ("w", "1"): "Freecam",
    ("w", "2"): "Lighting", ("w", "3"): "Rapid fire",
    ("x", "0"): "Crosshair", ("x", "1"): "Radar", ("x", "2"): "OOF arrow",
    ("x", "3"): "Target HUD / snaplines", ("x", "4"): "Vehicle / grave ESP",
    ("n", "p"): "NPC editor", ("t", "m"): "Teams", ("a", "f"): "Auto fish",
    ("p", "f"): "Profile", ("c", "f"): "Configs", ("o", "1"): "General",
    ("o", "3"): "Overlay",
}


def panel_of(ident):
    body = ident.lstrip("#")
    if len(body) < 2:
        return None
    return PANEL_OF.get((body[0], body[1]))


def widget_kind(label, ident):
    low = label.lower()
    if ident.endswith("k") or low.startswith("key"):
        return "keybind"
    if "%" in label:
        return "slider"
    if any(w in low for w in ("check", "filled", "glow", "visible", "sticky", "spin",
                              "outline", "follow", "enable", "visualize", "display",
                              "allow", "streamproof", "vsync", "vertical sync")):
        return "checkbox"
    if any(w in low for w in ("type", "method", "style", "part", "mode")):
        return "combo"
    if "##sp_" in ident:
        return "section page"
    return "button/other"


def clean(label):
    return label.split("##")[0].strip()


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    path, out_path = argv[1], argv[2]
    d, secs, order = load_pe(path)
    s = secs.get(".rdata")
    if not s:
        raise SystemExit(".rdata not found")
    data = d[s["raw"]:s["raw"] + s["rawsz"]]
    va = BASE + s["va"]

    # collect the ordered block of UI strings: everything from the first known widget id
    ordered = []
    for addr, text in strings_in(data, va):
        if "##" in text or text in SECTIONS:
            ordered.append((addr, text))

    # group by panel, keeping the order in which each panel first appears
    grouped = {}
    order = []
    last_header = None
    for addr, text in ordered:
        if text in SECTIONS:
            last_header = text
            continue
        if "##" not in text:
            continue
        label = clean(text)
        ident = text[len(label):]
        if not label:
            continue
        panel = panel_of(ident)
        name = panel or (f"{last_header} (other controls)" if last_header else "(unassigned)")
        if name not in grouped:
            grouped[name] = []
            order.append(name)
        grouped[name].append((label, ident, widget_kind(label, ident), addr))
    sections = [(n, grouped[n]) for n in order]

    lines = [
        "# Matcha feature inventory (generated)",
        "",
        f"Source: `{path}`, `.rdata` string block walked in address order from "
        f"`{BASE + s['va']:#x}`. Base `{BASE:#x}`.",
        "Every entry below is a string that exists in the recovered image; the widget kind is",
        "derived from the label and id suffix, not from disassembly of the widget call.",
        "",
        f"Sections found: {len(sections)}, controls: {sum(len(c) for _, c in sections)}",
        "",
    ]
    for name, ctrls in sections:
        lines.append(f"## {name} ({len(ctrls)} controls)")
        lines.append("")
        lines.append("| control | id | widget | address |")
        lines.append("|---|---|---|---|")
        for label, ident, kind, addr in ctrls:
            lines.append(f"| {label} | `{ident}` | {kind} | `{addr:#x}` |")
        lines.append("")

    # one flat summary by id family, useful when wiring parity work
    fam = {}
    for name, ctrls in sections:
        for label, ident, kind, addr in ctrls:
            for rx, famname in FAMILY:
                if rx.search(ident):
                    fam.setdefault(famname, set()).add(label)
                    break
    lines.append("## By id family")
    lines.append("")
    for famname in sorted(fam):
        labels = sorted(fam[famname])
        lines.append(f"- **{famname}** ({len(labels)}): {', '.join(labels)}")
    lines.append("")

    with open(out_path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines))
    print(f"wrote {out_path}: {len(sections)} sections, "
          f"{sum(len(c) for _, c in sections)} controls")


if __name__ == "__main__":
    main(sys.argv)
