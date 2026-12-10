# Claude: pipa - switch the tablet between the elish GPU stack (normal) and the 8-Dec Qualcomm qcdx test setup.
# Tablet in UEFI Mass Storage.  Nothing is deleted: replaced files are kept next to the originals.
#   (no switch)  qcdx test: old boot-start pipagpu.sys helper (CX power + zap staging), QCDX on (Start=3),
#                elishrgpu off, Basic Display on, display test off.  Then boot the _HRV=0x0D10 image with WinDbg.
#   -Undo        back to the elish stack exactly as it was saved (pipagpu.sys + its registry values).
param([switch]$Undo)
$ErrorActionPreference = 'Stop'
trap { Write-Host $_ -ForegroundColor Red; Write-Host $_.ScriptStackTrace; cleanup; Read-Host 'ERROR - press Enter to close'; exit 1 }
$root = $PSScriptRoot; $claude = Split-Path $root -Parent; $UFS_SIZE = 253461790720
$MOUNT = 'HKLM\PIPA_QCDXT'
$stamp = Get-Date -Format 'yyyyMMdd_HHmm'
$script:disk = $null; $script:added = $false; $script:W = $null; $script:hiveLoaded = $false
function cleanup {
  if ($script:hiveLoaded) {
    for ($i = 0; $i -lt 5; $i++) {
      [gc]::Collect(); [gc]::WaitForPendingFinalizers(); Start-Sleep 1
      cmd /c "reg unload $MOUNT >nul 2>&1"
      if ($LASTEXITCODE -eq 0) { $script:hiveLoaded = $false; break }
    }
    if ($script:hiveLoaded) { Write-Host "WARNING: hive still loaded - close regedit and run: reg unload $MOUNT" -ForegroundColor Red }
  }
  if ($script:added -and $script:W) {
    Remove-PartitionAccessPath -DiskNumber $script:disk.Number -PartitionNumber 35 -AccessPath "$($script:W)\" -ErrorAction SilentlyContinue
    $script:added = $false
  }
}
function cleanup_hive_then_files {
  # unload the hive first (files are changed only after the registry is safely written back)
  for ($i = 0; $i -lt 5; $i++) {
    [gc]::Collect(); [gc]::WaitForPendingFinalizers(); Start-Sleep 1
    cmd /c "reg unload $MOUNT >nul 2>&1"
    if ($LASTEXITCODE -eq 0) { $script:hiveLoaded = $false; break }
  }
  if ($script:hiveLoaded) { throw "hive still loaded - close regedit and run: reg unload $MOUNT (do NOT boot the tablet before that)" }
}
function step($t) { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan }

