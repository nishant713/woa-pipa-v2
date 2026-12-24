#!/bin/bash
# D3D12 UMD (vkd3d-proton + SharkyWoA WDDM bridge) for A650: ARM64, ARM64EC and ARM64X forwarder.
# Usage: KMDSRC=<umi repo>/Source/GPU/kmd WDKINC=<wdk include> ./build_d3d12.sh <workdir>
set -e
HERE=$(cd "$(dirname "$0")" && pwd); W=${1:?workdir}; : ${KMDSRC:?} ${WDKINC:?}
L=${LLVM_MINGW:-/opt/llvm-mingw}; export PATH=$L/bin:$PATH
mkdir -p "$W"; cd "$W"
[ -d vkd3d ] || { git clone https://github.com/HansKristian-Work/vkd3d-proton vkd3d; git -C vkd3d checkout f5210c14; git -C vkd3d submodule update --init --recursive; git -C vkd3d apply "$HERE/vkd3d-pipa.patch"; }
# the bridge includes "../../kmd/..."
mkdir -p g/d3d12; cp -r "$KMDSRC" kmd; cp "$HERE"/bridge/* g/d3d12/
INC="-I. -I$W/vkd3d/subprojects/dxil-spirv -I$W/vkd3d/khronos/Vulkan-Headers/include -idirafter $WDKINC/um -idirafter $WDKINC/shared -idirafter $WDKINC/km"
for a in a64:aarch64:a64 ec:arm64ec:x64; do
  IFS=: read n p out <<< "$a"; B=$W/build-$n
  meson setup $B vkd3d --cross-file "$HERE/$n.ini" -Dbuildtype=release -Db_ndebug=true -Ddefault_library=static
  ninja -C $B
  (cd g/d3d12; mkdir -p $n dist
   for f in a740_d12_vk adreno740_d3d12umd; do $p-w64-mingw32-clang++ -std=gnu++17 -O2 -DNDEBUG -w $INC -c $f.cpp -o $n/$f.o; done
   $p-w64-mingw32-clang++ -shared -static -s -o dist/adreno740_d3d12umd_$out.dll $n/*.o adreno740_d3d12umd.def \
     -Wl,--whole-archive $B/libs/vkd3d/libvkd3d-proton.a -Wl,--no-whole-archive -Wl,--start-group \
     $B/libs/vkd3d-shader/libvkd3d-shader.a $B/libs/vkd3d-common/libvkd3d_common.a $B/subprojects/dxil-spirv/libdxil-spirv.a \
     $B/subprojects/dxil-spirv/libdxbc_spv_module.a $B/subprojects/dxil-spirv/subprojects/dxbc-spirv/libdxbc_spv.a \
     -Wl,--end-group -lgdi32 -lversion -lpathcch -lole32 -luuid -ldxguid)
done
# ARM64X pure forwarder
cd g/d3d12
for n in x:x64 a:a64; do IFS=: read d s <<< "$n"; printf 'LIBRARY adreno740_d3d12umd.dll\nEXPORTS\n OpenAdapter12=adreno740_d3d12umd_%s.OpenAdapter12\n' $s > $d.def; done
echo > empty.c; aarch64-w64-mingw32-clang -c empty.c -o n_a.o; arm64ec-w64-mingw32-clang -c empty.c -o n_e.o
lld-link /dll /noentry /machine:arm64x n_a.o n_e.o /include:_load_config_used $L/aarch64-w64-mingw32/lib/libmingwex.a $L/arm64ec-w64-mingw32/lib/libmingwex.a /def:x.def /defarm64native:a.def /out:dist/adreno740_d3d12umd.dll /implib:fw.lib
