# GPU: the elish-based stack on pipa (status 11 Dec 2026, 18:00)

The Adreno 650 now drives the desktop. The stack is a port of the **WOA-AT-ELISH** GPU work (Xiaomi Pad 5 Pro, also SM8250):

| Part | What it is |
|---|---|
| `pipagpu.sys` | GPU bring-up service: power, clocks, GMU start, SMMU, zap (replaces qcdx's bring-up). |
| `elishrgpu.sys` | WDDM 2.0 kernel driver (render + display on the boot framebuffer). |
| `elishumd.dll` | Direct3D 10/11 user-mode driver: Mesa d3d10umd → zink → turnip. |
| `libvulkan_freedreno.dll` | Mesa turnip with a WDDM kernel interface. |

**Not in this repository:** the elish author's code carries no licence, so the elish-derived sources (and our changes to
them) stay local. This page records what was done and found. The test-cycle scripts are ours and are in
[`scripts/windows/gpuport`](../scripts/windows/gpuport).

The earlier attempt with Qualcomm's own Kona driver (`qcdxkm8250`) is in [`GPU_FINDINGS.md`](GPU_FINDINGS.md).
It still stalls in the zap's first wait-for-idle (SQE PC 0x19f). Forcing `GPU0._HRV` to 0x0D10 (the reference
board's value, as instantnoodle-woa does) did not change that (10 Dec).

## Port milestones (8–9 Dec)
- Stage 1–4: GPU bring-up as a separate service; KMD rebuilt with clang-cl; turnip and the D3D11 UMD cross-built with
  zig cc; Vulkan and D3D11 tests pass (feature level 11_1).
- DWM on the Adreno. Three blockers fixed:
  - **Flicker:** Basic Display was still running, so Windows had two monitors writing the same framebuffer.
    Fix: `Services\BasicDisplay` `Start=4` while the GPU display is on.
  - **DWM freeze/crash loop:** SM5 shader bytecode (chained extended opcode tokens, D3D11 opcodes missing from the
    tables) crashed the TGSI→NIR translation. Fixed in the UMD's shader parser.
  - **GPU present into the framebuffer:** A6xx needs a 64-byte-aligned pitch for render targets/2D blits; the panel
    pitch 7200 is not. The framebuffer is claimed as a GPU buffer and filled with `image_copy_buffer`
    (1–3 ms per frame instead of 33–38 ms of CPU copying).

## Performance work (10–11 Dec)
All changes are switchable with options in `C:\elish\options.txt` (written by the cycle script from `next\env.txt`).

