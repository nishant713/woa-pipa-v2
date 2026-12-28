#!/bin/bash
set -e
cd "$(dirname "$0")"
W=${WDK:-$HOME/wdk}   # folder with inc/ and lib/ of the Windows 11 WDK (22621), clang-cl and lld-link 18
K=${KMDF:-$HOME/kmdf133}   # KMDF 1.33 headers and libs
mkdir -p out
clang-cl-18 --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /GS- /Gy /Zp8 /W3 \
 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path \
 -fms-compatibility-version=19.40 \
 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 \
 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 \
 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=15 \
 /imsvc $K/inc /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared \
 nt36532spi.c /Foout/nt36532spi.obj
lld-link-18 /nologo /driver /subsystem:native,10.00 /entry:FxDriverEntry /machine:arm64 /nodefaultlib \
  /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /merge:.impcall=.rdata \
  /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
  /libpath:$W/lib/km_arm64 /libpath:$K/lib /out:out/nt36532spi.sys ntoskrnl.lib hal.lib wdfldr.lib wdfdriverentry.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib out/nt36532spi.obj
ls -la out/nt36532spi.sys
