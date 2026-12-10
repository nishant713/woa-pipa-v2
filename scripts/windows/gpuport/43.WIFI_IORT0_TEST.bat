@echo off
rem Claude: Wi-Fi coherency test = 42 with the IORT-segment-0-non-coherent image (iort0).  Tablet in UEFI Mass Storage: fetch the last run, install gpuport\next,
rem arm the display test (same as 39), then put the tablet in fastboot (hold Vol Down while it restarts):
rem WinDbg opens and the image below is fastboot-booted.  Optional: 42.PIPA_CYCLE_KD.bat <image.img>
cd /d "%~dp0"
rem the image name survives the elevation restart through a small file (arguments are lost there)
net session >nul 2>&1
if %errorlevel% neq 0 (
  if not "%~1"=="" (echo %~1> "%~dp0kd_image.txt") else (if exist "%~dp0kd_image.txt" move /y "%~dp0kd_image.txt" "%~dp0kd_image.old.txt" >nul)
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
set IMG=%~1
if "%IMG%"=="" if exist "%~dp0kd_image.txt" (
  set /p IMG=<"%~dp0kd_image.txt"
  move /y "%~dp0kd_image.txt" "%~dp0kd_image.old.txt" >nul
)
if "%IMG%"=="" set IMG=Mu-pipa-pcie-release-v2-gpu5-cca0-iort0.img
if not exist "%~dp0..\%IMG%" (
  echo Image not found: claude\%IMG%
  pause
  exit /b 1
)
echo Image to boot: %IMG%
set PIPA_NOPAUSE=1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0pipa_cycle.ps1" -Mode on
if %errorlevel% neq 0 (
  echo pipa_cycle failed - not booting.
  pause
  exit /b 1
)
echo.
echo ================================================================
echo  Mass Storage part done.  Now restart the tablet into FASTBOOT
echo  (hold Vol Down).  Image: %IMG%
echo ================================================================
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\kd_quick.ps1" -BootOnly -Image %IMG%
