@echo off
rem Claude: pipa test cycle in ONE step (tablet in UEFI Mass Storage): fetch the last run, install gpuport\next, arm the display test.
rem Then boot Windows.  Logs: claude\logs\run_<time>\summary.txt
cd /d "%~dp0"
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0pipa_cycle.ps1"
