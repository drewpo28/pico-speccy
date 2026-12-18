#!/usr/bin/env python3
"""Which line buffer the HDMI PIO line ISR writes while which one is transmitting
(src/drivers/hdmi/hdmi.c, dma_handler_HDMI_body's bookkeeping: `line`, inx_buf_dma, the
descriptor queued for the next line, the parity rules, scanlines).

The counted converter (hdmi_conv_prog.h) has no line sync: a buffer whose record headers
change kind (blank <-> active) while the DMA is playing it slides every later line. This
prints every such write for a set of line counts, for the rule before and after the
2026-12-18 fix (scanlines + odd v_total: line 0 flips the buffer, line 1 draws it).

    python3 tools/hdmi_line_order_sim.py        expect "fix []" on every row
"""


def sim(v_active, v_total, scan, fix):
    line, inx, prev, bad, kind = 0, 0, None, set(), {0: 'B', 1: 'B'}
    for _ in range((v_total + 1) * 4):
        next_line = 1 if line >= v_total else line + 1
        queued = 'G' if (scan and next_line <= v_active and not next_line & 1) else inx & 1
        playing, prev = prev, queued           # what the ISR before queued transmits now
        line = 0 if line >= v_total else line + 1
        w = None
        if line < v_active:
            if scan:
                odd = fix and (v_total & 1)
                if odd and line == 0:
                    inx += 1
                elif odd and line == 1:
                    w = inx & 1
                elif not line & 1:
                    inx += 1
                    w = inx & 1
            elif line & 1:
                inx += 1
                w = inx & 1
        elif line & 1:
            inx += 1
            w = inx & 1
        if w is not None:
            k = 'A' if line < v_active else 'B'
            if w == playing and kind[w] != k:
                bad.add((line, kind[w] + '->' + k))
            kind[w] = k
    return sorted(bad)


if __name__ == '__main__':
    for va, vt in ((576, 619), (576, 624), (576, 625), (576, 604), (480, 523), (480, 524), (480, 630), (600, 627)):
        for scan in (0, 1):
            print(f'{va}/{vt} {"scanlines" if scan else "plain    "} old {sim(va, vt, scan, 0)} fix {sim(va, vt, scan, 1)}')
