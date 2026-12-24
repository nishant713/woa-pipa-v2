# Switch to the umi-port driver for ONE boot, with automatic revert. Does not reboot.
$r="C:\elish\a650"; $ErrorActionPreference='Stop'
if(-not (Test-Path "$r\pkg\Adreno650.cat")){ throw "catalog missing" }
if((Get-AuthenticodeSignature "$r\pkg\Adreno650.cat").Status -ne 'Valid'){ throw "catalog signature not valid" }
Remove-Item "$r\ok.flag" -ea SilentlyContinue
$bd="HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay"
if(-not (Test-Path "$r\state.json")){ @{BasicDisplayStart=(Get-ItemProperty $bd).Start} | ConvertTo-Json | Set-Content "$r\state.json" }
# revert task first, so every later step is covered
$a=New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File $r\revert.ps1"
$t=New-ScheduledTaskTrigger -AtStartup
$set=New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask pipa_a650_revert -Action $a -Trigger $t -Settings $set -User SYSTEM -RunLevel Highest -Force | Out-Null
# bind the driver while it is not armed: it refuses to start
$p="HKLM:\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters"
New-Item $p -Force | Out-Null
Set-ItemProperty $p Armed 0 -Type DWord; Set-ItemProperty $p Confirmed 0 -Type DWord
foreach($n in "DbgStage","DbgInit","DbgFlush"){ Set-ItemProperty $p $n -1 -Type DWord }
$ErrorActionPreference='Continue'
C:\pipasns\devcon.exe update "$r\pkg\Adreno650.inf" "ACPI\VEN_QCOM&DEV_253A" 2>&1
$d=Get-PnpDevice -PresentOnly | ? InstanceId -like 'ACPI\VEN_QCOM&DEV_253A*'
$svc=($d | Get-PnpDeviceProperty DEVPKEY_Device_Service).Data
"device now: $($d.FriendlyName) service=$svc"
if($svc -ne 'Adreno650'){ Unregister-ScheduledTask pipa_a650_revert -Confirm:$false; "NOT bound, nothing else changed"; exit 1 }
C:\pipasns\devcon.exe enable "@$($d.InstanceId)" 2>&1
Set-ItemProperty $bd Start 1
pnputil /enable-device "ROOT\BASICDISPLAY\0000"
sc.exe config pipagpu start= disabled
pnputil /disable-device "ROOT\DISPLAY\0000"
Set-ItemProperty $p Armed 1 -Type DWord
"armed: $((Get-ItemProperty $p).Armed). Reboot to test."
