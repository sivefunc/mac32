#!/usr/bin/env python3
"""List the console commands recorded in a GoldSrc demo, or write a copy with more of them.

demo-commands.py IN.dem                 sections, frames and recorded commands
demo-commands.py IN.dem OUT.dem N:cmd   copy that runs cmd before drawn frame N (repeat N:cmd)

An HLTV recording shows a wall until a player is picked, so a benchmark copy needs
spec_autodirector 0, spec_mode 4, then +attack and -attack once players have joined."""
import struct
import sys
from collections import Counter
from pathlib import Path


def walk(d,off,end):
    while off<end:
        t=d[off]; s=off; off+=9
        if t in(0,1) or t>9: off+=464; n,=struct.unpack_from('<i',d,off); off+=4+n
        elif t==3: off+=64
        elif t==4: off+=32
        elif t==6: off+=84
        elif t==7: off+=8
        elif t==8: n,=struct.unpack_from('<i',d,off+4); off+=8+n+16
        elif t==9: n,=struct.unpack_from('<i',d,off); off+=4+n
        yield t,s,off
        if t==5: return
def sections(d):
    o,=struct.unpack_from('<i',d,540); n,=struct.unpack_from('<i',d,o)
    return o,[struct.unpack_from('<i64siifiii',d,o+4+92*i) for i in range(n)]
if __name__=='__main__':
    d=Path(sys.argv[1]).read_bytes(); assert d[:6]==b'HLDEMO'
    do,sec=sections(d); print('proto',struct.unpack_from('<ii',d,8),'map',d[16:276].split(b'\0')[0])
    for e in sec:
        c=Counter(); cmds=[]; last=0
        for t,a,b in walk(d,e[6],len(d)):
            c[t]+=1; last=b
            if t==3: cmds.append((c[1],struct.unpack_from('<f',d,a+1)[0],d[a+9:a+73].split(b'\0')[0].decode('latin1')))
        print(e[1].split(b'\0')[0],'time',round(e[4],1),'frames',e[5],'offset',e[6],'len',e[7],'walked',last-e[6],dict(c)); print('  cmds',len(cmds),cmds[:12])
    if len(sys.argv)>2:
        add=sorted((int(x.split(':',1)[0]),x.split(':',1)[1].encode()) for x in sys.argv[3:]); e=sec[1]
        out=bytearray(d[:e[6]]); n=0; i=0; prev=e[6]
        for t,a,b in walk(d,e[6],len(d)):
            if t==1:
                while i<len(add) and n>=add[i][0]:
                    out+=d[prev:a]; prev=a; assert len(add[i][1])<64
                    out+=b'\3'+d[a+1:a+9]+add[i][1].ljust(64,b'\0'); i+=1
                n+=1
        assert i==len(add); out+=d[prev:do]; g=len(out)-do; nd=len(out)
        out+=d[do:]; struct.pack_into('<i',out,540,nd)
        struct.pack_into('<i',out,nd+4+92+88,e[7]+g)
        with open(sys.argv[2],'xb') as f: f.write(out)
        print('wrote',sys.argv[2],'+',g)
