import struct, sys
d=open(sys.argv[1],'rb').read()
hid,proj,cust,ver,auth,ddt_size,ddt_num,hoff,hver=struct.unpack_from('<I24s16s4sIIIII',d,0)
print('id %x proj %s cust %s ver %s ddt_size %d num %d off %d hver %x'%(hid,proj.rstrip(b'\0'),cust.rstrip(b'\0'),ver.hex(),ddt_size,ddt_num,hoff,hver))
for i in range(ddt_num):
    o=hoff+i*ddt_size
    typ,name,idx,bus,addr,prof,dtype,dsize,doff,crc=struct.unpack_from('<I16sHHHHIIII',d,o)
    extra=''
    if ddt_size>=120:
        pstr=d[o+56:o+88].rstrip(b'\0'); chip=struct.unpack_from('<I',d,o+88)[0]; extra='prof_str=%s chip=%x'%(pstr,chip)
    print(i,'type %x name %s idx %d bus %d addr %x prof %d dtype %d size %d off %d %s'%(typ,name.rstrip(b'\0'),idx,bus,addr,prof,dtype,dsize,doff,extra))
