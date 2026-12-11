# Claude: pipa GPU port - one Mass Storage step per test (tablet in UEFI Mass Storage).
#   1. fetches everything from the last run   -> claude\logs\run_<time>\ (+ summary.txt)
#   2. moves the tablet-side logs/dumps aside -> C:\elish\old\<time>\ (next run starts clean; nothing deleted)
#   3. installs new builds from gpuport\next\ -> System32 (old files renamed .pipa-old-<time>)
#   4. arms ONE display test boot (DisplayEnable=1, UmdAllow, Basic Display service off, boot-guard flags)
# Then just boot Windows.  Mode "off" (menu O) undoes the display test instead of arming it.
param([string]$Mode = '')
$ErrorActionPreference = 'Stop'
trap { Write-Host $_ -ForegroundColor Red; Write-Host $_.ScriptStackTrace; cleanup; Read-Host 'ERROR - press Enter to close'; exit 1 }
$root = $PSScriptRoot; $claude = Split-Path $root -Parent; $UFS_SIZE = 253461790720
$MOUNT = 'HKLM\PIPA_GPUPORT'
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
function step($t) { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan }
function Move-Aside($path, $destDir) {
  if (-not (Test-Path $path)) { return }
  New-Item -ItemType Directory -Force $destDir | Out-Null
  Move-Item $path $destDir -Force
}

if ($Mode -eq '') {
  Write-Host 'pipa test cycle.  Enter = fetch logs + install gpuport\next + GPU display ON permanently'
  Write-Host '                  T     = same, but the GPU display only for ONE boot (the boot guard undoes it after)'
  Write-Host '                  O     = fetch logs + install + GPU display OFF (Basic Display)'
  $a = Read-Host 'Choice'
  $Mode = if ($a -match '^[oO]') { 'off' } elseif ($a -match '^[tT]') { 'test' } else { 'on' }
}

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
Write-Host "tablet Windows = $W"
$E = "$W\elish"
New-Item -ItemType Directory -Force $E | Out-Null

# ---------------------------------------------------------------- 1. fetch
step "1. fetching the last run -> claude\logs\run_$stamp"
$dst = Join-Path $claude "logs\run_$stamp"
New-Item -ItemType Directory -Force $dst | Out-Null
$got = @()
foreach ($f in Get-ChildItem "$E\*.log", "$E\shaders_*.txt", "$W\Users\Public\elish-*.bmp", "$W\Users\Public\elish-*.txt" -ErrorAction SilentlyContinue) {
  Copy-Item $f.FullName $dst -Force; $got += $f.Name
}
foreach ($n in 'elish-gpu-kmd.log', 'elish-gpu-kmd-b.log') { if (Test-Path "$W\Windows\$n") { Copy-Item "$W\Windows\$n" $dst -Force; $got += $n } }
Write-Host ("copied {0} files" -f $got.Count)
# application crashes (offline event log)
$evtx = "$W\Windows\System32\winevt\Logs\Application.evtx"
$crash = Join-Path $dst 'crashes.txt'
if (Test-Path $evtx) {
  Copy-Item $evtx (Join-Path $dst 'Application.evtx') -Force
  try {
    $ev = Get-WinEvent -Path (Join-Path $dst 'Application.evtx') -FilterXPath "*[System[(EventID=1000)]]" -MaxEvents 40 -ErrorAction Stop
    $ev | Select-Object -First 15 | ForEach-Object { "{0}  {1}" -f $_.TimeCreated, (($_.Message -split "`n" | Select-Object -First 5) -join ' | ') } | Set-Content $crash
  } catch { "no application crash events ($($_.Exception.Message))" | Set-Content $crash }
}
# system log: driver start failures, Wi-Fi / PCI / display events of the last boots
$sevtx = "$W\Windows\System32\winevt\Logs\System.evtx"
if (Test-Path $sevtx) {
  Copy-Item $sevtx (Join-Path $dst 'System.evtx') -Force
  try {
    $sev = Get-WinEvent -Path (Join-Path $dst 'System.evtx') -MaxEvents 3000 -ErrorAction Stop |
      Where-Object { $_.Level -le 3 -or $_.ProviderName -match 'qcwlan|Netwtw|WLAN|pci|Kernel-PnP|Display|dxgkrnl|elish' }
    $sev | Select-Object -First 200 | ForEach-Object { "{0}  [{1} {2}] {3}" -f $_.TimeCreated, $_.ProviderName, $_.Id, (($_.Message -split "`n" | Select-Object -First 3) -join ' | ') } |
      Set-Content (Join-Path $dst 'system_events.txt')
  } catch { "system log not readable ($($_.Exception.Message))" | Set-Content (Join-Path $dst 'system_events.txt') }
}
# summary of the important lines
$sum = Join-Path $dst 'summary.txt'
$ug = Join-Path $dst 'umdgate.log'
$lines = @("run fetched $stamp", "")
if (Test-Path $ug) {
  $pat = 'fbblit|pacing|fb: last|per frame:|gdi: last|not translated|not supported|undeclared|EXCEPTION 0xc|watchdog|gpu probe OK|f32tof16'
  $lines += '---- umdgate.log (selected, last 60)'
  $lines += (Select-String -Path $ug -Pattern $pat | Select-Object -Last 60 | ForEach-Object { $_.Line })
}
if (Test-Path $crash) { $lines += ''; $lines += '---- application crashes (newest first)'; $lines += (Get-Content $crash) }
$rl = Join-Path $dst 'umd_reset.log'
if (Test-Path $rl) { $lines += ''; $lines += '---- boot guard (last 8)'; $lines += (Get-Content $rl | Select-Object -Last 8) }
$lines | Set-Content $sum
Write-Host "summary -> $sum" -ForegroundColor Green

