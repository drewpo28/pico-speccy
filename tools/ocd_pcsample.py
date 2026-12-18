#!/usr/bin/env python3
"""PC profile of a RUNNING board through OpenOCD, without halting it. docs/recipes/board-profiling.md

  ocd_pcsample.py sample <core 0|1> <n> <out.pkl>     ~2500 samples a second
  ocd_pcsample.py report <elf> <file.pkl> [...]        per-function shares
  ocd_pcsample.py diff <a.txt> <b.txt>                 two saved reports side by side

It reads DWT_PCSR (0xE000101C) over the telnet port (127.0.0.1:50002); the only write is
DWT_CTRL.CYCCNTENA, which PCSR needs. The ELF must be the one on the board: compare a few
flash words first (`mdw 0x10140000 2` against `objdump -s`), a neighbour build resolves
RAM and low flash right and the rest wrong.
Overlay windows share addresses: `report` drops the sections in SKIP, edit it for the
machine that runs (the default suits the eLeMeNt and classic machines on the PIO HDMI).
"""
import bisect, pickle, re, socket, subprocess, sys, time
from collections import Counter
SKIP = {'.nxovl', '.tsovl', '.tsovl_bss', '.ftovl', '.dispovl_x', '.sxovl_x', '.ayovl_acb', '.ayovl_bac', '.ayovl_mono'}

def sample(core, n, out):
    s = socket.create_connection(('127.0.0.1', 50002), timeout=3); s.settimeout(0.5)
    def cmd(c):
        s.sendall((c + '\n').encode()); buf = ''; t = time.time()
        while time.time() - t < 3:
            try: buf += s.recv(65536).decode(errors='replace')
            except Exception: break
            if buf.rstrip().endswith('>'): break
        return buf
    time.sleep(0.2)
    try: s.recv(65536)
    except Exception: pass
    cmd('targets rp2350.cm%d' % core); cmd('mww 0xE0001000 0x40000001')
    v = []; t = time.time()
    for _ in range(n):
        m = re.search(r'e000101c:\s*([0-9a-f]{8})', cmd('mdw 0xE000101C 1'))
        if m and m.group(1) != 'ffffffff': v.append(int(m.group(1), 16))
    cmd('targets rp2350.cm0')
    pickle.dump(v, open(out, 'wb')); print(len(v), 'samples in %.1f s' % (time.time() - t))

def report(elf, files):
    syms = []
    for l in subprocess.run(['arm-none-eabi-objdump', '-t', '-C', elf], capture_output=True, text=True).stdout.splitlines():
        m = re.match(r'([0-9a-f]{8}) (.{7}) (\S+)\s+([0-9a-f]{8}) (.*)', l)
        if not m or 'F' not in m.group(2) or m.group(3) in SKIP or not int(m.group(4), 16): continue
        a = int(m.group(1), 16) & ~1; syms.append((a, a + int(m.group(4), 16), m.group(5), m.group(3)))
    syms.sort(); starts = [x[0] for x in syms]
    def res(pc):
        i = bisect.bisect_right(starts, pc) - 1
        for j in range(i, max(i - 6, -1), -1):
            if syms[j][0] <= pc < syms[j][1]: return syms[j][2][:60] + (' [F]' if syms[j][3] == '.text' else ' [' + syms[j][3] + ']')
        return hex(pc & ~0xfff)
    for f in files:
        v = pickle.load(open(f, 'rb')); c = Counter(res(p) for p in v)
        print('==', f, len(v))
        for k, x in c.most_common(30): print('%5.1f%%  %s' % (100 * x / len(v), k))

def diff(a, b):
    def load(f):
        d = []; 
        for l in open(f):
            if l.startswith('=='): d.append({}); continue
            m = re.match(r'\s*([\d.]+)%\s+(.*)', l)
            if m: d[-1][m.group(2).strip()] = float(m.group(1))
        return d
    A, B = load(a), load(b)
    for k in range(min(len(A), len(B))):
        print('-- file', k, '   a      b')
        for n in sorted(set(A[k]) | set(B[k]), key=lambda n: -max(A[k].get(n, 0), B[k].get(n, 0)))[:28]:
            print('%6.1f %6.1f  %s' % (A[k].get(n, 0), B[k].get(n, 0), n[:70]))

if __name__ == '__main__':
    a = sys.argv
    if len(a) > 4 and a[1] == 'sample': sample(int(a[2]), int(a[3]), a[4])
    elif len(a) > 3 and a[1] == 'report': report(a[2], a[3:])
    elif len(a) > 3 and a[1] == 'diff': diff(a[2], a[3])
    else: print(__doc__)
