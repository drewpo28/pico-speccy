#!/usr/bin/env python3
"""A one-program BASIC tape that autostarts at line 10. docs/recipes/README.md

  mktap.py OUT.TAP 'line' ['line' ...]      lines numbered 10, 20, ...

Keywords are written as {NAME} (tokens), the rest is literal:
  mktap.py WOWL.TAP '{GO TO}"/E/WOW":{LOAD}*"WOWDEMO.BAS"'      esxDOS: cd + LOAD *
  mktap.py L.TAP '.vdisk 0 X.TRD' '{RANDOMIZE}{USR}15619:{REM}:{RUN}"boot"'   TR-DOS image
A number that BASIC must evaluate needs its hidden form: write it as {#15619}.
"""
import re, sys
TOK = {'RND': 0xA5, 'USR': 0xC0, 'CODE': 0xAF, 'LINE': 0xCA, 'OUT': 0xDF, 'CLEAR': 0xFD, 'GO TO': 0xEC,
       'LOAD': 0xEF, 'RANDOMIZE': 0xF9, 'REM': 0xEA, 'RUN': 0xF7, 'PRINT': 0xF5, 'PAUSE': 0xF2,
       'POKE': 0xF4, 'PEEK': 0xBE, 'FOR': 0xEB, 'TO': 0xCC, 'NEXT': 0xF3, 'BORDER': 0xE7, 'CLS': 0xFB, 'LET': 0xF1, 'SAVE': 0xF8, 'CAT': 0xCF}
def enc(t):
    out = b''
    for part in re.split(r'(\{[^}]*\})', t):
        if part.startswith('{#'):
            v = int(part[2:-1]); out += str(v).encode() + b'\x0e\x00\x00' + v.to_bytes(2, 'little') + b'\x00'
        elif part.startswith('{'):
            out += bytes([TOK[part[1:-1]]])
        else:
            out += part.encode('latin-1')
    return out + b'\r'
def blk(flag, d):
    b = bytes([flag]) + d; x = 0
    for c in b: x ^= c
    b += bytes([x]); return len(b).to_bytes(2, 'little') + b
prog = b''
for i, t in enumerate(sys.argv[2:]):
    body = enc(t); prog += ((i + 1) * 10).to_bytes(2, 'big') + len(body).to_bytes(2, 'little') + body
hdr = b'\x00' + b'launch    ' + len(prog).to_bytes(2, 'little') + (10).to_bytes(2, 'little') + len(prog).to_bytes(2, 'little')
open(sys.argv[1], 'wb').write(blk(0, hdr) + blk(255, prog))
