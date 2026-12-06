# Adreno 650 under Windows: where it stands (2026-12-06)

**Summary.** The Kona BSP Adreno driver (`qcdxkm8250.sys`, patched locally, patches not redistributable) gets the
A650 through SMMU, GMU firmware boot, HFI, SQE microcode load, `CP_ME_INIT` and zap-shader authentication.
**The zap shader then hangs in its first idle wait, and under the Windows driver's setup the GPU pipeline does not
retire events at all.** Linux on the same tablet, started from the same Mu-Silicium UEFI, runs the same zap and
has full acceleration (`FD650, Accelerated: yes`). Every difference we could find between the two has been
tested, and none of them is the cause. GPU work is **paused**. The Windows GPU driver is disabled on the tablet
(`QCDX` service `Start=4`, `scripts/windows/gpu/gpu_driver_off.ps1`), because its display start also knocks out
the touch controller (see STATUS_LOG, 2026-12-06).

## Where it hangs
- **The zap is an SQE program** (disassembled with Mesa's `qrisc-disasm`; only the tool was built). Its order is:
  1. Wait for the RB to be idle.
  2. Send events `CACHE_FLUSH_TS` (4) and `CACHE_INVALIDATE` (0x31) through `SP/PC_EVENT_INITIATOR`.
  3. `WFI_PEND_INCR` → `WAIT_FOR_IDLE` → `WFI_PEND_DECR`, then loop until `WFI_PEND_CTR` is 0. **It hangs here.**
  4. `SECVID_TRUST_CNTL |= 2`.
  5. Load the compute shader at `ZAP_SHADER_ADDR+0x3c0` and dispatch it (`SP/PC_KERNEL_INITIATOR`).
  6. GMEM clear via RB resolve, more events and waits.
  7. `SECVID_TRUST_CNTL = 0`.
- **`CP_SQE_STAT` at the hang** (same in three runs): PC 0x19f, packet `CP_SET_SECURE_MODE(0)` (`0x70e60001`),
  `$03`=0x31, `$05`=1 (`WFI_PEND_CTR`), `$0c`=0x20. That identifies the first wait, before the shader is loaded.
  - To read it: write 0 to 0x3d02420, then read 0x3d02424 33 times (index 0 = PC, then `$01..$20`, as in Mesa crashdec).
- **`RBBM_STATUS` = 0x00800005:** only the CP is busy. VBIF, UCHE, SP, HLSQ, RB and CCU are idle.
  There are no SMMU, CP or protection faults.
- **Perf counters** (enabled from WinDbg; counter SRAM is uninitialised, so only deltas count):

  | Counter | Zap window | Up to TDR |
  |---|---|---|
  | PC busy | 183 | 768 |
  | HLSQ busy | 245 | ~450,000 (later qcdx work) |
  | HLSQ compute drawcalls / CS invocations | **0** | **0** |
  | SP busy / wave contexts / non-exec cycles (`SP_PERFCTR_SHADER_MASK`=0x3f) | **0** | **0** |
  | RB / CCU busy | 177 / 339 | |

- **Events are broken outside the zap too.** One ordinary `CP_EVENT_WRITE(CACHE_INVALIDATE)` + `CP_WAIT_FOR_IDLE`,
  put in the init ring before the zap (still secure, normal SQE firmware), leaves **PC_DCALL and VPC busy forever**
  (`RBBM_STATUS` 0x00c11005). A plain `CP_WAIT_FOR_IDLE` in the same ring completes.

## Ruled out (each tested)
| Suspect | Test / result |
|---|---|
| SQE microcode | The Android KGSL on pipa uses vendor SQE 0x93, the same family. Linux's 0x112 halts at ME_INIT (unknown opcode at PC 0xa2). |
| Init sequence | Matches Xiaomi's KGSL (`pipa-t-oss`): APRIV 0x6e, ME_INIT with 11 ordinals and the pwrup reglist, zap PAS 13 load, unsecure via `CP_SET_SECURE_MODE(0)`, GBIF QSB 0x71620, QoS 3. A Linux-style order (zap auth after ME_INIT idles) did not change anything. |
| GPU configuration registers | 105 ranges compared with the Linux devcoredump. They are the same apart from the hang-detect timeout. ADDR_MODE ×10, UCHE trap/write-through/filter, NC_MODE and the prim FIFO were applied with the Linux values. |
| GBIF halts, block resets, TSB | Cleared, or set to the Linux values. No change. |
| Secure SMMU route | The Windows-only route SID 2 → CB1 (secure, VMID 0xa) comes from qcsmmu's INF. Removing it offline in the registry did not help. Removing the IORT GPU0 secure IDs did not help either. |
| SMMU context-bank attributes | No faults, no stall (`RBBM_STATUS3` 0). |
| Clock gating | qcdx already leaves all HWCG registers at 0. Applying KGSL `a6xx_hwcg_set(off)` again did not help. |
| IFPC / GMU power settings | Windows enables IFPC (`PWR_COL_INTER_FRAME_CTRL` 0x09c40403; Linux 0x09c40400). Turning it off, KEEPALIVE=1 and the Linux `CX_GMU_CBCR` wake/sleep did not help. |
| GMU AO registers | `AO_SPARE_CNTL` and `AHB_FENCE_RANGE_0` set to the Linux values. No change. |
| GPU clock controller / GMU registers | GPU_CC and GMU CX/AO dumped on both systems. Only the differences above, plus PLL1 and vote bits. |
| GMU firmware | Windows runs v2.1.8 (`GMU_CORE_FW_VERSION` 0x20010008), the same as linux-firmware `a650_gmu.bin`. The two other GMU images embedded in the .sys (a640- and a660-family) are not used. |
| qcdx registry knobs (`A6x` section) | `SleepMode` 0, `DisableICG`, `DisableGmuCG`, `DisableGmuACD` and `EnableFallbackToDisableSecureMode` were all forced to 1 together, with no change. |
| GPU core clock | The PLL was forced down to ~307 MHz. No change. |

## Walls
- **Guarded registers.** Writing the GPU SMMU SMRs or `RBBM_SECVID_TRUST_CNTL` (0x3d3d000) from WinDbg freezes
  the system, presumably because the hypervisor protects them. So secure mode can only be left through the zap.
- **The debug bus reads all zero** (the KGSL `a6xx_dbgc` setup is verified by readback), most likely because the GPU
  stays in secure mode.

## Remaining ideas (long shots)
- The GX rail voltage that Windows requests (RPMh ARC level) compared with Linux.
- Trace every GPU register write qcdx makes between GMU start and the zap, and diff it against KGSL `a6xx_start`.
  qcdx writes MMIO inline, so this needs its write sites found first.

## Tools
- `linux/tools/smmudump.sh`, `linux/tools/gpuccdump.sh`: read-only Linux `/dev/mem` dumps (GPU SMMU, GPU_CC, GMU).
- WinDbg scripts (breakpoint files for qcdx) stay local, as they encode offsets into a proprietary binary.
