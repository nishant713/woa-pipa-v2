import struct,zlib,lzma,sys,gzip,hashlib
from st import *
d,fd,tail=load('/tmp/img/boot_a.img'); fd=bytearray(fd)
h=0xd088; ffs=0xd070; c=bytes(fd[h+24:h+u3(fd,h)])
x=bytearray(lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(c,max_length=int.from_bytes(c[5:13],'little')))
F=0x461300; S=0x4cbed4; fsz=u3(x,F+20); ssz=u3(x,S)
assert x[S+3]==0x19 and x[S+4:S+8]==b'CSRT'
t=bytearray(x[S+4:S+ssz]); assert len(t)==struct.unpack_from('<I',t,4)[0]
assert struct.pack('<4sIHH',b'QCOM',0,0x100A,0) not in t
g=struct.pack('<I4sIHHHHI',24+32,b'QCOM',0,0x100A,0,0,0,0)+struct.pack('<IHHIIQII',0x20,2,0,0,1,0x17C21000,19200000,40)
assert len(g)==56
t+=g; struct.pack_into('<I',t,4,len(t)); t[9]=0; t[9]=(-sum(t))&255
newsec=(len(t)+4).to_bytes(3,'little')+b'\x19'+t
newf=bytearray(x[F:S])+newsec+x[S+((ssz+3)&~3) if False else S+ssz:F+fsz]
# keep 4-byte alignment of following sections
pad=((ssz+3)&~3)-ssz
newf=bytearray(x[F:S])+newsec+b'\0'*((-len(newsec))&3)+x[S+ssz+pad:F+fsz]
assert len(newf)==fsz+56
def fix_ffs(f):
    f[16]=0; st=f[23]; fc=f[17]; f[23]=0; f[17]=0; f[16]=(-sum(f[:24]))&255; f[17]=fc; f[23]=st
newf[20:23]=len(newf).to_bytes(3,'little'); assert not newf[19]&0x40; fix_ffs(newf)
fl,end,lim=files(x,8)
oa=8+((F-8+fsz+7)&~7); rest=x[oa:end]
na=8+((F-8+len(newf)+7)&~7)
body=newf+b'\xff'*(na-F-len(newf))+rest
assert F+len(body)<=lim
y=x[:F]+body+b'\xff'*(lim-F-len(body))+x[lim:]
assert len(y)==len(x)
comp=bytearray(lzma.compress(bytes(y),format=lzma.FORMAT_ALONE,filters=[{'id':lzma.FILTER_LZMA1,'preset':9,'dict_size':1<<24,'lc':3,'lp':0,'pb':2}]))
struct.pack_into('<Q',comp,5,len(y))
sec=bytearray(fd[h:h+24]); sec[0:3]=(24+len(comp)).to_bytes(3,'little'); sec+=comp
old_end=ffs+u3(fd,ffs+20)
o=bytearray(fd[ffs:ffs+24]); o[20:23]=(24+len(sec)).to_bytes(3,'little'); o[16]=0; st=o[23];fc=o[17];o[23]=0;o[17]=0;o[16]=(-sum(o))&255;o[17]=fc;o[23]=st
assert not o[19]&0x40
newffs=o+sec; assert all(b==0xff for b in fd[old_end:])
fdn=fd[:ffs]+newffs; assert len(fdn)<len(fd); fdn+=b'\xff'*(len(fd)-len(fdn))
k=gzip.compress(bytes(fdn),9,mtime=0)+tail
page,=struct.unpack_from('<I',d,36); rs,=struct.unpack_from('<I',d,16); ks,=struct.unpack_from('<I',d,8)
al=lambda n:(n+page-1)//page*page
rd=d[page+al(ks):page+al(ks)+rs]
for off in (24,): assert struct.unpack_from('<I',d,off)[0]==0, 'second stage present'
assert struct.unpack_from('<I',d,1632)[0]==0, 'recovery dtbo present'
hd=bytearray(d[:page]); struct.pack_into('<I',hd,8,len(k))
sh=hashlib.sha1()
for blob in (k,rd,b'',b''): sh.update(blob); sh.update(struct.pack('<I',len(blob)))
hd[576:608]=sh.digest().ljust(32,b'\0')
out=bytes(hd)+k.ljust(al(len(k)),b'\0')+rd.ljust(al(rs),b'\0')
open(sys.argv[1],'wb').write(out); print(len(out),hashlib.sha256(out).hexdigest(),'csrt',len(t))
