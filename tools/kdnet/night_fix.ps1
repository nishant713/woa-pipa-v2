# Claude 24 Dec: tablet in UEFI Mass Storage. Undo the bad rollback in the OFFLINE registry (current display
# driver back on, Basic Display back on), turn kernel debugging on, then run the debugger watcher.
$ErrorActionPreference = 'Continue'
$d = $PSScriptRoot; $logs = Join-Path $d 'logs'; New-Item -ItemType Directory -Force $logs | Out-Null
$ts = Get-Date -f 'yyyyMMdd_HHmmss'
Start-Transcript (Join-Path $logs "night_fix_$ts.log") | Out-Null
function Fail($t) { Write-Host "ERROR: $t" -ForegroundColor Red; Stop-Transcript | Out-Null; Read-Host 'Enter'; exit 1 }
$disk = Get-Disk | ? { $_.Size -eq 253461790720 -and $_.BusType -eq 'USB' }
if (-not $disk) { Fail 'tablet disk not found (Mass Storage active?)' }
$letters = Get-Partition -DiskNumber $disk.Number | ? DriveLetter | % DriveLetter
$W = $letters | ? { Test-Path "${_}:\elish\a650\revert.ps1" } | Select-Object -First 1
if (-not $W) { Fail 'tablet Windows drive not found' }
$hive = "${W}:\Windows\System32\config\SYSTEM"
Copy-Item $hive (Join-Path $logs "SYSTEM_backup_$ts") -Force
if (-not $?) { Fail 'hive backup failed' }
reg load HKLM\PIPA_SYS $hive; if ($LASTEXITCODE) { Fail 'reg load failed' }
try {
  $cur = (Get-ItemProperty 'Registry::HKLM\PIPA_SYS\Select').Current
  $cs = 'HKLM\PIPA_SYS\ControlSet{0:D3}' -f $cur
  Write-Host "control set $cs"
  foreach ($s in 'BasicDisplay','pipagpu','elishrgpu','Adreno650') { Write-Host "--- $s"; reg query "$cs\Services\$s" /v Start }
  reg add "$cs\Services\BasicDisplay" /v Start /t REG_DWORD /d 4 /f   # as it was before the driver swap
  reg add "$cs\Services\pipagpu" /v Start /t REG_DWORD /d 2 /f
  foreach ($inst in (@('Enum\ROOT\DISPLAY\0000') + @(Get-ChildItem "Registry::$cs\Enum\ACPI" -ea 0 | ? { $_.PSChildName -like 'VEN_QCOM&DEV_253A*' } | % { $n = $_.PSChildName; Get-ChildItem $_.PSPath | % { "Enum\ACPI\$n\$($_.PSChildName)" } }))) {
    $p = Get-ItemProperty "Registry::$cs\$inst" -ea 0
    if (-not $p) { Write-Host "missing $inst"; continue }
    $f = [int]$p.ConfigFlags
    Write-Host "$inst ConfigFlags=$f Service=$($p.Service)"
    $new = if ($inst -like '*ROOT*') { $f -band (-bnot 1) } else { $f -bor 1 }
    reg add "$cs\$inst" /v ConfigFlags /t REG_DWORD /d $new /f
  }
} finally {
  [gc]::Collect(); [gc]::WaitForPendingFinalizers(); Start-Sleep 2
  reg unload HKLM\PIPA_SYS
  if ($LASTEXITCODE) { Write-Host 'WARNING: hive unload failed - tell Claude' -ForegroundColor Red }
}
# kernel debugging on (same settings as phase9_kdnet.ps1)
$S = $null
foreach ($part in Get-Partition -DiskNumber $disk.Number | ? Size -eq 1073741824) {
  if ($part.DriveLetter -and [int][char]$part.DriveLetter) { $S = $part.DriveLetter } else {
    $used = (Get-PSDrive -PSProvider FileSystem).Name; $S = @('T','R','Q','P') | ? { $used -notcontains $_ } | Select-Object -First 1
    "select disk $($disk.Number)`r`nselect partition $($part.PartitionNumber)`r`nassign letter=$S`r`nexit" | Set-Content -Encoding ASCII "$env:TEMP\pipa_dpn.txt"; diskpart /s "$env:TEMP\pipa_dpn.txt" | Out-Null; Start-Sleep 3 } }
$bcd = "${S}:\EFI\Microsoft\Boot\BCD"
if (Test-Path $bcd) {
  Copy-Item $bcd (Join-Path $logs "BCD_backup_$ts") -Force
  bcdedit /store $bcd /dbgsettings NET HOSTIP:169.254.255.255 PORT:50000 KEY:1.2.3.4 NODHCP
  bcdedit /store $bcd /set '{dbgsettings}' busparams 1
  bcdedit /store $bcd /debug '{default}' on
  bcdedit /store $bcd /enum '{default}'
} else { Write-Host "BCD not found at $bcd - debugging not enabled" -ForegroundColor Red }
Write-Host "`nFIXED. Now leave Mass Storage on the tablet and let it boot Windows." -ForegroundColor Green
Stop-Transcript | Out-Null
& (Join-Path $d 'kd_night.ps1')
