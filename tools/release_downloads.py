#!/usr/bin/env python3
"""Print the "Downloads" table for a GitHub release body.

Usage: release_downloads.py REPO TAG FILE.uf2 [FILE.uf2 ...]
       (pico-speccy-host-<os>-<arch>-<ver>.tar.gz / .zip, the PC build archives of
       build_all.sh HOST / HOST_WIN, become a "PC build" line under the table)

Rows are carrier boards, columns are video outputs, each cell lists the
module variants that were built (m1p2 / m1p2w / m1p2ws) as direct links to
the release assets. A column that has both 4 MB and 16 MB images is split in
two ("... 4 MB" / "... 16 MB"); the WS modules are 16 MB boards. Only the files
passed in appear; an empty cell is "—".
A board tag or display missing from the tables below still gets a row or
column of its own, named after the raw token.
"""
import os
import re
import sys

# board prefix of the firmware tag -> row label (row order = this order)
BOARDS = [
    ("m1p2", "Murmulator 1.x"),
    ("m2p2", "Murmulator 2.0"),
    ("PCp2", "Olimex PICO-PC"),
    ("PC2p2", "Olimex RP2350pc"),
    ("DVp2", "Pimoroni Pico DV"),
    ("z0p2", "ZERO2"),
    ("UVp2", "Universal (board picked at boot)"),
]
# display token -> (column label, suffix added to the link label)
DISPLAYS = {
    "VGA-HDMI":        ("VGA / HDMI", ""),
    "VGA-HDMI-PIOUSB": ("VGA / HDMI", "-PIOUSB"),
    "VGA-HDMI-HSTX":   ("HDMI HSTX", ""),
    "ILI9341":         ("ILI9341", ""),
    "ST7789":          ("ST7789", ""),
    "TV-SOFT":         ("TV", ""),
}
COLUMNS = ["VGA / HDMI", "HDMI HSTX", "ILI9341", "ST7789", "TV"]
MODULE_ORDER = {"": 0, "w": 1, "ws": 2}

NAME_RE = re.compile(r"^(?P<tag>[A-Za-z0-9]+)-speccy-(?P<disp>.+)-(?P<ver>\d+\.\d+\.\d+)\.uf2$")
HOST_RE = re.compile(r"^pico-speccy-host-(?P<os>[a-z]+)-(?P<arch>[A-Za-z0-9_]+)-\d+\.\d+\.\d+\.(tar\.gz|zip)$")
HOST_OS = {"linux": "Linux", "win": "Windows"}


def split_tag(tag):
    for prefix, _ in BOARDS:
        if tag.startswith(prefix):
            return prefix, tag[len(prefix):]
    m = re.match(r"^(.*?p2)(w|ws)?$", tag)
    return (m.group(1), m.group(2) or "") if m else (tag, "")


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    repo, tag_name, files = sys.argv[1], sys.argv[2], sys.argv[3:]
    base = f"https://github.com/{repo}/releases/download/{tag_name}/"
    labels = dict(BOARDS)
    rows, cols = [p for p, _ in BOARDS], list(COLUMNS)
    cells = {}  # (board, column) -> [(sort key, link)]
    hosts = []  # PC build archives: (os label, link)

    for path in files:
        name = os.path.basename(path)
        h = HOST_RE.match(name)
        if h:
            os_name = HOST_OS.get(h.group("os"), h.group("os"))
            hosts.append((os_name, f"[{os_name} {h.group('arch')}]({base}{name})"))
            continue
        m = NAME_RE.match(name)
        if not m:
            print(f"release_downloads: skipping {name}", file=sys.stderr)
            continue
        board, module = split_tag(m.group("tag"))
        disp, flash, small = m.group("disp"), "", False
        if disp.endswith("-16MB"):          # the 16 MB flash type
            disp, flash = disp[:-5], "-16MB"
        elif disp.endswith("-4MB"):         # the 4 MB flash type
            disp, small = disp[:-4], True
        col, suffix = DISPLAYS.get(disp, (disp, ""))
        if board not in rows:
            rows.append(board)
        if col not in cols:
            cols.append(col)
        # Untagged W / WS names are pre-1.0.10 16 MB images; a -4MB *p2w is the
        # Raspberry Pi Pico 2 W image (2026-11-26).
        big = 16 if (flash or (module and not small)) else 4
        if not flash and big == 16:
            flash = "-16MB"
        key = (1 if suffix else 0, MODULE_ORDER.get(module, 9), module)
        cells.setdefault((board, col, big), []).append(
            (key, m.group("tag") + suffix, flash, f"{base}{name}"))

    def used(c, f=None):
        return any(k[1] == c and (f is None or k[2] == f) for k in cells)

    cols = [c for c in cols if used(c)]
    split = {c for c in cols if used(c, 4) and used(c, 16)}
    heads, keys = [], []
    for c in cols:
        if c in split:
            heads += [f"{c} 4 MB", f"{c} 16 MB"]
            keys += [(c, 4), (c, 16)]
        else:
            heads.append(c)
            keys.append((c, None))
    rows = [r for r in rows if any(k[0] == r for k in cells)]

    out = ["## Downloads", "",
           "| Board | " + " | ".join(heads) + " |",
           "|---|" + "---|" * len(heads)]
    for r in rows:
        line = [labels.get(r, r)]
        for c, f in keys:
            items = []
            for big in ((f,) if f else (4, 16)):
                items += cells.get((r, c, big), [])
            # the -16MB tag is redundant under a "16 MB" header
            links = [f"[{lbl}{'' if f else fl}]({url})" for _, lbl, fl, url in sorted(items)]
            line.append(" / ".join(links) if links else "—")
        out.append("| " + " | ".join(line) + " |")
    out += ["",
            "`*p2` — Raspberry Pi Pico 2 / Pimoroni Pico Plus 2, "
            "`*p2w` — Pimoroni Pico Plus 2 W (16 MB) / Raspberry Pi Pico 2 W (4 MB), "
            "`*p2ws` — Waveshare RP2350B-Plus-W. "
            "`*p2w` and `*p2ws` firmwares are not interchangeable. "
            "**16 MB** columns — images for a 16 MB flash module (built-in YRW801 "
            "MoonSound ROM and GM.DLS bank); **4 MB** — for 4 MB modules.",
            ""]
    if hosts:
        out += ["**PC build** (the same emulator on SDL2, an ordinary folder as the SD card): "
                + " / ".join(link for _, link in sorted(hosts)) + ". "
                "Windows: unpack and run `pico-speccy.exe`; Linux: needs SDL2 "
                "(`libsdl2-2.0-0`).",
                ""]
    print("\n".join(out))


if __name__ == "__main__":
    main()
