# Claude: install the Windows/Ubuntu GRUB boot menu on the tablet ESP (tablet in UEFI Mass Storage).
# Nothing is flashed. Files go to ESP:\EFI\pipaboot\; ESP:\EFI\Boot\bootaa64.efi (the fallback loader Mu starts)
# is replaced by GRUB after backing the original up (ESP:\EFI\Boot\bootaa64.efi.windows + claude\bootmenu\backup\).
# Undo: 24.RUN_REMOVE_BOOTMENU.bat
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot; $UFS_SIZE = 253461790720; $WIN_SIZE = 190864949248
$src = Join-Path $root 'bootmenu'
function Done($t, $c) { Write-Host $t -ForegroundColor $c; Read-Host 'Enter to close'; if ($c -eq 'Red') { exit 1 } else { exit 0 } }

if (-not $Remove) {
  foreach ($f in 'grubaa64.efi','grub.cfg','Image','pipa.dtb','grubenv','theme\theme.txt','fonts\dejavu_40.pf2') { if (-not (Test-Path (Join-Path $src $f))) { Done "missing claude\bootmenu\$f" Red } }
}
Write-Host 'Put the tablet in UEFI Mass Storage (Vol Down at the Silicium screen). Waiting for the tablet disk...'
while (-not (Get-Disk -ErrorAction SilentlyContinue | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' })) { Start-Sleep 3; Update-HostStorageCache }
Start-Sleep 5; Update-HostStorageCache
$disk = Get-Disk | Where-Object { $_.Size -eq $UFS_SIZE -and $_.BusType -eq 'USB' } | Select-Object -First 1
if ($disk.PartitionStyle -ne 'GPT') { Done 'Tablet disk is not GPT - stopping (never initialize).' Red }
if ((Get-Partition -DiskNumber $disk.Number -PartitionNumber 35).Size -ne $WIN_SIZE) { Done 'p35 size mismatch - not the expected tablet layout' Red }
$esp = Get-Partition -DiskNumber $disk.Number | Where-Object { $_.GptType -eq '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}' } | Select-Object -First 1
if (-not $esp) { Done 'ESP not found on the tablet disk' Red }
$added = $false
if (-not $esp.DriveLetter -or $esp.DriveLetter -eq [char]0) { Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber $esp.PartitionNumber -AssignDriveLetter; $added = $true; Start-Sleep 2 }
$esp = Get-Partition -DiskNumber $disk.Number -PartitionNumber $esp.PartitionNumber
$L = "$($esp.DriveLetter):\"
Write-Host ("ESP = partition #{0}, {1:N0} MB, mounted at {2}" -f $esp.PartitionNumber, ($esp.Size / 1MB), $L) -ForegroundColor Green
try {
  $bootDir = Join-Path $L 'EFI\Boot'; $fallback = Join-Path $bootDir 'bootaa64.efi'; $winCopy = Join-Path $bootDir 'bootaa64.efi.windows'
  $mgr = Join-Path $L 'EFI\Microsoft\Boot\bootmgfw.efi'
  Write-Host ("Windows Boot Manager \EFI\Microsoft\Boot\bootmgfw.efi present: {0}" -f (Test-Path $mgr))
  Write-Host ("Fallback \EFI\Boot\bootaa64.efi present: {0}" -f (Test-Path $fallback))

  if ($Remove) {
    if (-not (Test-Path $winCopy)) { Done 'No bootaa64.efi.windows backup on the ESP - nothing to restore (boot menu probably not installed).' Yellow }
    Copy-Item $winCopy $fallback -Force
    Write-Host 'Restored the original \EFI\Boot\bootaa64.efi (Windows starts directly again).' -ForegroundColor Green
    Write-Host '\EFI\pipaboot\ and bootaa64.efi.windows were left on the ESP (harmless); remove them by hand if you want the space back.'
  } else {

  $grubHash = (Get-FileHash -Algorithm SHA256 (Join-Path $src 'grubaa64.efi')).Hash
  $files = @('grubaa64.efi','grub.cfg','Image','pipa.dtb') + @(Get-ChildItem (Join-Path $src 'theme'),(Join-Path $src 'fonts') -Recurse -File | ForEach-Object { $_.FullName.Substring($src.Length + 1) })
  $need = 0; foreach ($f in $files) { $need += (Get-Item (Join-Path $src $f)).Length }
  $vol = Get-Volume -DriveLetter $esp.DriveLetter
  $have = $vol.SizeRemaining
  $dst = Join-Path $L 'EFI\pipaboot'
  if (Test-Path $dst) { Get-ChildItem $dst -File -Recurse | ForEach-Object { $have += $_.Length } }
  Write-Host ("Space needed {0:N1} MB, available {1:N1} MB" -f ($need / 1MB), ($have / 1MB))
  if ($have -lt $need + 2MB) { Done 'Not enough free space on the ESP for the Linux kernel - nothing changed.' Red }

  # 1. back up the current fallback loader - only if it is the Windows one (not a GRUB) and no backup exists yet
  if (Test-Path $fallback) {
    $isGrub = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($fallback)).Contains('GNU GRUB')
    if ($isGrub) { Write-Host 'bootaa64.efi is already a boot menu (GRUB) - upgrading it, keeping the existing Windows backup.' }
    elseif (Test-Path $winCopy) { Write-Host 'bootaa64.efi.windows backup already exists - keeping it.' }
    else {
      $bk = Join-Path $src 'backup'; New-Item -ItemType Directory -Force $bk | Out-Null
      Copy-Item $fallback (Join-Path $bk ("bootaa64.efi.{0}" -f (Get-Date -Format 'yyyyMMdd_HHmm'))) -Force
      Copy-Item $fallback $winCopy -Force
      Write-Host 'Backed up the original bootaa64.efi (ESP \EFI\Boot\bootaa64.efi.windows and claude\bootmenu\backup\).' -ForegroundColor Green
    }
  } else {
    New-Item -ItemType Directory -Force $bootDir | Out-Null
    if (-not (Test-Path $mgr)) { Done 'Neither \EFI\Boot\bootaa64.efi nor \EFI\Microsoft\Boot\bootmgfw.efi exists - unexpected ESP, nothing changed.' Red }
  }
  if (-not (Test-Path $mgr) -and -not (Test-Path $winCopy)) { Done 'No Windows loader to chain to - nothing changed.' Red }

  # 2. copy the menu files
  New-Item -ItemType Directory -Force $dst | Out-Null
  foreach ($f in $files) {
    New-Item -ItemType Directory -Force (Split-Path (Join-Path $dst $f)) | Out-Null
    Copy-Item (Join-Path $src $f) (Join-Path $dst $f) -Force
    $a = (Get-FileHash -Algorithm MD5 (Join-Path $src $f)).Hash; $b = (Get-FileHash -Algorithm MD5 (Join-Path $dst $f)).Hash
    if ($a -ne $b) { Done "copy of $f to the ESP did not verify" Red }
    Write-Host "  $f -> \EFI\pipaboot\  (MD5 ok)"
  }
  # the 'remember last choice' file: only created if missing, so the saved choice survives a reinstall
  if (-not (Test-Path (Join-Path $dst 'grubenv'))) { Copy-Item (Join-Path $src 'grubenv') (Join-Path $dst 'grubenv') -Force; Write-Host '  grubenv -> \EFI\pipaboot\' }
  # 3. make Mu start GRUB
  Copy-Item (Join-Path $src 'grubaa64.efi') $fallback -Force
  if ((Get-FileHash -Algorithm SHA256 $fallback).Hash -ne $grubHash) { Done 'writing \EFI\Boot\bootaa64.efi did not verify' Red }
  Write-Host 'GRUB installed as \EFI\Boot\bootaa64.efi' -ForegroundColor Green
  }
} finally {
  if ($added) { Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber $esp.PartitionNumber -AccessPath $L }
}
if ($Remove) { Done 'Boot menu removed. Reboot the tablet.' Green }
Done "Done. Reboot the tablet out of Mass Storage (or: fastboot boot claude\Mu-pipa-pcie-release-v2-pipapanel-cca0.img).`nYou should get the graphical menu: Windows 11 / Ubuntu / Reboot / Power off (last choice starts after 8 s)." Green
