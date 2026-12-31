#!/bin/bash
# pipa: pipatorch.sys with clang-cl/lld-link and the WDK headers
set -e
cd "$(dirname "$0")"
W=/home/claude/wdk
mkdir -p out
CF="--target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Oy- /GS- /Gy /Zp8 /W3 -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas -Wno-nonportable-include-path -Wno-sizeof-array-div -Wno-deprecated-declarations -Wno-microsoft-cast -fms-compatibility-version=19.40 /D_ARM64_ /DARM64 /D_WIN64 /DSTD_CALL /DCONDITION_HANDLING=1 /DNT_INST=0 /DWIN32=100 /D_NT1X_=100 /DWINNT=1 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000008 /DPOOL_NX_OPTIN=1 /D_USE_DECLSPECS_FOR_SAL=0 /DDXGKDDI_INTERFACE_VERSION=0x5023 /imsvc $W/inc/km /imsvc $W/inc/km/crt /imsvc $W/inc/shared /imsvc $W/inc/wdkshared"
OBJ=""
for s in pipatorch.c; do
  clang-cl-18 $CF $s /Foout/${s%.c}.obj 2>&1 | grep -E "error" || true
  OBJ="$OBJ out/${s%.c}.obj"
done
lld-link-18 /nologo /driver /subsystem:native,10.00 /entry:DriverEntry /machine:arm64 /nodefaultlib \
  /incremental:no /release /opt:ref /opt:icf /tsaware:no /include:_load_config_used \
  /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
  /libpath:$W/lib/km_arm64 /out:out/pipatorch.sys ntoskrnl.lib hal.lib ntstrsafe.lib libcntpr.lib bufferoverflowfastfailk.lib $OBJ

ls -la out/pipatorch.sys
/opt/llvm-mingw-20251216-ucrt-ubuntu-22.04-x86_64/bin/aarch64-w64-mingw32-clang -O2 -s -municode -mwindows flashlight.c -o out/Flashlight.exe
