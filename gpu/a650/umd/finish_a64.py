#!/usr/bin/env python3
# usage: finish_a64.py IN OUT. The installed ARM64 file must load vulkan_a650_a64.dll (System32\vulkan_freedreno.dll is elish's). Without
# this step every D3D11 device fails with 0x80004005.
import sys
b = open(sys.argv[1], 'rb').read(); a = b'vulkan_freedreno.dll\0'; n = b'vulkan_a650_a64.dll\0\0'
assert len(a) == len(n) and b.count(a) == 1, b.count(a)
open(sys.argv[2], 'wb').write(b.replace(a, n))
