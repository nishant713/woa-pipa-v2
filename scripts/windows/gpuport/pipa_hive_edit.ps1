# Claude: offline registry edits for pipa_cycle.ps1, run in its own process so that every registry
# handle is closed when it exits (otherwise 'reg unload' of the tablet hive can fail).
param([string]$Mode, [string]$next, [string]$E, [string]$sum, [string]$stamp)
$ErrorActionPreference = 'Stop'
$sets = Get-ChildItem 'Registry::HKEY_LOCAL_MACHINE\PIPA_GPUPORT' | Where-Object { $_.PSChildName -like 'ControlSet*' }
foreach ($cs in $sets) {
  $pk = Join-Path $cs.PSPath 'Services\elishrgpu\Parameters'
  $bs = Join-Path $cs.PSPath 'Services\BasicDisplay'
  if (-not (Test-Path $pk)) { Write-Host "$($cs.PSChildName): no elishrgpu service - skipped" -ForegroundColor Yellow; continue }
  if ($Mode -eq 'off') {
    Set-ItemProperty -Path $pk -Name DisplayEnable -Value 0 -Type DWord
    Remove-ItemProperty -Path $pk -Name UmdAllow -ErrorAction SilentlyContinue
    if (Test-Path $bs) { Set-ItemProperty -Path $bs -Name Start -Value 1 -Type DWord }
  } else {
    Set-ItemProperty -Path $pk -Name DisplayEnable -Value 1 -Type DWord
    Set-ItemProperty -Path $pk -Name UmdAllow -Value 'dwm.exe;dxgiadaptercache.exe' -Type String
    if (Test-Path $bs) { Set-ItemProperty -Path $bs -Name Start -Value 4 -Type DWord }
  }
  $bd = Join-Path $cs.PSPath 'Enum\ROOT\BASICDISPLAY\0000'
  if (Test-Path $bd) {   # never leave the device itself disabled (the service switch is enough)
    $cf = (Get-ItemProperty -Path $bd -Name ConfigFlags -ErrorAction SilentlyContinue).ConfigFlags
    if ($cf -and ($cf -band 1)) { Set-ItemProperty -Path $bd -Name ConfigFlags -Value ($cf -band (-bnot 1)) -Type DWord }
  }
  Write-Host "$($cs.PSChildName): done" -ForegroundColor Green
}
# system environment variables for the tablet (DWM inherits them): gpuport\next\env.txt, one NAME=VALUE
# per line; NAME= (empty) removes the variable.  The file is moved into installed_<time> afterwards.
$envf = Join-Path $next 'env.txt'
if (Test-Path $envf) {
  foreach ($cs in $sets) {
    # both places: system environment (test programs) and elishrgpu\Parameters (what DWM's driver reads)
    $keys = @((Join-Path $cs.PSPath 'Control\Session Manager\Environment'), (Join-Path $cs.PSPath 'Services\elishrgpu\Parameters'))
    foreach ($ek in $keys) {
      if (-not (Test-Path $ek)) { continue }
      foreach ($ln in Get-Content $envf) {
        if ($ln -notmatch '^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=(.*)$') { continue }
        $nm = $Matches[1]; $val = $Matches[2].Trim()
        if ($nm -like 'PIPAGPU_*') { continue }   # handled below (pipagpu\Parameters, DWORD)
        if ($val -eq '') { Remove-ItemProperty -Path $ek -Name $nm -ErrorAction SilentlyContinue }
        else { Set-ItemProperty -Path $ek -Name $nm -Value $val -Type String }
      }
    }
  }
  # PIPAGPU_<Name>=<number>: Services\pipagpu\Parameters\<Name> as a DWORD (e.g. PIPAGPU_DelaySeconds,
  # PIPAGPU_GpuLevel); empty value removes it (pipagpu's default)
  foreach ($cs in $sets) {
    $pk2 = Join-Path $cs.PSPath 'Services\pipagpu\Parameters'
    foreach ($ln in Get-Content $envf) {
      if ($ln -notmatch '^\s*PIPAGPU_([A-Za-z0-9_]+)\s*=(.*)$') { continue }
      $nm = $Matches[1]; $val = $Matches[2].Trim()
      if (-not (Test-Path $pk2)) { New-Item -Path $pk2 -Force | Out-Null }
      if ($val -eq '') { Remove-ItemProperty -Path $pk2 -Name $nm -ErrorAction SilentlyContinue }
      else { Set-ItemProperty -Path $pk2 -Name $nm -Value ([int]$val) -Type DWord }
      Write-Host "$($cs.PSChildName): pipagpu $nm = $val" -ForegroundColor Green
    }
  }
  # C:\elish\options.txt: what the driver reads first (registry edits made offline can be undone by the
  # hive log replay when Windows boots after a forced power-off; a plain file cannot)
  $optf = "$E\options.txt"
  $opts = [ordered]@{}
  if (Test-Path $optf) {
    foreach ($ln in Get-Content $optf) { if ($ln -match '^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=(.*)$') { $opts[$Matches[1]] = $Matches[2].Trim() } }
  }
  foreach ($ln in Get-Content $envf) {
    if ($ln -notmatch '^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=(.*)$') { continue }
    $nm = $Matches[1]; $val = $Matches[2].Trim()
    if ($val -eq '') { $opts.Remove($nm) } else { $opts[$nm] = $val }
  }
  $optLines = @($opts.Keys | ForEach-Object { "$_=$($opts[$_])" })
  Set-Content -Path $optf -Value $optLines -Encoding ASCII
  Write-Host ("tablet options.txt: " + $(if ($optLines.Count) { $optLines -join '; ' } else { '(empty)' })) -ForegroundColor Green
  foreach ($ln in Get-Content $envf) { if ($ln.Trim()) { Write-Host "tablet environment: $ln" -ForegroundColor Green } }
  "environment $stamp : $((Get-Content $envf) -join '; ')" | Add-Content $sum
  $donee = Join-Path $next "installed_$stamp"
  New-Item -ItemType Directory -Force $donee | Out-Null
  Move-Item $envf $donee -Force
}
Remove-Variable sets, cs, pk, bs, bd -ErrorAction SilentlyContinue
