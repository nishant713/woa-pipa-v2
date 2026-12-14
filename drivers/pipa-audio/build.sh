#!/bin/bash
# pipa-audio: clang-cl cross-build (C + C++ PortCls) against the WDK.
set -e
cd "$(dirname "$0")"
W=/home/claude/wdk
mkdir -p out
COMMON="--target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /GS- /Gy /Zp8 /W3 \
 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path \
 -Wno-unused-variable -Wno-unused-function \
 -fms-compatibility-version=19.40 \
 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 \
 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 \
 /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared"
OBJS=""
for f in src/*.c; do o=out/$(basename ${f%.c}).obj; clang-cl $COMMON $f /Fo$o; OBJS="$OBJS $o"; done
for f in src/*.cpp; do o=out/$(basename ${f%.cpp}).obj; clang-cl $COMMON /TP /EHs-c- /GR- $f /Fo$o; OBJS="$OBJS $o"; done
lld-link /nologo /driver /subsystem:native,10.00 /entry:GsDriverEntry /machine:arm64 /nodefaultlib \
  /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /merge:.impcall=.rdata \
  /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
  /libpath:$W/lib/km_arm64 /out:out/pipa-audio.sys ntoskrnl.lib hal.lib portcls.lib stdunk.lib ks.lib ksguid.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib no_cfg_support.lib $OBJS
ls -la out/pipa-audio.sys