# ---------------------------------------------------------------- 2. move tablet logs aside
step "2. moving the tablet's logs and dumps to C:\elish\old\$stamp"
$old = "$E\old\$stamp"
New-Item -ItemType Directory -Force $old | Out-Null
foreach ($f in Get-ChildItem "$E\umdgate.log", "$E\shaders_*.txt", "$E\display_on.log", "$E\*.flag.used_*" -ErrorAction SilentlyContinue) { Move-Aside $f.FullName $old }
foreach ($f in Get-ChildItem "$W\Users\Public\elish-*.bmp", "$W\Users\Public\elish-*.txt" -ErrorAction SilentlyContinue) { Move-Aside $f.FullName "$old\public" }
foreach ($n in 'elish-gpu-kmd.log', 'elish-gpu-kmd-b.log') { if (Test-Path "$W\Windows\$n") { Copy-Item "$W\Windows\$n" "$old\" -Force -ErrorAction SilentlyContinue } }

# ---------------------------------------------------------------- 3. install new builds
step '3. installing new builds from gpuport\next'
$next = Join-Path $root 'next'
New-Item -ItemType Directory -Force $next | Out-Null
$installed = @()
$targets = @{ 'elishumd.dll' = "$W\Windows\System32\elishumd.dll"; 'libvulkan_freedreno.dll' = "$W\Windows\System32\libvulkan_freedreno.dll"; 'elishrgpu.sys' = "$W\Windows\System32\drivers\elishrgpu.sys"; 'pipagpu.sys' = "$W\Windows\System32\drivers\pipagpu.sys" }
# a new KMD is test-signed with the pipa cert here (the tablet trusts it, testsigning is on)
$kmdNew = Join-Path $next 'elishrgpu.sys'
foreach ($sysNew in @(Get-ChildItem (Join-Path $next '*.sys') -ErrorAction SilentlyContinue)) {
  $pfx = Join-Path $claude '..\qpep\pipa_test_cert.pfx'
  $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe | Where-Object FullName -match '\\x64\\' | Select-Object -Last 1
  & $signtool.FullName sign /fd sha256 /f $pfx /p pipa $sysNew.FullName | Out-Null
  if ($LASTEXITCODE) { throw "signing next\$($sysNew.Name) failed" }
  Write-Host "signed next\$($sysNew.Name)" -ForegroundColor Green
}
if ($false) {
  $pfx = Join-Path $claude '..\qpep\pipa_test_cert.pfx'
  $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe | Where-Object FullName -match '\\x64\\' | Select-Object -Last 1
  & $signtool.FullName sign /fd sha256 /f $pfx /p pipa $kmdNew | Out-Null
  if ($LASTEXITCODE) { throw 'signing next\elishrgpu.sys failed' }
  Write-Host 'signed next\elishrgpu.sys' -ForegroundColor Green
}
# the KMD runs from the DriverStore (INF DIRID 13): find its real path from the service ImagePath
if (Test-Path $kmdNew) {
  cmd /c "reg load HKLM\PIPA_IMGQ `"$hive`" >nul 2>&1"
  $q = cmd /c "reg query HKLM\PIPA_IMGQ\ControlSet001\Services\elishrgpu /v ImagePath 2>&1"
  cmd /c "reg unload HKLM\PIPA_IMGQ >nul 2>&1"
  $ip = ($q | Select-String 'ImagePath\s+REG_\w+\s+(.+)$').Matches | Select-Object -First 1
  if ($ip) {
    $rel = $ip.Groups[1].Value.Trim() -replace '^(?i)\\SystemRoot\\', ''
    $storePath = Join-Path "$W\Windows" $rel
    Write-Host "KMD ImagePath -> $storePath"
    if ($storePath -ne $targets['elishrgpu.sys']) {
      # DriverStore folders only let SYSTEM/TrustedInstaller rename files: back the old driver up
      # to C:\elish\old (tablet) and overwrite it in place after taking ownership of the file
      if (Test-Path $storePath) {
        $bkd = "$W\elish\old\kmd_$stamp"
        New-Item -ItemType Directory -Force $bkd | Out-Null
        Copy-Item $storePath (Join-Path $bkd 'elishrgpu.sys') -Force
        Write-Host "old DriverStore driver backed up -> C:\elish\old\kmd_$stamp\elishrgpu.sys"
        cmd /c "takeown /f `"$storePath`" /a >nul 2>&1"
        cmd /c "icacls `"$storePath`" /grant *S-1-5-32-544:F >nul 2>&1"
      }
      Copy-Item $kmdNew $storePath -Force
      Write-Host ("installed elishrgpu.sys into the DriverStore ({0:N0} bytes)" -f (Get-Item $storePath).Length) -ForegroundColor Green
    }
  } else { Write-Host "WARNING: could not read the elishrgpu ImagePath - KMD only copied to System32\drivers" -ForegroundColor Red }
}
foreach ($name in $targets.Keys) {
  $src = Join-Path $next $name
  if (-not (Test-Path $src)) { continue }
  $t = $targets[$name]
  if (Test-Path $t) {
    try { Rename-Item $t "$name.pipa-old-$stamp" -ErrorAction Stop }
    catch {
      cmd /c "takeown /f `"$t`" /a >nul 2>&1"; cmd /c "icacls `"$t`" /grant *S-1-5-32-544:F >nul 2>&1"
      Rename-Item $t "$name.pipa-old-$stamp"
    }
  }
  Copy-Item $src $t -Force
  $installed += $name
  Write-Host ("installed {0} ({1:N0} bytes)" -f $name, (Get-Item $t).Length) -ForegroundColor Green
}
if ($installed.Count -eq 0) { Write-Host 'nothing new in gpuport\next - tablet files unchanged' }
else {
  $done = Join-Path $next "installed_$stamp"
  New-Item -ItemType Directory -Force $done | Out-Null
  foreach ($n in $installed) { Move-Item (Join-Path $next $n) $done -Force }
  "installed $stamp : $($installed -join ', ')" | Add-Content (Join-Path $dst 'summary.txt')
}
# boot guard script always current
$guard = Join-Path $root 'to_tablet\umd_reset.cmd'
if (Test-Path $guard) { Copy-Item $guard "$E\umd_reset.cmd" -Force }
if (-not (Test-Path "$W\Windows\System32\Tasks\pipa_umd_reset")) {
  Write-Host 'WARNING: the boot guard task pipa_umd_reset is missing on the tablet (run display_on.cmd once on the tablet to create it)' -ForegroundColor Red
}

