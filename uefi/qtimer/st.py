import struct,zlib,lzma,uuid
def load(f):
    d=open(f,'rb').read(); ks,=struct.unpack_from('<I',d,8); page,=struct.unpack_from('<I',d,36)
    o=zlib.decompressobj(31); fd=o.decompress(d[page:page+ks]); return d,fd,o.unused_data
def u3(b,o): return int.from_bytes(b[o:o+3],'little')
def files(buf,base):
    # FV at base
    fvlen,=struct.unpack_from('<Q',buf,base+32); assert buf[base+40:base+44]==b'_FVH'
    hl,=struct.unpack_from('<H',buf,base+48); ext,=struct.unpack_from('<H',buf,base+52)
    p=base+hl
    if ext: p=base+ext+struct.unpack_from('<I',buf,base+ext+16)[0]
    p=base+((p-base+7)&~7); out=[]
    while p+24<=base+fvlen and buf[p:p+16]!=b'\xff'*16:
        size=u3(buf,p+20); out.append((p,str(uuid.UUID(bytes_le=bytes(buf[p:p+16])))[:8],buf[p+18],buf[p+19],size))
        p=base+((p-base+size+7)&~7)
    return out,p,base+fvlen
