@echo off
rem Claude: qcdx _HRV test (instantnoodle lead). Mass Storage: switch to the 8-Dec qcdx setup, then fastboot boot
rem the GPU0 _HRV=0x0D10 image with WinDbg (kd_extra.txt loads kd_qcdx_bps.txt when qcdx loads). Undo: 41.
cd /d "%~dp0"
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0qcdx_test.ps1"
if %errorlevel% neq 0 exit /b
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\kd_quick.ps1" -BootOnly -Image Mu-pipa-pcie-release-v2-gpu5-cca0-hrv0d10.img
