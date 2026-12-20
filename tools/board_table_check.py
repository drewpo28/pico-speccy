#!/usr/bin/env python3
"""Check the universal image's board table against the per-board images.

Every per-board image fills g_board from its cmake/board-pins.cmake defines
(src/drivers/board/BoardDesc.c); the universal image carries one row per board
(s_boards in the same file, written by hand). This compares them byte for byte,
field by field, so a pin changed in one place and not the other is caught:

    tools/board_table_check.py build-all/U/.../UVp2-speccy-*.elf \\
        build-all/MURM2/.../m2p2-speccy-*.elf build-all/PICO_DV/.../DVp2-speccy-*.elf ...

For UVp2-speccy use the PLAIN carrier images (m1p2, m2p2, PCp2, DVp2, z0p2, PC2p2); for
UVp2w-speccy the *p2w and *p2ws ones (m1p2w..., m1p2ws...). Needs arm-none-eabi-nm/objdump.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HDR = os.path.join(HERE, '..', 'src', 'drivers', 'board', 'BoardDesc.h')
BOARD_F_WS = 0x08
NAMES = {1: 'MURM1', 2: 'MURM2', 3: 'PICO_PC', 4: 'PICO_DV', 5: 'ZERO2', 6: 'PICO_PC2', 7: 'FRUIT_JAM'}


def fields():
    """board_desc_t's uint8_t fields, in order, arrays expanded."""
    src = open(HDR).read()
    body = re.search(r'typedef struct board_desc \{(.*?)\} board_desc_t;', src, re.S).group(1)
    out = []
    for line in body.splitlines():
        line = line.split('//')[0].strip()
        if not line.startswith('uint8_t'):
            continue
        for decl in line[len('uint8_t'):].rstrip(';').split(','):
            decl = decl.strip()
            m = re.match(r'(\w+)\[(\d+)\]', decl)
            if m:
                out += ['%s[%d]' % (m.group(1), i) for i in range(int(m.group(2)))]
            elif decl:
                out.append(decl)
    return out


def sym(elf, name):
    for l in subprocess.check_output(['arm-none-eabi-nm', '-S', elf], text=True).splitlines():
        p = l.split()
        if len(p) == 4 and p[3] == name:
            return int(p[0], 16), int(p[1], 16)
    raise SystemExit('%s: no symbol %s' % (elf, name))


def read(elf, addr, size):
    out = subprocess.check_output(['arm-none-eabi-objdump', '-s', '--start-address=%d' % addr,
                                   '--stop-address=%d' % (addr + size), elf], text=True)
    data = bytearray()
    for l in out.splitlines():
        m = re.match(r'\s*([0-9a-f]{8}) ((?:[0-9a-f]{2,8} ?){1,4})', l)
        if m and int(m.group(1), 16) >= addr:
            data += bytes.fromhex(''.join(m.group(2).split()))
    return bytes(data[:size])


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    uni, boards = sys.argv[1], sys.argv[2:]
    names = fields()
    n = len(names)
    rows = {}
    # s_boards: the plain / stock-W rows; s_boards_ws (UVp2w): the Waveshare module's,
    # told apart by BOARD_F_WS in flags (a *p2ws image carries it too).
    for tname in ('s_boards', 's_boards_ws'):
        try:
            t_addr, t_size = sym(uni, tname)
        except SystemExit:
            if tname == 's_boards':
                raise
            continue
        if t_size % n:
            raise SystemExit('%s is %d bytes, not a multiple of board_desc_t (%d): header and ELF differ' % (tname, t_size, n))
        table = read(uni, t_addr, t_size)
        for i in range(0, t_size, n):
            r = table[i:i + n]
            rows[(r[names.index('id')], bool(r[names.index('flags')] & BOARD_F_WS))] = r
    bad = 0
    for elf in boards:
        g_addr, g_size = sym(elf, 'g_board')
        if g_size != n:
            raise SystemExit('%s: g_board is %d bytes, board_desc_t %d: rebuild it' % (elf, g_size, n))
        g = read(elf, g_addr, n)
        bid = g[names.index('id')]
        row = rows.get((bid, bool(g[names.index('flags')] & BOARD_F_WS)))
        tag = '%s (%s)' % (os.path.basename(elf), NAMES.get(bid, bid))
        if row is None:
            print('%s: no row in the universal table' % tag)
            bad += 1
            continue
        diff = [(names[i], g[i], row[i]) for i in range(n) if g[i] != row[i]]
        if diff:
            bad += 1
            print('%s: %d field(s) differ' % (tag, len(diff)))
            for f, a, b in diff:
                print('    %-20s image %3d  table %3d' % (f, a, b))
        else:
            print('%s: OK (%d fields)' % (tag, n))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
