# GPU: the elish-based stack on pipa (status 11 Dec 2026)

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

Transparency effects were also switched off in Windows during these tests, which helps on its own.

Findings along the way:
- Turning elish's "sync before CPU writes" off entirely gives random shapes/flicker: the GPU really does read buffers
  DWM is overwriting (buffer renaming or busy tracking between zink and the WDDM layer). It also didn't speed
  anything up: DWM was GPU-bound.
- The KMD runs from the DriverStore (INF DIRID 13), not `System32\drivers`; the cycle script installs it there.

## Open
- **Quick Settings icons small/missing** (only on the GPU path; fine on Basic Display). DWM creates hull and domain
  shaders at that moment; the UMD's tessellation (and compute) shader translators are still stubs, so those draws
  come out empty. Needs an HS/DS → TGSI translator.
- **Rotation:** the KMD now offers all four orientations and the UMD has a rotation pass (separate pipe context:
  draw rotated into a portrait texture, copy to the framebuffer). In the first try, switching to portrait-flipped made
  DWM fail-fast (0xC00001AD) after creating its rotated primaries. In the second try (primaries described with their
  rotation) Windows accepted the mode change, but the picture did not change orientation (landscape) and touch input
  was rotated while the picture stayed put (portrait-flipped). The logs of that run still have to be read.
- Touch controller watchdog resets (TDDI) and recovery that never verifies; parked.
- GPU bring-up still ~40 s after boot (lgs3137 does it in the KMD in <100 ms).
- Nothing votes DDR bandwidth for the GPU on Windows.
