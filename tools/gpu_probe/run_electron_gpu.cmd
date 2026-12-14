@echo off
rem pipa (Claude 13 Dec): Chromium GPU stack (Electron) on the Adreno.  3 runs, ~20 s each, windows open and close.
rem Results: C:\elish\electron_gpu_*.json + C:\elish\electron_log_*.txt (fetched by the cycle).
cd /d C:\elish\electron
set ELISH_UMD=1
set ELISH_TRACE=1
set PIPA_TAG=default
electron.exe app --enable-logging=file --log-file=C:\elish\electron_log_default.txt --v=1
set PIPA_TAG=nodcomp
electron.exe app --disable-direct-composition --enable-logging=file --log-file=C:\elish\electron_log_nodcomp.txt --v=1
set PIPA_TAG=validating
electron.exe app --use-cmd-decoder=validating --disable-direct-composition --enable-logging=file --log-file=C:\elish\electron_log_validating.txt --v=1
echo done
pause
