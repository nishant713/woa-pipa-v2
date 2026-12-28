from st import *
import struct,lzma
def inner(p):
    d,fd,tail=load(p); h=0xd088; c=fd[h+24:h+u3(fd,h)]
    x=lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(c,max_length=int.from_bytes(c[5:13],'little'))
    fl,_,_=files(x,8); ofl,_,_=files(fd,0x70); out={}
    for q,g,ty,a,sz in fl+[]:
        hd=bytearray(x[q:q+24]); assert (sum(hd)-hd[17]-hd[23])&255==0,(g,'ck')
        out.setdefault((g,q<0x461300),[]).append(x[q:q+sz])
    for q,g,ty,a,sz in ofl:
        hd=fd[q:q+24]; assert (sum(hd)-hd[17]-hd[23])&255==0
    return fl,x,tail,len(ofl)
a=inner('/tmp/img/boot_a.img'); b=inner('/tmp/img/qtimer.img')
print(len(a[0]),len(b[0]),a[2]==b[2],a[3],b[3])
diff=[g for (q,g,ty,at,sz),(q2,g2,ty2,a2,s2) in zip(a[0],b[0]) if a[1][q:q+sz]!=b[1][q2:q2+s2]]; print('files changed',diff)
x=b[1]; r=0x461318
while r<0x461300+b[0][[f[0] for f in b[0]].index(0x461300)][4]:
    n=u3(x,r); s=x[r+4:r+n]
    if s[:4] in (b'CSRT',b'DSDT'): print(s[:4],len(s),sum(s)&255)
    if s[:4]==b'CSRT':
        o=36
        while o<len(s):
            L,v,_,dev=struct.unpack_from('<I4sIH',s,o); print(' group',v,hex(dev),L); o+=L
    if s[:4]==b'GTDT':
        pc,po=struct.unpack_from('<II',s,88); print(' GTDT platform timers',pc,po,s[po:].hex() if pc else '')
    r+=(n+3)&~3
