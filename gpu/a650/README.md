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
| `umd/d3d12/` | D3D12 UMD: vkd3d-proton + the SharkyWoA WDDM bridge, patch and build script (not yet run end to end as a script) |

## State (2026-12-24)
- D3D11: desktop, Edge and Office on the GPU (ARM64 and x64). H.264 1080p hardware decode in Edge (separate Venus driver, not published).
- D3D12: a simple test draws correctly (ARM64 and x64). DXIL shaders and real games are untested.
  `PIPA_D3D12_SM6=1` exposes shader model 6.x although A650 lacks `getfiberid`, so quad ops and non-compute wave ops do not work.
- The GPU copies each frame to the panel (~3.5 ms; CPU fallback ~10 ms). Since 1.0.0.109 the software vsync follows the measured panel period: desktop compositing measures 119 fps idle and 118-119 scrolling; Start menu and Settings opening still drop a few frames (DwmFlush sampling, single run). `GpuScanCopy=0` (DWORD, `HKLM\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters`) turns the GPU copy off.
- No 32-bit (x86) UMD; D3D9 / OpenGL / Vulkan for applications are not set up.
- Firmware comes from your own device and is not included.

## Standby changes (1.0.0.110 - 1.0.0.119, patches 0012-0021)
Registry values under `HKLM\SYSTEM\CurrentControlSet\Services\Adreno650\Parameters`; anything not mentioned defaults to 0.
- `ScreenOffStopsScanout`, `ScreenOffGpuOff`: stop the scanout and put the GPU to sleep while the screen is off; the GPU sleeps again after 2 s idle.
- `ScreenOffGatesDsiClocks`, `ScreenOffPanelSleep`: optional. `ScreenOffGatesMdpClocks`: leave it at 0 (no saving, and the one wake attempt with it failed).
- Standby log in `C:\Windows\pipa-standby.log` (clocks, power domains, AOSS sleep counters).
