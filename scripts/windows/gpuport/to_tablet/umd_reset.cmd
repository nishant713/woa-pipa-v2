@echo off
rem pipa boot guard (SYSTEM task pipa_umd_reset, every start).  Test boots are armed with flag files:
rem   C:\elish\dwm_try.flag   keep UmdAllow for this boot
rem   C:\elish\disp_try.flag  keep DisplayEnable=1 (+ Basic Display disabled) for this boot
rem A boot without the flag undoes that test.  The display undo needs one more reboot (DisplayEnable is
rem read at driver load), so the guard reboots once by itself after undoing it.
set L=C:\elish\umd_reset.log
rem pipa 11 Dec: C:\elish\display_permanent.flag = the GPU display stays on at every boot (nothing undone)
if exist C:\elish\display_permanent.flag (
  echo %date% %time% permanent GPU display, nothing undone >> %L%
  exit /b 0
)
if exist C:\elish\dwm_try.flag (
  del /f /q C:\elish\dwm_try.flag
  echo %date% %time% armed boot, UmdAllow kept >> %L%
) else (
  reg delete HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters /v UmdAllow /f >nul 2>&1 && echo %date% %time% UmdAllow removed >> %L%
)
if exist C:\elish\disp_try.flag (
  del /f /q C:\elish\disp_try.flag
  echo %date% %time% armed display boot, DisplayEnable kept >> %L%
  exit /b 0
)
reg query HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters /v DisplayEnable 2>nul | find "0x1" >nul
if errorlevel 1 exit /b 0
reg add HKLM\SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters /v DisplayEnable /t REG_DWORD /d 0 /f >nul 2>&1
reg add HKLM\SYSTEM\CurrentControlSet\Services\BasicDisplay /v Start /t REG_DWORD /d 1 /f >> %L% 2>&1
pnputil /enable-device "ROOT\BASICDISPLAY\0000" >> %L% 2>&1
echo %date% %time% display test undone (DisplayEnable 0, Basic Display enabled), rebooting >> %L%
shutdown /r /t 10 /c "pipa: display test undone, restarting"
