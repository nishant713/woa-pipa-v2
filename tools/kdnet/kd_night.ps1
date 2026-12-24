# Claude, night watcher (24 Dec): keeps a console kernel debugger attached to the tablet, brings the tablet
# out of fastboot, and takes commands from this folder: cmd.txt (sent to kd after a break-in),
# reboot.flag (break in and .reboot), stop.flag (quit). Logs: logs\kd_<time>.log and status.txt.
$ErrorActionPreference = 'Continue'
$d = $PSScriptRoot; $logs = Join-Path $d 'logs'; New-Item -ItemType Directory -Force $logs | Out-Null
$fb = 'C:\platform-tools\fastboot.exe'
function Note($t) { $l = "$(Get-Date -f s) $t"; Write-Host $l; Add-Content (Join-Path $d 'watch.log') $l }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class PipaBrk {
  public delegate bool Handler(uint t);
  [DllImport("kernel32.dll")] static extern bool SetConsoleCtrlHandler(Handler h, bool add);
  [DllImport("kernel32.dll")] public static extern bool GenerateConsoleCtrlEvent(uint ev, uint group);
  static Handler keep = delegate(uint t) { return true; };
  public static void Ignore() { SetConsoleCtrlHandler(keep, true); }
}
'@
[PipaBrk]::Ignore()
$kd = @("${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\kd.exe", "$env:ProgramFiles\Windows Kits\10\Debuggers\x64\kd.exe") | ? { Test-Path $_ } | Select-Object -First 1
if (-not $kd) { $kd = (Get-Command kdX.exe -ea SilentlyContinue).Source }
if (-not $kd) { Note 'NO console debugger (kd.exe / kdX.exe) found'; Read-Host 'Enter to close'; exit 1 }
Note "debugger: $kd"
$script:p = $null; $script:log = $null; $script:pos = 0
function Start-Kd {
  $script:log = Join-Path $logs ("kd_{0}.log" -f (Get-Date -f 'yyyyMMdd_HHmmss')); $script:pos = 0
  $i = New-Object System.Diagnostics.ProcessStartInfo $kd
  $i.Arguments = "-k net:port=50000,key=1.2.3.4 -y `"srv*`" -logo `"$($script:log)`""
  $i.UseShellExecute = $false; $i.RedirectStandardInput = $true
  $script:p = [System.Diagnostics.Process]::Start($i)
  Note "kd started, pid $($script:p.Id), log $($script:log)"
}
function Send($c) { Note "send: $c"; $script:p.StandardInput.WriteLine($c) }
function Break-In { Note 'break-in'; [void][PipaBrk]::GenerateConsoleCtrlEvent(1, 0); Start-Sleep 6 }
function Read-New {
  if (-not (Test-Path $script:log)) { return '' }
  $f = [IO.File]::Open($script:log, 'Open', 'Read', 'ReadWrite')
  try { [void]$f.Seek($script:pos, 'Begin'); $r = New-Object IO.StreamReader($f); $t = $r.ReadToEnd(); $script:pos = $f.Length; return $t } finally { $f.Close() }
}
Start-Kd
$last = Get-Date
while (-not (Test-Path (Join-Path $d 'stop.flag'))) {
  Start-Sleep 3
  if ($script:p.HasExited) { Note "kd exited ($($script:p.ExitCode)), restarting in 10 s"; Start-Sleep 10; Start-Kd; continue }
  $new = Read-New
  if ($new -match 'Fatal System Error|\*\*\* BugCheck') {
    Note 'BUGCHECK on the tablet'; Start-Sleep 5; Send '.bugcheck'; Send '!analyze -v'; Send 'kb 60'; Send 'lm'; Start-Sleep 90; Send '.reboot'
  } elseif ($new -match 'Break instruction exception|Assertion failure|Access violation - code') {
    Start-Sleep 2; Send 'kb 30'; Send 'g'
  }
  $c = Join-Path $d 'cmd.txt'
  if (Test-Path $c) {
    $lines = Get-Content $c; Move-Item $c (Join-Path $logs ("cmd_{0}.txt" -f (Get-Date -f 'HHmmss'))) -Force
    Break-In; foreach ($l in $lines) { Send $l; Start-Sleep 2 }
  }
  $rb = Join-Path $d 'reboot.flag'
  if (Test-Path $rb) { Move-Item $rb (Join-Path $logs ("reboot_{0}.flag" -f (Get-Date -f 'HHmmss'))) -Force; Break-In; Send '.reboot' }
  if ((& $fb devices 2>&1) -match 'fastboot') {
    Note 'tablet is in fastboot: set_active a, reboot'
    (& $fb set_active a 2>&1) | % { Note "  $_" }; (& $fb reboot 2>&1) | % { Note "  $_" }; Start-Sleep 30
  }
  if (((Get-Date) - $last).TotalSeconds -ge 30) { "$(Get-Date -f s) kd pid $($script:p.Id) log $(Split-Path $script:log -Leaf)" | Set-Content (Join-Path $d 'status.txt'); $last = Get-Date }
}
Note 'stop.flag: quitting'; if (-not $script:p.HasExited) { $script:p.Kill() }