cmd /c "reg unload $MOUNT >nul 2>&1"
step 'waiting for the tablet disk (UEFI Mass Storage: Vol Down at the Silicium screen)'
while (-not (Get-Disk -ErrorAction SilentlyContinue | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' })) { Start-Sleep 3; Update-HostStorageCache }
Start-Sleep 5; Update-HostStorageCache
$script:disk = Get-Disk | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' } | Select-Object -First 1
$p = Get-Partition -DiskNumber $script:disk.Number -PartitionNumber 35
if (-not $p.DriveLetter -or $p.DriveLetter -eq [char]0) {
  Add-PartitionAccessPath -DiskNumber $script:disk.Number -PartitionNumber 35 -AssignDriveLetter
  $script:added = $true; Start-Sleep 2
  $p = Get-Partition -DiskNumber $script:disk.Number -PartitionNumber 35
}
$W = "$($p.DriveLetter):"; $script:W = $W
$hive = "$W\Windows\System32\config\SYSTEM"
if (-not (Test-Path $hive)) { throw "Windows SYSTEM hive not found at $hive" }
$E = "$W\elish"; New-Item -ItemType Directory -Force $E | Out-Null
$drv = "$W\Windows\System32\drivers"
$saved = "$E\qcdxtest_saved.txt"          # elish-side pipagpu registry values, written when the test is armed
$logs = Join-Path $claude 'logs'
Copy-Item $hive (Join-Path $logs "SYSTEM_before_qcdxtest_$stamp") -Force
Write-Host "tablet Windows = $W, SYSTEM hive backed up to claude\logs\SYSTEM_before_qcdxtest_$stamp"

if (-not $Undo) {
  step '1. files'
  $old = Join-Path $claude '..\qpep\out8250\pipagpu\pipagpu.sys'
  if (-not (Test-Path $old)) { throw "old pipagpu helper not found: $old" }
  if (-not (Test-Path "$drv\pipagpu.sys.elish")) { Copy-Item "$drv\pipagpu.sys" "$drv\pipagpu.sys.elish" -Force; Write-Host 'elish pipagpu.sys kept as pipagpu.sys.elish' -ForegroundColor Green }
  Copy-Item $old "$drv\pipagpu.sys" -Force
  Write-Host ("old pipagpu helper installed ({0:N0} bytes)" -f (Get-Item "$drv\pipagpu.sys").Length) -ForegroundColor Green
  foreach ($zf in Get-ChildItem (Join-Path $claude 'vendor\firmware') -Filter 'a650_zap.*' -ErrorAction SilentlyContinue) {
    if (-not (Test-Path "$drv\$($zf.Name)")) { Copy-Item $zf.FullName "$drv\" -Force; Write-Host "zap firmware copied: $($zf.Name)" -ForegroundColor Green }
  }
  $zap = @(Get-ChildItem "$drv\a650_zap.*" -ErrorAction SilentlyContinue)
  Write-Host ("zap files in System32\drivers: {0}" -f (($zap | ForEach-Object Name) -join ', '))
  if ($zap.Count -eq 0) { Write-Host 'WARNING: no a650_zap.* in System32\drivers - the helper cannot stage the zap' -ForegroundColor Red }
  $qc = Get-ChildItem "$W\Windows\System32\DriverStore\FileRepository" -Directory -Filter 'qcdx8250.inf_arm64_*' | ForEach-Object { Join-Path $_.FullName 'qcdxkm8250.sys' } | Where-Object { Test-Path $_ }
  $ref = Join-Path $claude 'kona_bsp\Drivers\Graphics\DXKM\qcdxkm8250.sys'
  foreach ($f in $qc) {
    $h = (Get-FileHash -Algorithm MD5 $f).Hash; $hr = (Get-FileHash -Algorithm MD5 $ref).Hash
    Write-Host ("installed qcdx {0}: MD5 {1} ({2})" -f (Split-Path (Split-Path $f) -Leaf), $h, $(if ($h -eq $hr) { 'the latest patched build, as on 8 Dec' } else { 'DIFFERENT from kona_bsp\...\qcdxkm8250.sys' }))
  }
  foreach ($n in 'disp_try.flag', 'dwm_try.flag') { if (Test-Path "$E\$n") { Move-Item "$E\$n" "$E\$n.used_$stamp" -Force } }
}

step ("2. registry: " + $(if ($Undo) { 'back to the elish stack' } else { 'qcdx test setup' }))
cmd /c "reg load $MOUNT `"$hive`" >nul 2>&1"
if ($LASTEXITCODE -ne 0) { throw 'could not load the tablet SYSTEM hive' }
$script:hiveLoaded = $true
# All registry access goes through reg.exe child processes: PowerShell's registry provider keeps key
# handles open inside this process, and then the hive cannot be unloaded (seen 10 Dec 08:45).
function RegGet($key, $name) {
  $o = cmd /c "reg query `"$key`" /v $name 2>nul"
  foreach ($l in $o) { if ($l -match "^\s+$name\s+REG_\w+\s+(.*)$") { $v = $Matches[1].Trim(); if ($v -match '^0x[0-9a-fA-F]+$') { return [string][Convert]::ToInt64($v, 16) }; return $v } }
  return ''
}
function RegSet($key, $name, $type, $val) {
  cmd /c "reg add `"$key`" /v $name /t $type /d `"$val`" /f >nul 2>&1"
  if ($LASTEXITCODE -ne 0) { throw "reg add failed: $key $name" }
}
function RegDel($key, $name) { cmd /c "reg delete `"$key`" /v $name /f >nul 2>&1" | Out-Null }
$csets = @(cmd /c "reg query HKLM\PIPA_QCDXT 2>nul" | Where-Object { $_ -match '\\(ControlSet\d+)$' } | ForEach-Object { $Matches[1] })
foreach ($csn in $csets) {
  $svc = "HKLM\PIPA_QCDXT\$csn\Services"
  $pg = "$svc\pipagpu"; $qd = "$svc\QCDX"; $el = "$svc\elishrgpu"; $bd = "$svc\BasicDisplay"; $pk = "$svc\elishrgpu\Parameters"
  if ((RegGet $pg 'ImagePath') -eq '') { Write-Host "${csn}: no pipagpu service - skipped" -ForegroundColor Yellow; continue }
  if (-not $Undo) {
    if ($csn -eq 'ControlSet001' -and -not (Test-Path $saved)) {
      @("Start=$(RegGet $pg 'Start')", "Group=$(RegGet $pg 'Group')", "ImagePath=$(RegGet $pg 'ImagePath')", "ErrorControl=$(RegGet $pg 'ErrorControl')",
        "QCDX=$(RegGet $qd 'Start')", "elishrgpu=$(RegGet $el 'Start')", "BasicDisplay=$(RegGet $bd 'Start')") | Set-Content $saved
      Write-Host "elish values saved to C:\elish\qcdxtest_saved.txt: $((Get-Content $saved) -join '; ')"
    }
    RegSet $pg 'Type' 'REG_DWORD' 1
    RegSet $pg 'Start' 'REG_DWORD' 0
    RegSet $pg 'ErrorControl' 'REG_DWORD' 0
    RegSet $pg 'Group' 'REG_SZ' 'Base'
    RegSet $pg 'ImagePath' 'REG_EXPAND_SZ' 'System32\drivers\pipagpu.sys'
    if ((RegGet $qd 'ImagePath') -ne '') { RegSet $qd 'Start' 'REG_DWORD' 3 }
    if ((RegGet $el 'ImagePath') -ne '') { RegSet $el 'Start' 'REG_DWORD' 4 }
    if ((RegGet $bd 'ImagePath') -ne '') { RegSet $bd 'Start' 'REG_DWORD' 1 }
    RegSet $pk 'DisplayEnable' 'REG_DWORD' 0
    RegDel $pk 'UmdAllow'
    Write-Host ("{0}: pipagpu Start={1} (old helper, boot start), QCDX Start={2}, elishrgpu Start={3}, Basic Display Start={4}" -f $csn, (RegGet $pg 'Start'), (RegGet $qd 'Start'), (RegGet $el 'Start'), (RegGet $bd 'Start')) -ForegroundColor Green
  } else {
    $sv = @{}
    if (Test-Path $saved) { foreach ($ln in Get-Content $saved) { if ($ln -match '^([A-Za-z]+)=(.*)$') { $sv[$Matches[1]] = $Matches[2] } } }
    else { Write-Host 'no saved values - using the elish defaults (pipagpu Start=2, QCDX 4, elishrgpu 3)' -ForegroundColor Yellow
           $sv = @{ Start = '2'; Group = ''; ImagePath = 'System32\drivers\pipagpu.sys'; ErrorControl = '1'; QCDX = '4'; elishrgpu = '3'; BasicDisplay = '1' } }
    RegSet $pg 'Start' 'REG_DWORD' $sv.Start
    if ($sv.ErrorControl -ne '') { RegSet $pg 'ErrorControl' 'REG_DWORD' $sv.ErrorControl }
    if ($sv.Group) { RegSet $pg 'Group' 'REG_SZ' $sv.Group } else { RegDel $pg 'Group' }
    RegSet $pg 'ImagePath' 'REG_EXPAND_SZ' $sv.ImagePath
    if ((RegGet $qd 'ImagePath') -ne '') { RegSet $qd 'Start' 'REG_DWORD' $sv.QCDX }
    if ((RegGet $el 'ImagePath') -ne '') { RegSet $el 'Start' 'REG_DWORD' $sv.elishrgpu }
    if ((RegGet $bd 'ImagePath') -ne '') { RegSet $bd 'Start' 'REG_DWORD' 1 }
    Write-Host ("{0}: pipagpu Start={1}, QCDX={2}, elishrgpu={3}, Basic Display=1" -f $csn, (RegGet $pg 'Start'), (RegGet $qd 'Start'), (RegGet $el 'Start')) -ForegroundColor Green
  }
}
$script:hiveLoaded = $true
cleanup_hive_then_files

if ($Undo) {
  step '3. files'
  if (Test-Path "$drv\pipagpu.sys.elish") {
    Copy-Item "$drv\pipagpu.sys" "$drv\pipagpu.sys.qcdxhelper" -Force
    Copy-Item "$drv\pipagpu.sys.elish" "$drv\pipagpu.sys" -Force
    Write-Host 'elish pipagpu.sys restored (old helper kept as pipagpu.sys.qcdxhelper)' -ForegroundColor Green
  } else { Write-Host 'no pipagpu.sys.elish found - pipagpu.sys left as it is' -ForegroundColor Yellow }
  if (Test-Path $saved) { Move-Item $saved "$saved.used_$stamp" -Force }
}
cleanup
Write-Host ''
if ($Undo) {
  Write-Host 'Back on the elish stack.  Next: 39.PIPA_CYCLE.bat as usual (it arms the display test).' -ForegroundColor Green
} else {
  Write-Host 'qcdx test setup armed.' -ForegroundColor Green
  Write-Host 'Next: hold Power + Vol Down for fastboot.  This window then starts WinDbg and boots the _HRV=0x0D10 image.' -ForegroundColor Green
}
