# Claude 19 Dec: package the pipa sensor driver (dby-sensors port, ROOT\PIPASNS) and copy it to the tablet
# through the Z: network drive (tablet C:). Then on the tablet run C:\pipasns\install.cmd as administrator.
$ErrorActionPreference = 'Stop'
trap { Write-Host $_ -ForegroundColor Red; Read-Host 'ERROR - press Enter to close'; exit 1 }
$root = $PSScriptRoot; $claude = Split-Path $root -Parent
$ver = '10.0.26100.6584'; $kit = '10.0.26100.0'
$pfx = Join-Path $claude '..\qpep\pipa_test_cert.pfx'
$src = Join-Path $root 'sensors_src'; $fw = Join-Path $root 'sensors_fw'
$pkg = Join-Path $root 'pkg_sensors'
if (Test-Path $pkg) { Move-Item $pkg (Join-Path $root ("pkg_sensors_old_" + (Get-Date -Format yyyyMMddHHmmss))) }
New-Item -ItemType Directory -Force $pkg | Out-Null
Copy-Item "$src\dby-sensors.sys", "$src\dby-sensors.inf" $pkg
$signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe | Where-Object FullName -match '\\x64\\' | Select-Object -Last 1
& $signtool.FullName sign /fd sha256 /f $pfx /p pipa (Join-Path $pkg 'dby-sensors.sys'); if ($LASTEXITCODE) { throw 'sign sys failed' }
$i2c = Join-Path $root "nuget\microsoft.windows.wdk.x64.$ver\c\bin\$kit\x86\Inf2Cat.exe"
& $i2c /driver:$pkg /os:10_GE_ARM64 /uselocaltime; if ($LASTEXITCODE) { throw 'Inf2Cat failed' }
& $signtool.FullName sign /fd sha256 /f $pfx /p pipa (Join-Path $pkg 'dby-sensors.cat'); if ($LASTEXITCODE) { throw 'sign cat failed' }
$x = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($pfx, 'pipa')
[IO.File]::WriteAllBytes((Join-Path $pkg 'pipa_test.cer'), $x.Export('Cert'))
Copy-Item (Join-Path $root "nuget\microsoft.windows.wdk.arm64.$ver\c\tools\$kit\ARM64\devcon.exe") $pkg
# firmware (split slpi) + pipa's own sensor registry from persist  (LOCAL ONLY)
New-Item -ItemType Directory -Force "$pkg\fw" | Out-Null
Copy-Item "$fw\slpi.mdt", "$fw\slpi.b??" "$pkg\fw"
Copy-Item "$fw\ps\sensors" "$pkg\fw\persist_sensors" -Recurse
$cmd = @'
@echo off
rem pipa sensors (dby-sensors port): install on ROOT\PIPASNS. Run as administrator on the tablet.
cd /d "%~dp0"
set L=C:\pipasns\install.log
echo ==== %date% %time% > %L%
certutil -addstore -f Root pipa_test.cer >> %L% 2>&1
certutil -addstore -f TrustedPublisher pipa_test.cer >> %L% 2>&1
if not exist C:\Windows\System32\drivers\dby-sensors mkdir C:\Windows\System32\drivers\dby-sensors
xcopy /e /y /q fw\* C:\Windows\System32\drivers\dby-sensors\ >> %L% 2>&1
devcon.exe status ROOT\PIPASNS >> %L% 2>&1
devcon.exe status ROOT\PIPASNS | find /i "No matching" >nul
if %errorlevel%==0 (
  devcon.exe install dby-sensors.inf ROOT\PIPASNS >> %L% 2>&1
) else (
  devcon.exe update dby-sensors.inf ROOT\PIPASNS >> %L% 2>&1
)
devcon.exe status ROOT\PIPASNS >> %L% 2>&1
type %L%
echo.
echo Done. Driver log: C:\elish\dby-sensors.log  (sensors start about 4 s after the driver loads)
pause
'@
[IO.File]::WriteAllText((Join-Path $pkg 'install.cmd'), $cmd.Replace("`n", "`r`n"), [Text.Encoding]::ASCII)
$cmd2 = @'
@echo off
rem pipa sensors: remove the device (driver stays in the store). Run as administrator.
cd /d "%~dp0"
devcon.exe remove ROOT\PIPASNS
pause
'@
[IO.File]::WriteAllText((Join-Path $pkg 'remove.cmd'), $cmd2.Replace("`n", "`r`n"), [Text.Encoding]::ASCII)
Write-Host 'package ready' -ForegroundColor Green
if (Test-Path 'Z:\') {
  New-Item -ItemType Directory -Force 'Z:\pipasns' | Out-Null
  Copy-Item "$pkg\*" 'Z:\pipasns\' -Recurse -Force
  Write-Host 'copied to the tablet: C:\pipasns' -ForegroundColor Green
} else { Write-Host "Z: (tablet) not mapped - copy $pkg to the tablet's C:\pipasns by hand" -ForegroundColor Yellow }
Read-Host 'Done. On the tablet run C:\pipasns\install.cmd as administrator. Enter to close'