| Change | Result |
|---|---|
| KMD: skip the per-submit TLB flush when the same process submits again and no page table changed since (idea from lgs3137's elish pack, plus a page-table generation counter, without which stale TLB entries would survive). | Most flushes skipped. |
| KMD: batch wait = 3 ms spin, then 1 ms sleeps at 1 ms timer resolution (was a 12 ms busy spin). | Frees a CPU core on long batches. |
| KMD `ELISH_GDICACHED`: app-window (GDI) surfaces as CPU-cached allocations (`CacheCoherentMemorySupported`). | Copying app windows to DWM: 16–28 → ~5 ms/frame. |
| KMD: programs `UCHE_GMEM_RANGE`; turnip `ELISH_TU_GMEM` lets it use tile memory (GMEM). | GPU waits ~15–25 → ~10 ms/frame. |
| pipagpu: GPU clock vote 525 MHz (was 305 MHz, the lowest level); `GpuLevel` registry value. | Vote ACKed; effect not measured separately. |
| UMD `ELISH_PARTIAL`: copy only the rows DWM redrew, to the framebuffer and into the two other swap-chain buffers (was three full 1800x2880 copies per frame). | |
| UMD `ELISH_SYNC_RES`: a buffer WRITE_DISCARD waits only for that buffer, not for all GPU work. | Together with `ELISH_PARTIAL`: busy frames 38–49 → ~25 ms, GPU waits 10–15 → <1 ms. |
| UMD `ELISH_GDI_EXACT`: compare every row of app windows each frame (was every 8th row). | Fixes the Start/taskbar icons shifting on hover; ~+3.5 ms/frame. |

| pipagpu: **CPU clocks.** Nothing on Windows/pipa scales CPU frequency (the PEP's CPU DCVS is off on SM8250), so the gold and prime cores stayed at their **minimum** (710 / 845 MHz) as left by UEFI. pipagpu now writes the SM8250 EPSS perf-state registers (`qcom,sm8250-cpufreq-epss` layout: LUT 0x100 + 4·i, perf state 0x320, per-core when DCVS ctrl 0xB0 bit 0) for L3 and the three clusters. Registry `L3Mhz`, `CpuSilverMhz`, `CpuGoldMhz`, `CpuPrimeMhz`. | L3 1.61 GHz, silver 1.80, gold 2.42, prime 2.36 GHz. Busy desktop 7–10 → 21–30 fps. |
| pipagpu: **DDR / LLCC bandwidth vote through the GMU.** Linux sends A650 a single "off" bandwidth level. pipagpu now builds a two-level GMU bandwidth table like Linux's `a6xx_generate_bw_table` (BCMs SH0, MC0, ACV; addresses and unit/width/VCD read from the tablet's cmd-db at 0x80860000) and votes level 1 with the GPU frequency. Registry `DdrKBps` (0 = old table). | Memory copy ~7× faster; busy desktop **46–59 fps, almost no frames over 50 ms** ("very smooth"). |

**The big win was clocks, not the GPU:** CPUs and DDR sat at their lowest levels because nothing on this Windows
setup raises them. Both are now fixed at high levels from boot; there is no idle scaling or thermal throttling from
our side yet, so expect more heat and battery drain (a simple governor is the next step).

Transparency effects were also switched off in Windows during these tests, which helps on its own.

Findings along the way:
- Turning elish's "sync before CPU writes" off entirely gives random shapes/flicker: the GPU really does read buffers
  DWM is overwriting (buffer renaming or busy tracking between zink and the WDDM layer). It also didn't speed
  anything up: DWM was GPU-bound.
- The KMD runs from the DriverStore (INF DIRID 13), not `System32\drivers`; the cycle script installs it there.

## Screen rotation (works, 11 Dec)
All four orientations work. What it took:
- Windows sets landscape on this portrait panel by pinning **ROTATE90 together with the native portrait source mode
  (1800x2880)**; DWM then renders the rotated desktop itself into same-size primaries. The KMD offered only a
  2880x1800 source mode under a pinned 90°, so Windows committed an empty VidPn and reverted. Fix: offer only the
  portrait source mode, with Identity/90/180/270 on every path.
- Primaries carry their rotation from the UMD to the KMD (DescribeAllocation reports it); without it DWM fail-fasts
  (0xC00001AD) on portrait-flipped.
- The UMD must not rotate DWM's frame again (DWM already pre-rotates); option `ELISH_ROT_NO180=1`.
- The GPU display is now permanent across boots (the test scripts used to arm it for one boot only).

## Apps on the GPU (13–14 Dec)
DWM draws on the Adreno. Every other process draws on the CPU with WARP and DWM composites it on the GPU. The UMD only
lets in processes listed in `elishrgpu\Parameters\UmdAllow` (now `dwm.exe;dxgiadaptercache.exe;msedge.exe;chrome.exe;firefox.exe`).
Getting Chromium (Edge, Electron) onto the GPU:
- Edge's GPU process opens the adapter, creates a device and a few resources, then aborts on purpose at
  `skia_output_surface_impl.cc` (`LOG_IF(FATAL, !characterization.isValid())`, a `brk` in msedge.dll). It crashes 3x,
  then falls back to software. In WinDbg each crash is a user-mode break; `sxn bpe` in `kd_extra.txt` stops them from
  halting the debugger.
- **Probes** (in [`tools/gpu_probe`](../tools/gpu_probe)):
  - `d3d11caps`: feature level 11.1, full format caps, render-target textures fine.
  - Electron v45 (same Chromium stack) with a test app: ANGLE comes up as
    `ANGLE (NULL, Qualcomm Adreno 650 ..., Direct3D11 vs_5_0 ps_5_0)`, OpenGL ES 3.0 with 115 extensions, and then the
    same fatal error with `backend_format.isValid()=0` for RGBA8.
  - Edge 159 links ANGLE statically, so a stand-alone ANGLE test is not possible with Edge's files.
- **Root cause (found 14 Dec):** the d3d10umd `CheckMultisampleQualityLevels` returned 0 quality levels for every
  sample count ("XXX: Disable MSAA"), so ANGLE reported `GL_NUM_SAMPLE_COUNTS = 0` for GL_RGBA8. Skia's
  `GrGLCaps::setupSampleCounts` only adds sample count 1 when that query returns a non-zero count. The list stayed empty,
  so RGBA8 was "not renderable", and Chromium could not make its root surface (`maxMsaaSamples = 0` in Electron's GPU
  info).
  - Fix (UMD, local): report 1 quality level for 1x and for 2/4/8x where zink/turnip support them, the MSAA
    format-support bits, and an implemented `ResourceResolveSubresource` (gallium blit).
  - `ELISH_MSAA=0` turns it off. Test pending.
- **Shared textures** (`MISC_SHARED`, `KEYEDMUTEX`, `NTHANDLE`) all fail with E_OUTOFMEMORY ("share: no KMT handle"):
  zink has no `WINSYS_HANDLE_TYPE_SHARED` export and turnip-WDDM never creates shareable allocations. Needed for
  cross-process surfaces (DirectComposition, video); next after MSAA.
- **No D3D11 video DDI and no NV12:** the Windows Camera app and the Settings camera preview create a video-capable
  device on the default adapter (ours), get `DXGI_ERROR_UNSUPPORTED` (refused, or no video support) and do not fall
  back to WARP.
- Our adapter reports vendor/device 0x0000 (root-enumerated `ROOT\ELISHGPU`), so Chromium shows `VENDOR=0x0000`, ANGLE
  shows `NULL`. Not the cause of the crash, but a Qualcomm hardware ID would let Chromium apply its Adreno workarounds.

## Open
- **Quick Settings icons small/missing** (only on the GPU path; fine on Basic Display). DWM creates hull and domain
  shaders at that moment; the UMD's tessellation (and compute) shader translators are still stubs, so those draws
  come out empty. Needs an HS/DS → TGSI translator.
- Touch controller watchdog resets (TDDI) and recovery that never verifies; parked.
- GPU bring-up still ~40 s after boot (lgs3137 does it in the KMD in <100 ms).
- CPU/DDR at fixed high levels: add a simple load-based governor and a thermal check.
- Apps on the GPU: MSAA fix to verify, then shared textures (KMT/NT handles), NV12 and the D3D11 video DDI, and a
  wider UmdAllow list.
