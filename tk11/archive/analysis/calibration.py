#!/usr/bin/env python3
"""Decodes the factory calibration of a TK11: squelch, power, battery, VOX, etc.

Backs up what tk11/docs/tk11-factory-data.md says. Only reads a file: the dump of the
factory area (68 KB), or of the whole flash (2 MB).

    python3 tk11/archive/analysis/calibration.py tk11/archive/dumps/tk11-factory-<date>.bin
"""

import struct
import sys
if len(sys.argv) != 2:
    sys.exit(__doc__)
d=open(sys.argv[1],'rb').read()
if len(d) == 0x200000:
    d=d[0x90000:0xA1000]
def at(a,n): return d[a-0x90000:a-0x90000+n]
def u(fmt,a): return struct.unpack('<'+fmt, at(a,struct.calcsize('<'+fmt)))
S=u('13I',0x99030); E=u('13I',0x99068)
t1,t2=at(0xA0000,0x138),at(0xA0138,0x138)
diff=[hex(i) for i in range(0x138) if t1[i]!=t2[i]]
print('squelch tables: 2 x 13 x 24 bytes, end', hex(0xA0000+2*13*24), 'differences:', diff)
rows=[]
for b in range(13):
    r=at(0xA0000+b*24,24); f=[struct.unpack('Bb',r[i:i+2]) for i in range(0,12,2)]
    rest=struct.unpack('<hhH',r[12:18]); rows.append(f)
    lv=lambda L:[x+y*L for x,y in f]
    ok=all(0<=v<=255 for L in range(10) for v in lv(L)) and all(lv(L)[0]>lv(L)[1] and lv(L)[2]<lv(L)[3] and lv(L)[4]<lv(L)[5] for L in range(10))
    print(f'{b:2} {S[b]/1e5:8.3f}-{E[b]/1e5:8.3f}', f, rest, 'L1',lv(1),'L9',lv(9),'coherent' if ok else 'INCOHERENT')
print('TX power rows 0x0A0270:')
for i in range(8):
    r=at(0xA0270+i*16,16); b=i+2
    print(f'  {S[b]/1e5:7.1f}-{E[b]/1e5:7.1f}', list(r[:3]),list(r[3:6]),list(r[6:9]), hex(r[9]))
base=0xA02F0
print('K5 offsets relative to battery: VOX1 +0x10, VOX0 +0x28, mic +0x40, misc +0x48')
print('battery mV',u('6H',base)); print('VOX1',u('10H',base+0x10)); print('VOX0',u('10H',base+0x28)); print('mic',list(at(base+0x40,5)))
print('misc +0x48',u('hhBBBB',base+0x48)); print('IF',u('I',0xA0340)[0]/1e5); print('0x348',at(0xA0348,8).hex(' '),'float',u('f',0xA0350))
for i in range(4): print('600M', [x/1e5 for x in u('III',0xA0358+16*i)])
print('flags', list(at(0x99000,8)), list(at(0x99010,13)), list(at(0x99020,13)))
op=[60,72,84,96,108,120,132,144,156,168]; cl=[56,68,80,92,104,116,128,140,152,164]; no=[64,59,54,49,44,38,33,28,23,18]; nc=[68,63,58,53,48,42,37,32,27,22]; gc=[104,94,84,74,64,54,44,34,24,14]; go=[100,90,80,70,60,50,40,30,20,10]
print('level | Fusion rssi/noise/glitch open | factory VHF | factory UHF')
for L in range(1,10):
    f=lambda b:[rows[b][k][0]+rows[b][k][1]*L for k in (0,2,4)]
    print(L,(op[L],no[L],go[L]),f(5),f(8))
