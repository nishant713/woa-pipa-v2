#!/bin/bash
# cfg.sh <a64|ec|x86>
set -e; cd /home/claude/gl; export PATH=/opt/llvm-mingw/bin:$PATH; I=/home/claude/wdk/inc/shared; P=/home/claude/woa-pipa-pvt/a650/umd
case $1 in a64) X=$P/a64.ini; S=;; ec) X=$P/x64/ec.ini; S=_x64;; x86) X=$PWD/x86.ini; S=_x86;; esac
meson setup b-$1 mesa-u --cross-file $X -Dbuildtype=release -Db_ndebug=true -Dplatforms=windows -Dvulkan-drivers=freedreno -Dgallium-drivers=zink -Dfreedreno-kmds=msm -Dllvm=disabled -Dopengl=true -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Dgbm=disabled -Dvideo-codecs= -Dzstd=disabled -Dexpat=disabled -Dbuild-tests=false -Dvalgrind=disabled -Dlibunwind=disabled -Dmicrosoft-clc=disabled -Dspirv-to-dxil=false -Dzlib:default_library=static -Dc_link_args=-static -Dcpp_link_args=-static -Dc_args="-idirafter $I" -Dcpp_args="-idirafter $I" -Dgallium-wgl-dll-name=adreno740_ogl_zink$S
