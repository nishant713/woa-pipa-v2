@echo off
cd /d "%~dp0"
if exist stop.flag move /y stop.flag stop.flag.old >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0kd_night.ps1"
pause
