@echo off
rem Claude: undo the qcdx _HRV test (Mass Storage): back to the elish GPU stack. Then 39 as usual.
cd /d "%~dp0"
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0qcdx_test.ps1" -Undo
