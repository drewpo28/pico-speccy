#!/usr/bin/env python3
"""Model of the eLeMeNt HAM8 picture-palette path (src/speccy/machines/Element/ElmHgfx.cpp:
hamProgram's median cut, hamNearest, hamLine's Bayer dither + bin table), to measure what
the slot count, the bin table's resolution and the dither amplitude cost in picture error.

Input: the true HAM colours the host bench dumps with PICOSPECCY_HAMDUMP=<dir>
(ham_NN_<W>x<H>_<n>bins.rgb, R G B bytes, every row).

    python3 tools/ham_quant_model.py <dir>/ham_*.rgb

Per variant it prints, summed over R, G, B like the firmware's mse:
  cut   the median cut's own mse over the histogram bins: must equal the firmware's
        "[ELM] HAM check: ... mse N" for the 4-4-4 variants (the model's self-check)
  raw   mean squared error of the drawn pixel against the true colour (grain included)
  tone  the same after a 4x4 box mean of both (what is left when the eye averages the dither)
A fresh palette per picture: the firmware's sticky slots (HAM_STICK) are not modelled.
"""
import re
import sys

import numpy as np

BAY = np.array([[-8, 0, -6, 2], [4, -4, 6, -2], [-5, 3, -7, 1], [7, -1, 5, -3]])


