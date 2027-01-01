#!/bin/bash
# pipacamks.sys: clang + WDK headers
set -e
cd "$(dirname "$0")"; W=/home/claude/wdk; mkdir -p out
CF="--target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Oy- /GS- /Gy /W3 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path -Wno-deprecated-declarations -Wno-microsoft-cast -Wno-unused-function -fms-compatibility-version=19.40 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0"
clang-cl-18 $CF /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared pipacamks.c /Foout/pipacamks.obj
clang-cl-18 --target=aarch64-pc-windows-msvc /nologo /c /O2 /GS- /Zl /W3 pixels.c /Foout/pixels.obj
lld-link-18 /nologo /driver /subsystem:native,10.00 /entry:DriverEntry /machine:arm64 /nodefaultlib /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP /libpath:$W/lib/km_arm64 /out:out/pipacamks.sys ntoskrnl.lib hal.lib ks.lib ksguid.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib out/pipacamks.obj out/pixels.obj
ls -l out/pipacamks.sys