# ---------------------------------------------------------------- 4. registry: arm or undo
step ("4. GPU display " + $(if ($Mode -eq 'off') { 'OFF' } elseif ($Mode -eq 'test') { 'ARMED for one boot' } else { 'ON (permanent)' }))
Copy-Item $hive (Join-Path $dst 'SYSTEM_before') -Force
cmd /c "reg load $MOUNT `"$hive`" >nul 2>&1"
if ($LASTEXITCODE -ne 0) { throw 'could not load the tablet SYSTEM hive' }
$script:hiveLoaded = $true
$hargs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'pipa_hive_edit.ps1'), '-next', $next, '-E', $E, '-sum', $sum, '-stamp', $stamp)
if ($Mode) { $hargs += @('-Mode', $Mode) }
& powershell.exe @hargs
if ($LASTEXITCODE) { throw 'offline registry edit failed (pipa_hive_edit.ps1)' }

# boot-guard flags: armed = the guard keeps the test for exactly one boot
# 11 Dec: mode 'on' (default, also 42) = permanent (display_permanent.flag: the guard undoes nothing);
# 'test' = one boot; 'off' removes both
if ($Mode -eq 'off') {
  foreach ($n in 'disp_try.flag', 'dwm_try.flag', 'display_permanent.flag') { if (Test-Path "$E\$n") { Move-Item "$E\$n" "$E\$n.used_$stamp" -Force } }
} else {
  'armed' | Set-Content "$E\dwm_try.flag"
  'armed' | Set-Content "$E\disp_try.flag"
  if ($Mode -eq 'test') {
    if (Test-Path "$E\display_permanent.flag") { Move-Item "$E\display_permanent.flag" "$E\display_permanent.flag.used_$stamp" -Force }
  } else {
    'permanent' | Set-Content "$E\display_permanent.flag"
  }
}

cleanup
Write-Host ''
Write-Host '---------------------------------------------------------------' -ForegroundColor Green
Get-Content $sum | Select-Object -Last 25
Write-Host '---------------------------------------------------------------' -ForegroundColor Green
if ($Mode -eq 'off') { Write-Host 'Done. Display test OFF - boot Windows normally.' -ForegroundColor Green }
elseif ($Mode -eq 'test') { Write-Host 'Done. Boot Windows: this boot runs the display test (the next boot after it reverts by itself).' -ForegroundColor Green }
else { Write-Host 'Done. GPU display is ON permanently (39 + O turns it off).' -ForegroundColor Green }
Write-Host "Logs of the last run: $dst"
if ($env:PIPA_NOPAUSE -ne '1') { Read-Host 'Enter to close' }
