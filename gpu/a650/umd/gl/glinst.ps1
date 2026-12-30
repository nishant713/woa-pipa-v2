# OpenGL (Zink) + 32-bit graphics drivers: install, keep the old values, undo with -Undo
param([switch]$Undo)
$src='C:\elish\gl'; $s32="$env:windir\System32"; $wow="$env:windir\SysWOW64"
$k=(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}' -ea SilentlyContinue | ?{ $_.PSChildName -match '^\d{4}$' -and ((gp $_.PSPath).MatchingDeviceId -like '*DEV_253A*') } | select -First 1).PSPath
if(-not $k){ "ABORT adapter key not found"; return }
"key $k driver $((gp $k).DriverVersion)"
$vals=[ordered]@{
 OpenGLDriverName=@('MultiString',[string[]]@('adreno740_ogl.dll')); OpenGLDriverNameWoW=@('MultiString',[string[]]@('adreno740_ogl_x86.dll'))
 OpenGLFlags=@('DWord',3); OpenGLFlagsWoW=@('DWord',3); OpenGLVersion=@('DWord',0x1000); OpenGLVersionWoW=@('DWord',0x1000)
 UserModeDriverNameWow=@('MultiString',[string[]]@('<>',"$wow\adreno740_d3d11umd_x86.dll","$wow\adreno740_d3d11umd_x86.dll"))
 InstalledDisplayDriversWow=@('MultiString',[string[]]@("$wow\adreno740_d3d11umd_x86")) }
if($Undo){ foreach($n in $vals.Keys){ Remove-ItemProperty $k $n -ea SilentlyContinue }; "values removed"; return }
$bk="$src\before.txt"; if(-not (Test-Path $bk)){ $(foreach($n in $vals.Keys){ $v=(gp $k).$n; "$n = $($v -join '|')" }) | sc $bk }; "before:"; gc $bk
foreach($f in 'adreno740_ogl.dll','adreno740_ogl_zink.dll','adreno740_ogl_zink_x64.dll'){ Copy-Item "$src\$f" "$s32\$f" -Force; "$f $((gi "$s32\$f").Length)" }
foreach($f in 'adreno740_ogl_x86.dll','adreno740_ogl_zink_x86.dll','vulkan_freedreno_x86.dll','adreno740_d3d11umd_x86.dll'){ Copy-Item "$src\$f" "$wow\$f" -Force; "$f $((gi "$wow\$f").Length)" }
foreach($n in $vals.Keys){ New-ItemProperty $k $n -PropertyType $vals[$n][0] -Value $vals[$n][1] -Force | Out-Null }
foreach($n in $vals.Keys){ "$n = $((gp $k).$n -join '|')" }
