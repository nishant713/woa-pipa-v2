#!/bin/bash
# OpenGL 4.6 (Zink on Turnip) for ARM64, x64 (ARM64EC) and x86, plus x86 Turnip and x86 D3D11 UMD for pipa.
# Needs: umi clone @7217db8 ($UMI), llvm-mingw in /opt, WDK headers. Base Mesa 3b45ed48.
# Order: Mesa + umi overlay + apply_turnip_27.py --zink-name adreno740_ogl_zink, pipa.patch, cfg.sh a64|ec|x86, ninja,
# then the dispatchers and the x86 D3D11 UMD. x86 vulkan_freedreno.dll is installed as vulkan_freedreno_x86.dll.
set -e
U=${UMI:?}; H=$(cd "$(dirname "$0")" && pwd); W=${1:-/home/claude/gl}; export PATH=/opt/llvm-mingw/bin:$PATH; mkdir -p $W/dist $W/g; cd $W
git init -q mesa-u; (cd mesa-u; git fetch -q --depth 1 https://gitlab.freedesktop.org/mesa/mesa.git 3b45ed48e81f5237e66199add1d4aaa25150e270; git checkout -q FETCH_HEAD)
cp -a $U/Source/GPU/umd-mesa/overlay/src/. mesa-u/src/; python3 -I $U/Source/GPU/umd-mesa/apply_turnip_27.py $W/mesa-u --zink-name adreno740_ogl_zink
python3 -I $H/../fix_idd_adapter.py $W/mesa-u; patch -d mesa-u -p1 < $H/pipa.patch; cp $H/x86.ini .
for a in a64 ec x86; do $H/cfg.sh $a; done
ninja -C b-a64 src/gallium/targets/wgl/adreno740_ogl_zink.dll; ninja -C b-ec src/gallium/targets/wgl/adreno740_ogl_zink_x64.dll
ninja -C b-x86 src/gallium/targets/wgl/adreno740_ogl_zink_x86.dll src/freedreno/vulkan/vulkan_freedreno.dll
S=mesa-u/src/gallium/targets/wgl; E=/opt/llvm-mingw/arm64ec-w64-mingw32/lib; C="-std=c11 -Oz -Wall"
for D in adreno740_ogl adreno740_ogl_x86; do sed "s/@ICD_FILENAME@/$D.dll/" $S/adreno740_ogl_dispatch.rc.in > $D.rc; done
i686-w64-mingw32-windres -O res -i adreno740_ogl_x86.rc -o x86.res; aarch64-w64-mingw32-windres -O res -i adreno740_ogl.rc -o a64.res
i686-w64-mingw32-clang $C -shared -nostdlib -s -Wl,--gc-sections,--kill-at,--enable-stdcall-fixup,--entry,_DispatchEntry@12 $S/adreno740_ogl_dispatch.c $S/adreno740_ogl_dispatch.def x86.res -ladvapi32 -lkernel32 -lmingw32 -lmingwex -o dist/adreno740_ogl_x86.dll
aarch64-w64-mingw32-clang $C -c $S/adreno740_ogl_dispatch.c -o a.o; arm64ec-w64-mingw32-clang $C -c $S/adreno740_ogl_dispatch.c -o e.o
aarch64-w64-mingw32-clang -marm64x -shared -nostdlib -s -Wl,--gc-sections -Wl,--entry,DispatchEntry -Wl,-Xlink=-defarm64native:$S/adreno740_ogl_dispatch.def a.o e.o $S/adreno740_ogl_dispatch.def a64.res -ladvapi32 -lkernel32 -lmingw32 -lmingwex $E/libadvapi32.a $E/libkernel32.a $E/libmingwex.a -o dist/adreno740_ogl.dll
# x86 D3D11: dxvk prepared as in ../build.sh ($W/dxvk), KMD source next to it for adreno740_escape.h
cp -a $U/Source/GPU/d3d11-dxvk g/umdx86; [ -d kmd ] || cp -a /home/claude/a650/kmd kmd
python3 -I $H/../fix_early_context.py $W/g/umdx86
make -C g/umdx86 -j3 PREFIX=i686-w64-mingw32 EXTRA_LDFLAGS=-Wl,--kill-at UMD_NAME=adreno740_d3d11umd_x86 DXVK_PATH=$W/dxvk WDK_INC=/home/claude/dbyv2/wdkinc
