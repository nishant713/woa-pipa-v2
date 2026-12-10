$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot; $stamp = Get-Date -Format 'yyyyMMdd_HHmm'
$UFS_SIZE = 253461790720; $WIN_SIZE = 190864949248
Update-HostStorageCache
$disk = Get-Disk | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' }
if (-not $disk) { Write-Host 'Tablet disk not found (Mass Storage?)' -ForegroundColor Red; Read-Host 'Enter'; exit 1 }
$p = Get-Partition -DiskNumber $disk.Number -PartitionNumber 35
if ($p.Size -ne $WIN_SIZE) { Write-Host 'p35 size mismatch' -ForegroundColor Red; Read-Host 'Enter'; exit 1 }
$W = [string]$p.DriveLetter
if (-not $W -or [int][char]$W -eq 0) {
  $used = (Get-PSDrive -PSProvider FileSystem).Name
  $W = @('W','V','U','R','Q','P') | ? { $used -notcontains $_ } | Select-Object -First 1
  Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 35 -AccessPath "${W}:\"; Start-Sleep 2
}
# Claude: offline swap of the Qualcomm Wi-Fi board data files for pipa's own (bd_pipa255.elf).
$src = Join-Path $root '..\..\win11-pipa\firmware\wifi\bd_pipa255.elf'
if (-not (Test-Path $src)) { Write-Host "missing $src" -ForegroundColor Red; Read-Host 'Enter'; exit 1 }
$d = "${W}:\Windows\System32\drivers"; $bk = "${W}:\pipa\bdf_backup"
New-Item -ItemType Directory -Force $bk | Out-Null
foreach ($n in 'bdwlan.elf','bdwlan.e11','bdwlan.e12','bdwlan.e13','bdwlan.e14','bdwlan.e15','bdwlan.e16','bdwlan.e17','bdwlan.e18') {
  $f = Join-Path $d $n
  if (Test-Path $f) {
    if (-not (Test-Path (Join-Path $bk $n))) { Copy-Item $f $bk -Force }
    takeown.exe /f $f | Out-Null; icacls.exe $f /grant "*S-1-5-32-544:F" | Out-Null
    Copy-Item $src $f -Force
    Write-Host "$n -> $((Get-FileHash -Algorithm MD5 $f).Hash)"
  }
}
Write-Host "source MD5 $((Get-FileHash -Algorithm MD5 $src).Hash)" -ForegroundColor Green
Write-Host 'Done. Backup in C:\pipa\bdf_backup on the tablet. Reboot the tablet with the PCIe image.' -ForegroundColor Green
Read-Host 'Enter'
