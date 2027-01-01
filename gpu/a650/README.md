# Adreno 650 GPU on pipa (Direct3D 11 / 12)

Source only, no binaries. This is a pipa port of the SM8250 GPU stack in
[JopangJovan/windows_oem_xiaomi_umi](https://github.com/JopangJovan/windows_oem_xiaomi_umi) (@7217db8), which is itself
ported from [SharkyWoA](https://github.com/SharkyWoA)'s Adreno 740 stack. AGPL-3.0-or-later ([LICENSE](LICENSE)).

| Part | Contents |
|---|---|
| `kmd-patches/` | pipa changes to the WDDM 2.7 kernel driver (apply with `git am` on the umi `Source/GPU` kmd tree): panel 1800x2880@120, SMMU handling, 670 MHz cap, KTZ8866 brightness, scanout timing, GPU screen copy |
| `Adreno650.inf`, `switch.ps1`, `revert.ps1` | install one boot at a time with automatic revert. **Paths and the revert target are specific to the author's tablet** (it falls back to an older driver that is not published) |
| `umd/build.sh` | Turnip + DXVK D3D11 UMD, ARM64 |
| `umd/x64/` | ARM64EC build and ARM64X forwarder so x64 apps use the GPU |
| `umd/gl/` | OpenGL 4.6 (Zink) for ARM64/x64/x86, x86 Turnip and x86 D3D11 UMD; `glinst.ps1` uses the author's paths |
| `umd/d3d12/` | D3D12 UMD: vkd3d-proton + the SharkyWoA WDDM bridge, patch and build script (not yet run end to end as a script) |

## State (2026-12-24)
- D3D11: desktop, Edge and Office on the GPU (ARM64 and x64). H.264 1080p hardware decode in Edge (separate Venus driver, not published).
- D3D12: a simple test draws correctly (ARM64 and x64). DXIL shaders and real games are untested.
  `PIPA_D3D12_SM6=1` exposes shader model 6.x although A650 lacks `getfiberid`, so quad ops and non-compute wave ops do not work.
- The GPU copies each frame to the panel (~3.5 ms; CPU fallback ~10 ms). Since 1.0.0.109 the software vsync follows the measured panel period: desktop compositing measures 119 fps idle and 118-119 scrolling; Start menu and Settings opening still drop a few frames (DwmFlush sampling, single run). `GpuScanCopy=0` (DWORD, `HKLM\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters`) turns the GPU copy off.
- OpenGL 4.6 (Zink on Turnip) for ARM64, x64 and x86 apps, and a 32-bit D3D11 UMD: `umd/gl/` (28 Dec). Neither is tested broadly.
- Firmware comes from your own device and is not included.

## Standby changes (1.0.0.110 - 1.0.0.119, patches 0012-0021)
Registry values under `HKLM\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters`; anything not mentioned defaults to 0.
- `ScreenOffStopsScanout`, `ScreenOffGpuOff`: stop the scanout and put the GPU to sleep while the screen is off; the GPU sleeps again after 2 s idle.
- `ScreenOffGatesDsiClocks`, `ScreenOffPanelSleep`: optional. `ScreenOffGatesMdpClocks`: leave it at 0 (no saving, and the one wake attempt with it failed).
- Standby log in `C:\Windows\pipa-standby.log` (clocks, power domains, AOSS sleep counters).

## 1.0.0.120 - 1.0.0.127 (patches 0022-0029)
- 120: a timed-out GPU screen copy pauses for 1 s instead of using the CPU copy until restart.
- 121: `DirectScan` shows full-screen flips directly from the display hardware (0 off, default; the author's tablet runs 2).
- 122: `DisplayPort` (default 0): USB-C DisplayPort output. Works from 126 on; needs a USB-C driver that negotiates the display mode and reports it (callback `WinShengDpAltMode`).
- 123: keeps the display reference source (REFGEN) on. Without it the screen flickers black after a USB role change.
- 124-126: **HDMI works** through a USB-C hub (30 Dec): shared plug callback made permanent; the AUX switch (FSA4480, GPIO 44/45) and its I2C engine are set up before every use, because Windows parks the pins. 4K at 30 Hz and 1080p at 60 Hz on one TV and one hub, both plug directions, after a restart and after screen off. The PS5169 redriver never answers; the link works without it.
- 127: tells the sound driver when the TV's audio clock runs (callback `PipaDpAudio`). `VirtualMode` (default 0) is untested.

## 1.0.0.128 - 1.0.0.133 (patches 0030-0035)
- 128: `SysCache` (default 0, the tablet runs 1): the GPU uses the chip's system cache. Needs `drivers/pipallcc`.
- 129-130: `EarlyRelease` (the tablet runs 3): a program's picture counts as free as soon as the compositor's frame is done. 3D pages in Edge went from 60 to 119 fps (WebGL aquarium). With 3 a wrong frame could in theory show for one refresh; not seen so far.
- 131: `GpuBoostOpp` (the tablet runs 7), `GpuBoostMs`, `GpuMinOpp`: raises the GPU clock when the desktop starts drawing. Start menu and quick settings: 118-119 fps, 96-107 before (together with new governor values).
- 133: black screen at wake. When the program that owned the active page table ended, the driver noted its own table as active without telling the chip; its next own job (screen copy) then read from the dead table and the GPU hung.
- Start permission: the driver starts only with `Parameters\Armed` = 1 (one trial start, used up before anything else) or `Confirmed` = 1. The installer does both; without them Device Manager shows code 37.
- 132: `DpReserve` (default 1): 35 MB for the external screen are taken at start. Before, a TV stayed dark when it was plugged in after many hours of use.

## Video on a rotated screen (1 Jan)
- `umd/fix_video_rotation.py`: DXVK's video processor ignored rotation, so the camera preview was squeezed in landscape. Built and used for ARM64 only so far. `umd/finish_a64.py` must run on every ARM64 build.

## Wireless display (31 Dec, user-mode files only)
- `umd/fix_idd_adapter.py`: while Windows casts, it adds a virtual adapter, and Turnip picked that one, so new programs failed to start on the GPU. The script makes Turnip skip it.
- `umd/fix_early_context.py`: `GetGPUThreadPriority` failed on a new device without a kernel context, which stopped the casting service.
- Checked by casting to a Windows PC with the ARM64 files; the x64 file only with a test program; the 32-bit and OpenGL files are built the same way but not tested.
