@echo off
rem Claude: boot only (no Mass Storage step): wait for fastboot, open WinDbg, fastboot boot the image. Optional: 44.BOOT_KD.bat <image.img>
cd /d "%~dp0"
set IMG=%~1
if "%IMG%"=="" set IMG=Mu-pipa-pcie-release-v2-gpu5-cca0.img
echo Image to boot: %IMG%  - put the tablet in FASTBOOT (hold Vol Down while it restarts)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\kd_quick.ps1" -BootOnly -Image %IMG%
