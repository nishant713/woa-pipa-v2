@echo off
rem pipa (20 Dec): switch the CPU governor live. Run as administrator.  dvfs_mode 0 = governor, 1 = all max (old), 2 = hands off
if "%1"=="" (echo usage: dvfs_mode 0^|1^|2 & goto :eof)
reg add HKLM\SYSTEM\CurrentControlSet\Services\pipadvfs\Parameters /v Mode /t REG_DWORD /d %1 /f
echo Mode %1 takes effect within 2 seconds.
