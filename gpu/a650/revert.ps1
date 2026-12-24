# Restore the elish display driver. Run by task pipa_a650_revert at boot (waits 4 min for C:\elish\a650\ok.flag).
param([switch]$Now)
$r="C:\elish\a650"; $L="$r\revert.log"
function log($m){ "$(Get-Date -f s) $m" | Add-Content $L }
if(-not $Now){ $w=600; if(Test-Path "$r\wait.txt"){ $w=[int](Get-Content "$r\wait.txt") }; Start-Sleep $w }
if(Test-Path "$r\ok.flag"){ log "ok.flag present, keeping the new driver"; Unregister-ScheduledTask pipa_a650_revert -Confirm:$false; exit }
log "reverting"
Copy-Item C:\Users\Public\adreno740.log "$r\adreno740_failed.log" -Force -ea SilentlyContinue
Copy-Item C:\Users\Public\adreno_d3d11_umd.log "$r\umd_failed.log" -Force -ea SilentlyContinue
$s=Get-Content "$r\state.json" -Raw | ConvertFrom-Json
$p="HKLM:\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters"
Get-ItemProperty $p | Select-Object Armed,Confirmed,DbgStage,DbgInit,DbgFlush | Out-String | Add-Content $L
Set-ItemProperty $p Armed 0 -Type DWord; Set-ItemProperty $p Confirmed 0 -Type DWord
$id=(Get-PnpDevice -PresentOnly | ? InstanceId -like 'ACPI\VEN_QCOM&DEV_253A*').InstanceId
# never pnputil-disable the live device: with a hung GPU that call never returns (24 Dec 01:15). Flag it off instead.
if($id){ reg.exe add "HKLM\SYSTEM\CurrentControlSet\Enum\$id" /v ConfigFlags /t REG_DWORD /d 1 /f 2>&1 | Add-Content $L }
# pnputil refused to re-enable a root device disabled at boot (24 Dec): use devcon, and write ConfigFlags directly as well
C:\pipasns\devcon.exe enable "@ROOT\DISPLAY\0000" 2>&1 | Add-Content $L
reg.exe add "HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\0000" /v ConfigFlags /t REG_DWORD /d 0 /f 2>&1 | Add-Content $L
"elish ConfigFlags=$((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\0000').ConfigFlags)" | Add-Content $L
sc.exe config pipagpu start= auto | Add-Content $L
Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay Start $s.BasicDisplayStart
Unregister-ScheduledTask pipa_a650_revert -Confirm:$false
log "done, rebooting"
shutdown /r /t 10 /c "pipa: going back to the old display driver"
