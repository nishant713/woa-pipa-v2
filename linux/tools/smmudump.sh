#!/bin/sh
# Claude: read the GPU SMMU (0x3da0000) configuration under Linux, where the GPU works, to compare with Windows.
# Read-only (nothing is written to the hardware). If the tablet freezes, hold power to reboot.
# Run: sudo sh /mnt/esp/smmudump.sh   -> writes /mnt/esp/gpudump/smmu_linux_<time>.txt (22 fetches it)
ESP=$(dirname "$(readlink -f "$0")"); mkdir -p "$ESP/gpudump"
OUT="$ESP/gpudump/smmu_linux_$(date +%Y%m%d_%H%M%S).txt"
{ uname -r; glxinfo -B 2>/dev/null | grep -i "renderer"; } > "$OUT"; sync
python3 - "$OUT" <<'PY'
import mmap, os, sys, ctypes
out = open(sys.argv[1], 'a')
def log(s):
    out.write(s + '\n'); out.flush(); os.fsync(out.fileno())
fd = os.open('/dev/mem', os.O_RDWR | os.O_SYNC)
BASE, SIZE = 0x3da0000, 0xd000
mm = mmap.mmap(fd, SIZE, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=BASE)
def rd(off):
    return ctypes.c_uint32.from_buffer(mm, off).value   # one 32-bit load, never a write
def dump(name, off, n):
    log('==== %s 0x%x:' % (name, BASE + off))
    for i in range(0, n, 4):
        log('# %x %s' % (BASE + off + 4*i, ' '.join('%08x' % rd(off + 4*(i+k)) for k in range(min(4, n-i)))))
dump('GR0 sCR0/IDR/GFSR', 0x0, 0x20)
dump('SMR[0..31]', 0x800, 0x20)
dump('S2CR[0..31]', 0xc00, 0x20)
dump('CBAR[0..7]', 0x1000, 8)
dump('CBA2R[0..7]', 0x1800, 8)
for cb in range(5):   # CB5+ hangs the bus on Windows - not read
    o = 0x8000 + cb*0x1000
    dump('CB%d SCTLR..' % cb, o, 4)
    dump('CB%d TTBR0,TTBR1,TCR2?,TCR,CONTEXTIDR,MAIR0,MAIR1' % cb, o + 0x20, 8)
    dump('CB%d FSR,FSRRESTORE,FAR,FSYNR0,FSYNR1' % cb, o + 0x58, 6)
log('==== done')
PY
sync; echo "Saved $OUT"
