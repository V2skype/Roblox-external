"""Recover Matcha's menu structure from the function that builds the sidebar.

Matcha builds its tab list in one straight-line function (this build: `0x14013b020`).
Each entry is `builder(ctx, enabled, label, current_mode_name)`; the label and the
mode names are string literals placed on the stack right before the call, and the
enabled flag comes from a byte global. Reading that function therefore gives the
complete tab order, every per-tab mode list and the exact config byte that owns each
feature - without guessing.

The parser works on the textual listing produced by `tools/dis_matcha.py`, which
already resolves every RIP-relative string, so no instruction decoding is repeated
here. It tracks which register holds which string, records the stack slot each
string occupies, and resolves `mov r9, [rbp + r9*8 + disp]` back to the array base.

    python tools/dis_matcha.py matcha_live/app.exe.rebuilt.exe 0x14013b020 --out tree.asm
    python tools/matcha_menu_tree.py tree.asm --markdown docs/reference/MATCHA_GUI_LAYOUT.md

Only the fields the listing actually contains are emitted; a tab without a mode
dropdown simply has no mode column.
"""
import re
import sys

LEA = re.compile(r'^\s*(0x[0-9a-f]+)\s+\S+\s+lea\s+(r\w+),\s*\[rip \+ 0x[0-9a-f]+\]\s*;\s*"([^"]*)"')
MOV_IMM = re.compile(r'^\s*(0x[0-9a-f]+)\s+\S+\s+mov\s+(r\w+),\s*qword ptr \[rip \+ 0x[0-9a-f]+\]\s*;\s*(0x[0-9a-f]+)')
DISP = r'(\s*[+-]\s*(?:0x)?[0-9a-f]+)?'
STORE = re.compile(r'^\s*0x[0-9a-f]+\s+\S+\s+mov\s+qword ptr \[(rbp|rsp)' + DISP + r'\],\s*(r\w+)')
CMP_BYTE = re.compile(r'^\s*0x[0-9a-f]+\s+\S+\s+(?:cmp|movzx \w+,)\s*byte ptr \[rip \+ 0x[0-9a-f]+\](?:\s*,\s*[^;]+)?\s*;\s*(0x[0-9a-f]+)')
IDX = re.compile(r'^\s*0x[0-9a-f]+\s+\S+\s+movsxd\s+r9,\s*dword ptr \[rip \+ 0x[0-9a-f]+\]\s*;\s*(0x[0-9a-f]+)')
ARR = re.compile(r'^\s*0x[0-9a-f]+\s+\S+\s+mov\s+r9,\s*qword ptr \[(rbp|rsp) \+ r9\*8' + DISP + r'\]')
CALL = re.compile(r'^\s*0x[0-9a-f]+\s+\S+\s+call\s+(0x[0-9a-f]+)')


def parse_disp(disp):
    """Decode a capstone displacement: `- 0x28` is hex, `- 8` is decimal."""
    if not disp:
        return 0
    text = disp.replace(" ", "")
    sign = -1 if text.startswith("-") else 1
    text = text.lstrip("+-0x") or "0"
    return sign * int(text, 16 if ("0x" in disp) else 10)


def slot_name(base, disp):
    """Normalise a stack slot to `rbp-0x28` / `rsp+0x40`."""
    if disp is None:
        disp = 0
    if isinstance(disp, str):
        disp = parse_disp(disp)
    return f"{base}+{disp:#x}" if disp >= 0 else f"{base}-{-disp:#x}"


