#!/bin/bash
set -e
cd "$(dirname "$0")"
W=/home/claude/wdk
mkdir -p out
for s in pipausbc pe port; do
clang-cl-18 --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /GS- /Gy /Zp8 /W3 \
 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path \
 -fms-compatibility-version=19.40 \
 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 \
 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 \
 /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /I. \
 $s.c /Foout/$s.obj
done
lld-link-18 /nologo /driver /subsystem:native,10.00 /entry:DriverEntry /machine:arm64 /nodefaultlib \
  /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /merge:.impcall=.rdata \
  /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
  /libpath:$W/lib/km_arm64 /out:out/pipausbc.sys ntoskrnl.lib hal.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib out/pipausbc.obj out/pe.obj out/port.obj
ls -la out/pipausbc.sys

gcc -Wall -Wextra -Wno-missing-field-initializers -iquote . -fsanitize=address,undefined -g -o /tmp/pdsim pe.c tests/sim.c && /tmp/pdsim | tail -2
gcc -Wall -fsanitize=address,undefined -g -o /tmp/porttest port.c tests/port_test.c && /tmp/porttest
