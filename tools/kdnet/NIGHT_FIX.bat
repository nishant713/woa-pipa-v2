@echo off
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
cd /d "%~dp0"
if exist stop.flag move /y stop.flag stop.flag.old >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0night_fix.ps1"
pause
