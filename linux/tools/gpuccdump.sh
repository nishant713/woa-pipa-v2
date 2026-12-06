#!/bin/sh
# Claude: read the GPU clock controller (GPU_CC 0x3d90000) and GMU power/clock registers under Linux,
# where the GPU works, to compare with Windows at the zap. Read-only: nothing is written to the hardware.
# If the tablet freezes, hold power to reboot.
# Run (GPU busy, so the GX side is powered):
#   glxgears >/dev/null 2>&1 & sleep 3; sudo sh /mnt/esp/gpuccdump.sh; kill %1
# -> writes /mnt/esp/gpudump/gpucc_linux_<time>.txt (22 fetches it)
ESP=$(dirname "$(readlink -f "$0")"); mkdir -p "$ESP/gpudump"
OUT="$ESP/gpudump/gpucc_linux_$(date +%Y%m%d_%H%M%S).txt"
{ uname -r; glxinfo -B 2>/dev/null | grep -i "renderer"; cat /sys/class/devfreq/*gpu*/cur_freq 2>/dev/null; } > "$OUT"; sync
python3 - "$OUT" <<'PY'
import mmap, os, sys, ctypes
out = open(sys.argv[1], 'a')
def log(s):
    out.write(s + '\n'); out.flush(); os.fsync(out.fileno())
fd = os.open('/dev/mem', os.O_RDWR | os.O_SYNC)
def dump(name, base, n):
    pg = base & ~0xfff; off = base - pg
    size = ((off + 4*n + 0xfff) // 0x1000) * 0x1000
    mm = mmap.mmap(fd, size, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=pg)
    rd = lambda o: ctypes.c_uint32.from_buffer(mm, o).value   # one 32-bit load, never a write
    log('==== %s 0x%x L%x:' % (name, base, n))
    for i in range(0, n, 4):
        log('# %x %s' % (base + 4*i, ' '.join('%08x' % rd(off + 4*(i+k)) for k in range(min(4, n-i)))))
R = [('GPU_CC PLL0/PLL1', 0x3d90000, 0x60),
     ('GPU_CC PLL1', 0x3d90100, 0x20),
     ('GPU_CC CBCR/GDSC/RCG', 0x3d91000, 0x180),
     ('GPU_CC GDS_HW_CTRL', 0x3d91540, 0x8),
     ('GPU_CC SMMU vote', 0x3d95000, 0x4),
     ('GMU SPTPRAC/GX ctl', 0x3d6a200, 0x10),
     ('GMU CX 0x1f800..', 0x3d7e000, 0x180),
     ('GMU AO 0x23b00..', 0x3d8ec00, 0x40)]
for r in R:
    try: dump(*r)
    except Exception as e: log('==== %s failed: %s' % (r[0], e))
log('==== done')
PY
sync; echo "Saved $OUT"
