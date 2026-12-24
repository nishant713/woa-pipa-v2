#!/bin/bash
# x64 (ARM64EC) UMDs + ARM64X forwarder. Run after ../build.sh.  Usage: UMD_W=<its work dir> ./build_x64.sh [out]
set -e
H=$(cd "$(dirname "$0")" && pwd); W=${UMD_W:?work dir of ../build.sh}; O=${1:-/tmp/x64}; L=/opt/llvm-mingw; export PATH=$L/bin:$PATH; I=/home/claude/wdk/inc/shared
mkdir -p $O/dist && cd $O
meson setup mesa $W/mesa --cross-file $H/ec.ini -Dbuildtype=release -Db_ndebug=true -Dplatforms=windows -Dvulkan-drivers=freedreno -Dgallium-drivers= -Dfreedreno-kmds=msm -Dllvm=disabled -Dopengl=false -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Dgbm=disabled -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dbuild-tests=false -Dvalgrind=disabled -Dlibunwind=disabled -Dmicrosoft-clc=disabled -Dspirv-to-dxil=false -Dzlib:default_library=static -Dc_link_args=-static -Dcpp_link_args=-static -Dc_args="-idirafter $I" -Dcpp_args="-idirafter $I"
T=src/freedreno/vulkan/vulkan_freedreno.dll
ninja -C mesa $T || true            # link fails: lld leaves EC weak entrypoints undefined
ninja -C mesa -t commands $T | tail -1 > link.sh
(cd mesa; sed 's/$/ -Wl,--error-limit=0 -Wl,--no-demangle/' ../link.sh | bash 2>../link.log) || true
grep "undefined symbol" link.log | sed 's/.*undefined symbol: //; s/ (EC symbol)$//' | sort -u | while read -r n; do printf '.globl "%s"\n.set "%s", 0\n' "$n" "$n"; done > weaknull.s
arm64ec-w64-mingw32-clang -c weaknull.s -o weaknull.o
(cd mesa; sed "s#\$# $O/weaknull.o#" ../link.sh | bash)
# D3D11 UMD: same sources, ARM64EC, loads vulkan_freedreno_x64.dll
cp -a $W/g/umd umd; rm -rf umd/build
sed -i 's/^#if defined(_M_IX86) || defined(__i386__)$/#if defined(__arm64ec__)\n    const char *icd_name = "vulkan_freedreno_x64.dll";\n#elif defined(_M_IX86) || defined(__i386__)/' umd/a740_vk_bootstrap.c
make -C umd -j3 PREFIX=arm64ec-w64-mingw32 DXVK_PATH=$W/dxvk WDK_INC=/home/claude/dbyv2/wdkinc
cp umd/build/adreno740_d3d11umd.dll dist/adreno740_d3d11umd_x64.dll; cp mesa/$T dist/vulkan_freedreno_x64.dll; llvm-strip dist/*_x64.dll
# ARM64X pure forwarder
echo > n.c; aarch64-w64-mingw32-clang -c n.c -o n_a.o; arm64ec-w64-mingw32-clang -c n.c -o n_e.o
printf 'LIBRARY adreno740_d3d11umd.dll\nEXPORTS\n OpenAdapter10_2=adreno740_d3d11umd_x64.OpenAdapter10_2\n A740D11SetWsiShell=adreno740_d3d11umd_x64.A740D11SetWsiShell\n' > x.def
sed 's/_x64\./_a64./' x.def > a.def
lld-link /dll /noentry /machine:arm64x n_a.o n_e.o /include:_load_config_used $L/aarch64-w64-mingw32/lib/libmingwex.a $L/arm64ec-w64-mingw32/lib/libmingwex.a /def:x.def /defarm64native:a.def /out:dist/adreno740_d3d11umd.dll /implib:fw.lib
# install as: adreno740_d3d11umd.dll (forwarder), adreno740_d3d11umd_a64.dll (renamed ARM64 build), *_x64.dll
# Package (1.0.0.106+, ../../Adreno650.inf, all UMDs in System32): the installed ARM64 UMD is binary-patched
# to load vulkan_a650_a64.dll (NUL padded) because System32\vulkan_freedreno.dll belongs to the elish driver:
#   "vulkan_freedreno.dll\0" -> "vulkan_a650_a64.dll\0\0"
