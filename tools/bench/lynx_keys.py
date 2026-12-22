#!/usr/bin/env python3
"""PICOSPECCY_KEYS for text typed on a Camputers Lynx: lynx_keys.py FRAME 'PRINT 1\nRUN\n' (the Lynx shift layout, one key per 10 frames)."""
import sys
SH={'!':'1','"':'2','#':'3','$':'4','%':'5','&':'6',"'":'7','(':'8',')':'9','=':'-','<':',','>':'.','?':'/','+':';','*':"'"}
NM={' ':'Space','\n':'Return',':':"'",'@':'='}
def keys(t,start,step=10,hold=4):
    out=[];f=start
    for ch in t:
        sh=ch in SH; k=SH.get(ch,ch); 
        if not sh: k=NM.get(k,k)
        k=k.upper() if len(k)==1 else k
        k={',':'Comma'}.get(k,k)
        if sh: out.append(f'{f-1}:Left Shift:{hold+2}')
        out.append(f'{f}:{k}:{hold}'); f+=step
        if ch=='\n': f+=25
    return ','.join(out),f
if __name__=='__main__':
    k,f=keys(sys.argv[2].replace('\\n','\n'),int(sys.argv[1])); print(k); print(f,file=sys.stderr)
