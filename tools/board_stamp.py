#!/usr/bin/env python3
"""Stamp the board into a universal pico-speccy image (UVp2-speccy-*.uf2 / .bin).

The universal image runs on MURM1, MURM2, PICO_PC, PICO_DV, ZERO2 and PICO_PC2 and picks the
board at boot (src/drivers/board/BoardSelect.cpp). A stamped board is used as is:
nothing is probed, no SD card is needed. Without a stamp the firmware autodetects
the board from the SD card and remembers it.

    tools/board_stamp.py UVp2-speccy-VGA-HDMI-4MB-1.1.5.uf2 MURM2 -o m2.uf2
    tools/board_stamp.py image.uf2 --show
    tools/board_stamp.py image.uf2 auto -o plain.uf2      # back to autodetect

The board block is one 4 KB flash sector of the image; this tool finds it by its
magic and rewrites its first 16 bytes (layout: board_block_t in BoardSelect.cpp).
"""
import argparse
import struct
import sys

BB_MAGIC0 = 0x42425350   # "PSBB"
BB_MAGIC1 = 0x6B636F6C   # "lock"
MAGIC = struct.pack('<II', BB_MAGIC0, BB_MAGIC1)
SRC_STAMP = 1
SOURCES = {0: 'none (fallback)', 1: 'stamped', 2: 'menu', 3: 'autodetected', 0xFF: 'unset'}

BOARDS = {           # BOARD_ID_* (src/drivers/board/BoardDesc.h)
    'MURM1': 1, 'MURM': 1, 'M1': 1,
    'MURM2': 2, 'M2': 2,
    'PICO_PC': 3, 'PC': 3,
    'PICO_DV': 4, 'DV': 4,
    'ZERO2': 5, 'Z2': 5,
    'PICO_PC2': 6, 'PC2': 6,
    'FRUIT_JAM': 7, 'FJ': 7,
}
NAMES = {1: 'MURM1', 2: 'MURM2', 3: 'PICO_PC', 4: 'PICO_DV', 5: 'ZERO2', 6: 'PICO_PC2', 7: 'FRUIT_JAM'}

UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30


def bb_check(bid, src):
    return ((BB_MAGIC0 ^ BB_MAGIC1 ^ 0xA5A5A5A5) + (bid << 8) + src) & 0xFFFFFFFF


def payload_views(data, is_uf2):
    """(offset in file, length, flash address) of every flash payload, in file order.
    A .bin starts at the flash base, so its flash address is its file offset."""
    if not is_uf2:
        return [(0, len(data), 0x10000000)]
    views = []
    for off in range(0, len(data), 512):
        blk = data[off:off + 512]
        if len(blk) < 512:
            break
        m0, m1, _flags, addr, size = struct.unpack_from('<IIIII', blk, 0)
        if m0 != UF2_MAGIC0 or m1 != UF2_MAGIC1 or struct.unpack_from('<I', blk, 508)[0] != UF2_MAGIC_END:
            raise SystemExit('not a UF2 file (bad block at offset %d)' % off)
        views.append((off + 32, size, addr))
    return views


def find_block(data, is_uf2):
    # The block owns a 4 KB-aligned sector. The same 8 bytes also turn up in code
    # literal pools (bb_check/bb_write keep MAGIC0, MAGIC1 side by side), so only a
    # sector-aligned hit counts.
    hits = []
    for off, size, addr in payload_views(data, is_uf2):
        i = data.find(MAGIC, off, off + size)
        while i >= 0:
            if i + 16 <= off + size and (addr + i - off) % 4096 == 0:
                hits.append(i)
            i = data.find(MAGIC, i + 1, off + size)
    if not hits:
        raise SystemExit('no board block: not a universal (UVp2-speccy) image')
    if len(hits) > 1:
        raise SystemExit('board block magic found %d times; refusing to guess' % len(hits))
    return hits[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('image')
    ap.add_argument('board', nargs='?', help='MURM1 MURM2 PICO_PC PICO_DV ZERO2 PICO_PC2, or "auto"')
    ap.add_argument('-o', '--output', help='output file (default: rewrite the input)')
    ap.add_argument('--show', action='store_true', help='print the stamp and exit')
    a = ap.parse_args()

    data = bytearray(open(a.image, 'rb').read())
    is_uf2 = data[:4] == struct.pack('<I', UF2_MAGIC0)
    at = find_block(data, is_uf2)
    bid, src = data[at + 8], data[at + 9]
    chk = struct.unpack_from('<I', data, at + 12)[0]
    valid = chk == bb_check(bid, src) and bid in NAMES

    if a.show or not a.board:
        if valid:
            print('%s: %s (%s)' % (a.image, NAMES[bid], SOURCES.get(src, src)))
        else:
            print('%s: not stamped (autodetect at boot)' % a.image)
        return 0

    key = a.board.upper()
    if key == 'AUTO':
        data[at + 8:at + 16] = b'\xff\xff\xff\xff' + b'\xff\xff\xff\xff'
    elif key in BOARDS:
        nid = BOARDS[key]
        data[at + 8] = nid
        data[at + 9] = SRC_STAMP
        data[at + 10:at + 12] = b'\xff\xff'
        struct.pack_into('<I', data, at + 12, bb_check(nid, SRC_STAMP))
    else:
        raise SystemExit('unknown board %r: one of %s, or auto' % (a.board, ' '.join(sorted(set(NAMES.values())))))

    out = a.output or a.image
    open(out, 'wb').write(data)
    print('%s: %s' % (out, 'autodetect' if key == 'AUTO' else NAMES[BOARDS[key]] + ' (stamped)'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