def parse(path, builder):
    slots = {}          # stack slot -> string
    regs = {}           # register -> (string, address) from a lea
    lines = list(open(path, encoding="utf-8", errors="replace"))

    # Pass 1: which string sits in which stack slot, and where every option array starts.
    # Both are defined at the top of the function, so pass 2 can bound each array by the
    # first element of any other array, regardless of the order the tabs are emitted in.
    arr_bases = []
    for line in lines:
        m = LEA.match(line)
        if m:
            regs[m.group(2)] = (m.group(3), m.group(1))
            continue
        m = MOV_IMM.match(line)
        if m:
            regs[m.group(2)] = (f"@{m.group(3)}", m.group(3))
            continue
        m = STORE.match(line)
        if m and m.group(3) in regs:
            slots[slot_name(m.group(1), m.group(2))] = regs[m.group(3)][0]
            continue
        m = ARR.match(line)
        if m:
            arr_bases.append((m.group(1), parse_disp(m.group(2))))
    base_values = {slots[slot_name(b, o)] for b, o in arr_bases
                   if slots.get(slot_name(b, o))}

    enabled = []        # byte globals seen since the last tab
    label = None        # pending tab label
    idx_addr = None     # pending mode-index global
    modes = []          # pending mode list (resolved before the label is loaded)
    tabs = []

    for line in lines:
        m = LEA.match(line)
        if m:
            # A lea into r8 right before the call is the tab label; keep the last one.
            if m.group(2) == "r8":
                label = m.group(3)
            continue

        m = CMP_BYTE.match(line)
        if m:
            enabled.append(m.group(1))
            continue

        m = IDX.match(line)
        if m:
            idx_addr = m.group(1)
            continue


        m = ARR.match(line)
        if m:
            # The array is indexed right before the label is loaded, so keep it pending.
            off = parse_disp(m.group(2))
            items = []
            for i in range(8):
                name = slots.get(slot_name(m.group(1), off + i * 8))
                if name is None or name.startswith("@"):
                    break
                # The option arrays sit back to back in the frame; the first element of
                # another array marks the end of this one.
                if i and name in base_values:
                    break
                items.append(name)
            modes = items
            continue

        m = CALL.match(line)
        if m and m.group(1).lower() == builder.lower():
            if label:
                tabs.append({"label": label, "enabled": enabled,
                             "index": idx_addr if modes else None, "modes": modes})
            label, enabled, idx_addr, modes = None, [], None, []
            continue

    return [t for t in tabs if t["label"]]


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    path = argv[1]
    builder = "0x14013b8f0"
    out = None
    for i, a in enumerate(argv):
        if a == "--builder" and i + 1 < len(argv):
            builder = argv[i + 1]
        if a == "--markdown" and i + 1 < len(argv):
            out = argv[i + 1]

    tabs = parse(path, builder)
    lines = []
    lines.append("# Matcha menu structure, recovered from the image\n")
    lines.append(f"Generated by `tools/matcha_menu_tree.py` from `{path}`. Base `0x140000000`;")
    lines.append(f"every tab is one call to the sidebar builder `{builder}`.\n")
    lines.append("`on` is the config byte the tab's enabled state is read from; a second address")
    lines.append("in the same row is a gate that must also be set (the client's own \"feature allowed\"")
    lines.append("byte). `mode` is the dropdown that tab exposes, with the global holding its index.\n")
    lines.append("| # | tab | on | gate | mode index | modes |")
    lines.append("|---|-----|----|------|------------|-------|")
    for i, t in enumerate(tabs, 1):
        on = t["enabled"][0] if t["enabled"] else ""
        gate = t["enabled"][1] if len(t["enabled"]) > 1 else ""
        modes = " / ".join(t["modes"]) if t["modes"] else ""
        lines.append(f"| {i} | {t['label']} | `{on}` | {('`' + gate + '`') if gate else ''} | "
                     f"{('`' + t['index'] + '`') if t['index'] else ''} | {modes} |")
    lines.append("")
    text = "\n".join(lines)
    if out:
        # Anything a human appended below the marker survives a regeneration.
        marker = "<!-- manual -->"
        try:
            old = open(out, encoding="utf-8").read()
            tail = old[old.index(marker):] if marker in old else ""
        except OSError:
            tail = ""
        open(out, "w", encoding="utf-8").write(text + ("\n" + tail if tail else ""))
        print(f"{out}: {len(tabs)} tabs")
    else:
        print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
