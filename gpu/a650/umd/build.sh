#!/bin/bash
# umi Adreno UMDs for pipa (ARM64 only). Needs: llvm-mingw in /opt, WDK headers, github + gitlab.freedesktop.org
set -e
U=${UMI:?path to windows_oem_xiaomi_umi clone (@7217db8)}; W=${1:-/tmp/umdbuild}; H=$(cd "$(dirname "$0")" && pwd); export PATH=/opt/llvm-mingw/bin:$PATH
mkdir -p $W/mesa $W/g; cd $W/mesa; git init -q .; git fetch -q --depth 1 https://gitlab.freedesktop.org/mesa/mesa.git 3b45ed48e81f5237e66199add1d4aaa25150e270; git checkout -q FETCH_HEAD
cp -a $U/Source/GPU/umd-mesa/overlay/src/freedreno/drm/wddm src/freedreno/drm/
python3 -I $U/Source/GPU/umd-mesa/apply_turnip_27.py $PWD
sed -i 's/^int clock_gettime(int clk.*$/\/* pipa: llvm-mingw provides clock_gettime *\//' src/freedreno/drm/wddm/fd_wddm.c
python3 -I $H/fix_idd_adapter.py $W/mesa   # do not pick the virtual adapter Windows adds while casting (Miracast)
I=/home/claude/wdk/inc/shared
meson setup $W/mesabuild --cross-file $H/a64.ini -Dbuildtype=release -Db_ndebug=true -Dplatforms=windows -Dvulkan-drivers=freedreno -Dgallium-drivers= -Dfreedreno-kmds=msm -Dllvm=disabled -Dopengl=false -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Dgbm=disabled -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dbuild-tests=false -Dvalgrind=disabled -Dlibunwind=disabled -Dmicrosoft-clc=disabled -Dspirv-to-dxil=false -Dzlib:default_library=static -Dc_link_args=-static -Dcpp_link_args=-static -Dc_args="-idirafter $I" -Dcpp_args="-idirafter $I"
ninja -C $W/mesabuild src/freedreno/vulkan/vulkan_freedreno.dll
git clone -q --branch umd --recurse-submodules --shallow-submodules https://github.com/anonymix007/dxvk $W/dxvk; git -C $W/dxvk checkout -q 086cea5b
python3 -I $U/Source/GPU/d3d11-dxvk/apply_dxvk_adreno740.py $W/dxvk
sed -i "s/ENABLE_FEATURE(vk12, storageBuffer8BitAccess, true)/ENABLE_FEATURE(vk12, storageBuffer8BitAccess, false)/" $W/dxvk/src/dxvk/dxvk_device_info.cpp   # A650 turnip has no 8-bit SSBO; DXVK must not require it
cp -a $U/Source/GPU/d3d11-dxvk $W/g/umd; cp -a $H/../kmd-src $W/kmd 2>/dev/null || cp -a /home/claude/a650/kmd $W/kmd
python3 -I $H/fix_early_context.py $W/g/umd   # GetGPUThreadPriority on a fresh device (Miracast)
make -C $W/g/umd -j4 DXVK_PATH=$W/dxvk WDK_INC=/home/claude/dbyv2/wdkinc
# pipa, 1 Jan 2027: run fix_video_rotation.py $W/dxvk before the make above, then finish_a64.py on build/dist/adreno740_d3d11umd.dll
