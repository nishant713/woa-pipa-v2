# Claude: touch test - stop the Qualcomm GPU/display driver (service QCDX) from loading, so Windows uses the
# Basic Display Adapter (UEFI framebuffer) instead. The touch controller is a TDDI chip (touch + display driver in
# one); its firmware resets (0xFD/0xFE watchdog pattern) at the moment qcdx starts the display, and cannot be
# reloaded afterwards. The GPU does not work anyway (zap stall), so nothing is lost.
# Tablet in UEFI Mass Storage. Offline SYSTEM hive; a backup copy is made first. Undo: -Undo (back to demand start, 3)
param([switch]$Undo)
$ErrorActionPreference = 'Stop'
trap { Write-Host $_ -ForegroundColor Red; Read-Host 'ERROR - press Enter to close'; exit 1 }
$root = $PSScriptRoot; $UFS_SIZE = 253461790720
$MOUNT = 'HKLM\PIPA_QCDX'
function Done($t, $c) { Write-Host $t -ForegroundColor $c; Read-Host 'Enter to close'; exit 0 }
cmd /c "reg unload $MOUNT >nul 2>&1"
Write-Host 'Put the tablet in UEFI Mass Storage (Vol Down at the Silicium screen). Waiting for the tablet disk...'
while (-not (Get-Disk -ErrorAction SilentlyContinue | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' })) { Start-Sleep 3; Update-HostStorageCache }
Start-Sleep 5; Update-HostStorageCache
$disk = Get-Disk | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' } | Select-Object -First 1
$p = Get-Partition -DiskNumber $disk.Number -PartitionNumber 35
$added = $false
if (-not $p.DriveLetter -or $p.DriveLetter -eq [char]0) { Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 35 -AssignDriveLetter; $added = $true; Start-Sleep 2; $p = Get-Partition -DiskNumber $disk.Number -PartitionNumber 35 }
$W = "$($p.DriveLetter):"
$hive = "$W\Windows\System32\config\SYSTEM"
if (-not (Test-Path $hive)) { Done "Windows SYSTEM hive not found at $hive" Red }
$bk = Join-Path $root ("logs\SYSTEM_before_qcdx_{0}" -f (Get-Date -Format 'yyyyMMdd_HHmm'))
Copy-Item $hive $bk -Force
Write-Host "SYSTEM hive backed up to $bk" -ForegroundColor Green
cmd /c "reg load $MOUNT `"$hive`" >nul 2>&1"
if ($LASTEXITCODE -ne 0) { Done 'could not load the SYSTEM hive' Red }
$msg = ''
try {
  $want = if ($Undo) { 3 } else { 4 }
  $sets = Get-ChildItem 'Registry::HKEY_LOCAL_MACHINE\PIPA_QCDX' | Where-Object { $_.PSChildName -like 'ControlSet*' }
  foreach ($cs in $sets) {
    $k = Join-Path $cs.PSPath 'Services\QCDX'
    if (-not (Test-Path $k)) { Write-Host "$($cs.PSChildName): no QCDX service" -ForegroundColor Yellow; continue }
    $old = (Get-ItemProperty -Path $k -Name Start).Start
    Set-ItemProperty -Path $k -Name Start -Value $want -Type DWord
    Write-Host ("{0}\Services\QCDX Start {1} -> {2}" -f $cs.PSChildName, $old, $want) -ForegroundColor Green
  }
  $msg = if ($Undo) { 'Qualcomm GPU driver re-enabled (Start=3).' } else { 'Qualcomm GPU driver disabled (Start=4). Windows will use the Basic Display Adapter.' }
} finally {
  Remove-Variable sets, cs, k -ErrorAction SilentlyContinue
  for ($i = 0; $i -lt 5; $i++) {
    [gc]::Collect(); [gc]::WaitForPendingFinalizers(); Start-Sleep 1
    cmd /c "reg unload $MOUNT >nul 2>&1"
    if ($LASTEXITCODE -eq 0) { break }
  }
  if ($LASTEXITCODE -eq 0) { Write-Host 'SYSTEM hive unloaded' -ForegroundColor Green } else { Write-Host 'WARNING: hive still loaded - close regedit and run: reg unload HKLM\PIPA_QCDX' -ForegroundColor Red }
  if ($added) { Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 35 -AccessPath "$W\" }
}
Done ("$msg Now boot Windows from the boot menu.") Green
