#!/bin/bash
set -e
cd "$(dirname "$0")"
W=/home/claude/wdk; K=/home/claude/kmdf/kmdf133
mkdir -p out
for s in dby_sensors_main dby_slpi dby_fastrpc dby_qmi_sns dby_hid_sns smc_raw; do
clang-cl-18 --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /GS- /Gy /Zp8 /W3 \
 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path \
 -fms-compatibility-version=19.40 \
 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 \
 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 \
 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=15 \
 /imsvc $K/inc /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared /I. \
 $s.c /Foout/$s.obj
done
lld-link-18 /nologo /driver /subsystem:native,10.00 /entry:FxDriverEntry /machine:arm64 /nodefaultlib \
  /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /merge:.impcall=.rdata \
  /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
  /libpath:$W/lib/km_arm64 /libpath:$K/lib /out:out/dby-sensors.sys ntoskrnl.lib hal.lib wdfldr.lib wdfdriverentry.lib vhfkm.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib \
  out/dby_sensors_main.obj out/dby_slpi.obj out/dby_fastrpc.obj out/dby_qmi_sns.obj out/dby_hid_sns.obj out/smc_raw.obj
ls -la out/dby-sensors.sys
