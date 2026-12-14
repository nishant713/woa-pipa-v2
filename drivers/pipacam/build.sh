#!/bin/bash
set -e
cd "$(dirname "$0")"
W=/home/claude/wdk; K=$W/kmdf133
for f in pipacam camss_stage2; do clang-cl --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /GS- /Gy /Zp8 /W3 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path -fms-compatibility-version=19.40 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared /imsvc $K/inc $f.c /Fo$f.obj || exit 1; done
lld-link /nologo /driver /subsystem:native,10.00 /entry:FxDriverEntry /machine:arm64 /nodefaultlib /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /merge:.impcall=.rdata /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP /section:INIT,ERD /libpath:$W/lib/km_arm64 /libpath:$K/lib /out:pipacam.sys ntoskrnl.lib hal.lib ntstrsafe.lib wdfldr.lib wdfdriverentry.lib bufferoverflowfastfailk.lib no_cfg_support.lib pipacam.obj camss_stage2.obj
ls -l pipacam.sys