def levels(bits):
    n = 1 << bits
    return np.array([(v * 255) // (n - 1) for v in range(n)])   # 4 bits: v * 17, as the firmware


def median_cut(bins, wts, bits, k):
    """bins: (n,3) level triples, wts: (n,). The firmware's level-split median cut."""
    idx = list(range(len(bins)))

    def fit(lo, hi):
        w = int(wts[idx[lo:hi]].sum())
        sub = bins[idx[lo:hi]]
        mn, mx = sub.min(0), sub.max(0)
        score, axis = 0, 0
        if hi - lo >= 2:
            for a in range(3):
                sc = w * int(mx[a] - mn[a])
                if sc > score:
                    score, axis = sc, a
        return dict(lo=lo, hi=hi, w=w, mn=mn, mx=mx, score=score, axis=axis)

    boxes = [fit(0, len(idx))]
    while len(boxes) < k:
        pick, score = -1, 0
        for i, b in enumerate(boxes):
            if b['score'] > score:
                score, pick = b['score'], i
        if pick < 0:
            break
        b = boxes[pick]
        a = b['axis']
        lw = np.zeros(1 << bits[a], dtype=np.int64)
        for i in idx[b['lo']:b['hi']]:
            lw[bins[i][a]] += wts[i]
        L, acc = int(b['mn'][a]) + 1, 0
        while L < b['mx'][a]:
            acc += int(lw[L - 1])
            if acc * 2 >= b['w']:
                break
            L += 1
        cut, j = b['lo'], b['hi'] - 1
        while cut <= j:                      # the firmware's partition, same order
            if bins[idx[cut]][a] < L:
                cut += 1
            else:
                idx[cut], idx[j] = idx[j], idx[cut]
                j -= 1
        lo, hi = b['lo'], b['hi']
        boxes[pick] = fit(lo, cut)
        boxes.append(fit(cut, hi))
    lv = [levels(b) for b in bits]
    pal, err, tw = [], 0, 0
    for b in boxes:
        ii = idx[b['lo']:b['hi']]
        w = wts[ii].astype(np.int64)
        cols = np.stack([lv[a][bins[ii][:, a]] for a in range(3)], 1).astype(np.int64)
        p = (cols * w[:, None]).sum(0) // w.sum()
        pal.append(p)
        err += int((((cols - p) ** 2).sum(1) * w).sum())
        tw += int(w.sum())
    member = np.zeros(len(bins), dtype=np.int64)
    for k, b in enumerate(boxes):
        member[idx[b['lo']:b['hi']]] = k
    return np.array(pal), err // tw, member


def run(img, slots, bits, dith, lut=True, centroid=False):
    """img (H,W,3) uint8. dith: per-channel amplitude (HAM_DITHER). Returns cut, raw, tone."""
    h, w, _ = img.shape
    sh = [8 - b for b in bits]
    # the histogram: every fourth row, undithered, saturating count at 0xFFFF
    rows = img[::4].reshape(-1, 3).astype(np.int64)
    key = (rows[:, 0] >> sh[0]) << 16 | (rows[:, 1] >> sh[1]) << 8 | (rows[:, 2] >> sh[2])
    ks, cnt = np.unique(key, return_counts=True)        # ascending = the firmware's bin order
    cnt = np.minimum(cnt, 0xFFFF)
    bins = np.stack([ks >> 16, (ks >> 8) & 255, ks & 255], 1)
    pal, cut, member = median_cut(bins, cnt, bits, slots)
    if centroid:                                         # slot = mean of the TRUE colours of its box's sampled pixels
        box = member[np.searchsorted(ks, key)]
        for k in range(len(pal)):
            sel = rows[box == k]
            if len(sel):
                pal[k] = sel.sum(0) // len(sel)
    # the draw
    yy, xx = np.mgrid[0:h, 0:w]
    bay = BAY[yy & 3, xx & 3]
    px = img.astype(np.int64)
    if lut:
        lv = [levels(b) for b in bits]
        q = np.empty_like(px)
        for a in range(3):
            t = np.trunc(bay * dith[a] / 8).astype(np.int64)        # C: row[k] * D / 8
            q[..., a] = lv[a][np.clip(px[..., a] + t, 0, 255) >> sh[a]]
    else:                                                # no table, no dither: nearest slot of the true colour
        q = px
    flat = q.reshape(-1, 3)
    uq, inv = np.unique(flat, axis=0, return_inverse=True)
    d = ((uq[:, None, :] - pal[None, :, :]) ** 2).sum(2)
    out = pal[d.argmin(1)][inv.reshape(-1)].reshape(h, w, 3)       # argmin: least k on a tie, as hamNearest
    diff = (out - px).astype(np.float64)
    raw = (diff ** 2).sum(2).mean()
    blk = diff.reshape(h // 4, 4, w // 4, 4, 3).mean((1, 3))
    tone = (blk ** 2).sum(2).mean()
    return cut, raw, tone


VARIANTS = [
    # name, slots, bits, dither per channel, table?
    ('168 slots, 4-4-4, dither 10 (before)', 168, (4, 4, 4), (10, 10, 10), True),
    ('222 slots, 4-4-4, dither 10 (now)',    222, (4, 4, 4), (10, 10, 10), True),
    ('222 slots, 4-4-4, dither 0',           222, (4, 4, 4), (0, 0, 0), True),
    ('222 slots, 4-5-4, dither 10',          222, (4, 5, 4), (10, 10, 10), True),
    ('222 slots, 4-5-4, dither 10/5/10',     222, (4, 5, 4), (10, 5, 10), True),
    ('222 slots, 5-5-4, dither 5/5/10',      222, (5, 5, 4), (5, 5, 10), True),
    ('222 slots, 5-5-5, dither 5',           222, (5, 5, 5), (5, 5, 5), True),
    ('168 slots, 5-5-5, dither 5',           168, (5, 5, 5), (5, 5, 5), True),
    ('222 slots, no table, no dither',       222, (4, 4, 4), (0, 0, 0), False),
    ('222 slots, 4-4-4, d10, true-mean',     222, (4, 4, 4), (10, 10, 10), True, True),
    ('222 slots, 4-4-4, d0, true-mean',      222, (4, 4, 4), (0, 0, 0), True, True),
    ('222 slots, 4-4-4, d5, true-mean',      222, (4, 4, 4), (5, 5, 5), True, True),
    ('168 slots, 4-4-4, d5, true-mean',      168, (4, 4, 4), (5, 5, 5), True, True),
    ('222 slots, 4-5-4, d10/5/10, true-mean', 222, (4, 5, 4), (10, 5, 10), True, True),
    ('222 slots, 4-5-4, d5/3/5, true-mean',  222, (4, 5, 4), (5, 3, 5), True, True),
]


def main():
    files = sys.argv[1:]
    if not files:
        sys.exit(__doc__)
    tot = {v[0]: [0.0, 0.0] for v in VARIANTS}
    for fn in files:
        m = re.search(r'_(\d+)x(\d+)_', fn)
        w, h = int(m.group(1)), int(m.group(2))
        img = np.fromfile(fn, dtype=np.uint8).reshape(h, w, 3)
        print(fn.split('/')[-1])
        for name, slots, bits, dith, lut, *cen in VARIANTS:
            cut, raw, tone = run(img, slots, bits, dith, lut, bool(cen))
            tot[name][0] += raw
            tot[name][1] += tone
            print(f'  {name:38s} cut {cut:4d}  raw {raw:7.1f}  tone {tone:6.1f}')
    print(f'MEAN over {len(files)} pictures')
    for name, *_ in VARIANTS:
        print(f'  {name:38s} raw {tot[name][0] / len(files):7.1f}  tone {tot[name][1] / len(files):6.1f}')


if __name__ == '__main__':
    main()
