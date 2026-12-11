# Claude: QUICK cycle - rebuild our drivers and let WinDbg push the new .sys files at load time (.kdfiles).
# No Mass Storage, no phase10. Only for drivers that are ALREADY installed (same INF). New drivers / INF changes
# still need the full 1.RUN_QPEP_CYCLE.bat. KD replaces the file on the tablet's disk, so it sticks after boot.
param([switch]$BootOnly, [string]$Image = 'Mu-pipa-pcie-release-v2.img')
$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot; $qpep = Join-Path $root '..\qpep'
$fb = 'C:\platform-tools\fastboot.exe'; $img = Join-Path $root $Image; Write-Host "UEFI image: $Image"
$env:PIPA_NOPAUSE = '1'
New-Item -ItemType Directory -Force (Join-Path $root 'logs') | Out-Null
Start-Transcript -Path (Join-Path $root ("logs\kd_quick_{0}.log" -f (Get-Date -Format 'yyyyMMdd_HHmm'))) -Force | Out-Null
function Step($t) { Write-Host "`n==== $t ====" -ForegroundColor Cyan }
function Stop-Cycle($t) { Write-Host "STOPPED: $t" -ForegroundColor Red; Stop-Transcript | Out-Null; Read-Host 'Enter to close'; exit 1 }
$drivers = @('ktz8866','nt36532spi','pipapwr','pipabatt')

if (-not $BootOnly) {
Step '1/3 Build latest pushed code'
try { $c = Invoke-RestMethod -Headers @{ 'User-Agent' = 'pipa' } https://api.github.com/repos/nishant713/woa-pipa-v2/commits/main
      Write-Host ("Latest pushed commit: {0}  {1}" -f $c.sha.Substring(0,7), ($c.commit.message -split "`n")[0]) } catch {}
$t0 = Get-Date
powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $qpep 'qpep8250_build.ps1')
$blog = Join-Path $qpep 'logs\qpep8250_build.log'
if ((Test-Path (Join-Path $qpep 'BUILD_FAILED')) -or ((Test-Path $blog) -and (Select-String -Path $blog -Pattern '^ERROR:' -Quiet))) { Stop-Cycle 'build failed - send qpep\logs\qpep8250_build.log' }

Step '2/3 Write the .kdfiles map'
$paths = @{}
$kdp = Join-Path $root 'kdfiles_paths.txt'
if (Test-Path $kdp) { Get-Content $kdp | % { $n, $f = $_ -split '\|', 2; $paths[$n] = $f } } else { Write-Host 'kdfiles_paths.txt missing (written by phase10) - using file-name-only entries' -ForegroundColor Yellow }
$map = @()
foreach ($dn in $drivers) {
  $new = (Resolve-Path (Join-Path $qpep "out8250\$dn\$dn.sys") -ErrorAction SilentlyContinue).Path
  if (-not $new -or (Get-Item $new).LastWriteTime -lt $t0) { Write-Host "skip $dn (not rebuilt)"; continue }
  $olds = @()
  if ($paths[$dn]) { $olds += "\SystemRoot\System32\DriverStore\FileRepository\$($paths[$dn])\$dn.sys"; }
  if (-not $paths[$dn]) { $olds += "\SystemRoot\System32\drivers\$dn.sys" }   # .kdfiles rejects bare file names
  foreach ($o in $olds) { $map += 'map'; $map += $o; $map += $new }   # every pair needs its own 'map' line
  Write-Host "map $dn -> $new"
}
$mapf = Join-Path $root 'kdfiles_map.txt'
$map | Set-Content -Encoding ASCII $mapf
Get-Content $mapf | Write-Host
$initf = Join-Path $root 'kdfiles_init.txt'
$extra = Join-Path $root 'kd_extra.txt'   # optional extra WinDbg commands for this boot (one per line)
$lines = @(".kdfiles $mapf", '.kdfiles'); if (Test-Path $extra) { $lines += Get-Content $extra; Write-Host 'kd_extra.txt added' -ForegroundColor Yellow }
($lines + 'g') | Set-Content -Encoding ASCII $initf

} else {
  $mapf = Join-Path $root 'kdfiles_map.txt'; $initf = Join-Path $root 'kdfiles_init.txt'
  $extra = Join-Path $root 'kd_extra.txt'; $lines = @(".kdfiles $mapf", '.kdfiles'); if (Test-Path $extra) { $lines += Get-Content $extra }
  ($lines + 'g') | Set-Content -Encoding ASCII $initf
  Write-Host 'BOOT ONLY: reusing the last build and kdfiles map' -ForegroundColor Yellow
}
Step '3/3 Tablet to fastboot (hold Power + Vol Down), then WinDbg + fastboot boot'
while (-not ((& $fb devices 2>&1) -match 'fastboot')) { Start-Sleep 2 }
Write-Host 'fastboot device detected.' -ForegroundColor Green
$wlog = Join-Path $root ("logs\windbg_{0}.log" -f (Get-Date -Format 'yyyyMMdd_HHmmss'))
$pdbdir = (Resolve-Path (Join-Path $qpep 'woa-pipa-v2-main\pep\QualcommPEP\ARM64\Release')).Path
$sysdir = (Resolve-Path (Join-Path $qpep 'out8250')).Path
Start-Process windbgx -ArgumentList @('-k', 'net:port=50000,key=1.2.3.4', '-y', "`"srv*;$pdbdir`"", '-i', "`"$sysdir`"", '-logo', "`"$wlog`"", '-c', "`"`$`$<$initf`"")   # dot-commands eat the rest of the line, so run them from a script file
Start-Sleep 3
$out = cmd /c "`"$fb`" boot `"$img`" 2>&1"; $out | Write-Host
# fastboot boot fails every 5-6 attempts: then 'fastboot set_active a' and try again (up to 3 more times)
for ($try = 1; $try -le 3 -and (($out -join "`n") -notmatch 'Booting\s+OKAY'); $try++) {
  Write-Host "fastboot boot failed - fastboot set_active a, then retry $try of 3" -ForegroundColor Yellow
  cmd /c "`"$fb`" set_active a 2>&1" | Write-Host
  Start-Sleep 2
  while (-not ((& $fb devices 2>&1) -match 'fastboot')) { Start-Sleep 2 }
  $out = cmd /c "`"$fb`" boot `"$img`" 2>&1"; $out | Write-Host
}
if (($out -join "`n") -notmatch 'Booting\s+OKAY') { Stop-Cycle 'fastboot boot failed 4 times (set_active a in between) - check the tablet is in fastboot' }
Write-Host "`nDONE. WinDbg sends the new drivers as they load (look for 'KD: Accessing' lines). Log: $wlog" -ForegroundColor Green
Stop-Transcript | Out-Null
Read-Host 'Enter to close'
