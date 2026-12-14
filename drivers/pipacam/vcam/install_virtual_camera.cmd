@echo off
rem pipa (Claude 14 Dec): adds the "pipa front camera" virtual camera for all apps (Camera, Teams, browsers).
rem Needs pipavcam.dll in System32 (the PC cycle puts it there). Asks for administrator rights.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -FilePath %~f0 -Verb RunAs" & exit /b)
cd /d "%~dp0"
pipavcam_setup.exe
