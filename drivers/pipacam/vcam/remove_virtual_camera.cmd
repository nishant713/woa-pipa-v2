@echo off
rem pipa (Claude 14 Dec): removes the "pipa front camera" virtual camera again.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -FilePath %~f0 -Verb RunAs" & exit /b)
cd /d "%~dp0"
pipavcam_setup.exe remove
