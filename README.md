# woa-pipa: Windows 11 ARM64 on Xiaomi Pad 6 (pipa)

Bring-up notes, patches and tooling for running **Windows 11 Pro ARM64** on the
**Xiaomi Pad 6 (pipa, Snapdragon 870 / SM8250-AC)** with
[Project Silicium Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) UEFI and the
[WOA-Project Kona BSP](https://github.com/WOA-Project/windows_silicon_qcom_kona).

> ⚠️ Experimental. Usable as a desktop with touch, Wi-Fi, Bluetooth, GPU-accelerated Direct3D 11/12, speakers, sensors and the front
> camera (see below); modern standby works but drains too much, and fast charging is unfinished. Everything here can brick your device if misused.
> Back up all partitions first. The current workflow never flashes anything; images are started with `fastboot boot`.

## Status (2026-12-28)
| Area | State |
|---|---|
| Windows 11 Pro 22621 install + boot | ✅ unattended, boots to desktop |
| Mu-Silicium UEFI | ✅ with [`0001-pipa-fix-boot-ram-manager.patch`](uefi/patches/0001-pipa-fix-boot-ram-manager.patch) + DSDT edits (see `acpi/`) |
| **PEP (power engine)** | ✅ own SM8250 port of open-source [QualcommPEP](https://github.com/NikkaGames/QualcommPEP) in [`pep/`](pep/), built by [`qpep/`](qpep/) |
| UFS, display (UEFI GOP framebuffer), power/volume buttons | ✅ |
| SPMI, PMIC, PMIC GPIO, ADC, TLMM, QUP I2C/SPI | ✅ |
| Touch (Novatek NT36532 over SPI) | ✅ own driver [`drivers/nt36532spi`](drivers/nt36532spi), multi-touch. ⚠️ Keep the GPU driver disabled: its display start resets this TDDI chip (see STATUS_LOG 2026-12-06) |
| Backlight (KTZ8866) | ✅ own driver [`drivers/ktz8866`](drivers/ktz8866) |
| Battery gauge | ✅ own driver [`drivers/pipabatt`](drivers/pipabatt); charging behaviour not fully verified |
| Wi-Fi (QCA6390, PCIe) | ✅ needs `PCI0._CCA = 0`, the SMMU mapping in [`drivers/pipapwr`](drivers/pipapwr) and **pipa's own board data** (`bd_pipa255.elf` as `bdwlan.*`, [`scripts/windows/RUN_WIFI_BDF_PIPA.bat`](scripts/windows/RUN_WIFI_BDF_PIPA.bat)); the generic reference-board file breaks WPA and internet. Random "code 10" starts: cause found and fix tested, not yet in the UEFI, see [`docs/WIFI_BLUETOOTH.md`](docs/WIFI_BLUETOOTH.md) |
| Bluetooth (QCA6390, UART) | ✅ own driver [`drivers/pipabt`](drivers/pipabt) (firmware download, in-band sleep). **Range fixed on 28 Dec**: the antenna switch supply L16A was off, see [`docs/WIFI_BLUETOOTH.md`](docs/WIFI_BLUETOOTH.md) |
| USB host | ⚠️ mouse/keyboard work when kernel debugging over USB is off; Type-C role switching unfinished |
| **GPU (Adreno 650)** | ✅ Direct3D 11 for ARM64 and x64 apps, 🚧 Direct3D 12 (basic test only), H.264 decode in Edge, brightness, power-button sleep/wake. Source in [`gpu/a650/`](gpu/a650). GPU does the screen copy; desktop scrolling runs close to 120 fps, some window opens still drop frames. The earlier elish-based stack stays local (no licence), see [`docs/GPU_ELISH_PORT.md`](docs/GPU_ELISH_PORT.md) |
| **Speakers** (4× AW88261 via ADSP, TDM) | ✅ own driver [`drivers/pipa-audio`](drivers/pipa-audio), based on lgs3137's elish audio driver (BSD-2-Clause-Patent); right pair crackles above ~68 %, mic not done. See [`docs/AUDIO.md`](docs/AUDIO.md) |
| **Front camera** (hi846) | ✅ own driver [`drivers/pipacam`](drivers/pipacam) + Windows 11 virtual camera "pipa front camera": works in browsers, Media Foundation apps, the Windows Camera app and Settings; a fix for the preview freezing after a few seconds is not yet confirmed by eye. See [`docs/CAMERA.md`](docs/CAMERA.md) |
| Sensors (accelerometer/gyro, ambient light) | ✅ auto-rotate and auto-brightness, [`drivers/pipasensors`](drivers/pipasensors) |
| CPU frequency scaling | ✅ own governor [`drivers/pipadvfs`](drivers/pipadvfs) |
| USB charging (5 V) | ✅ own driver [`drivers/pipachg`](drivers/pipachg): raises the PM8150B input limit from the 500 mA default to what the source advertises (max 2 A). Tested on one laptop USB-C port only |
| Modern standby | 🚧 sleeps and wakes with real CPU cluster sleep (opt-in), still about 0.55-0.6 W. See [`docs/STANDBY.md`](docs/STANDBY.md) |
| Rear camera, fast charging (USB-PD / charge pump) | ⏳ not started |
| **Ubuntu 26.04 dual boot** | ✅ GRUB menu on the ESP (no PC needed to switch), GPU-accelerated Linux, Wi-Fi, Bluetooth, speakers. See [`docs/LINUX_DUALBOOT.md`](docs/LINUX_DUALBOOT.md) |

Details: [`docs/STATUS_LOG.md`](docs/STATUS_LOG.md) · PEP debugging: [`docs/PEP_FINDINGS.md`](docs/PEP_FINDINGS.md) · Plan: [`docs/ROADMAP.md`](docs/ROADMAP.md) · UEFI build: [`uefi/BUILD.md`](uefi/BUILD.md)

### GPU bring-up so far
The Kona BSP Adreno driver is an 8cx/SM8180 build and needs many fixes for SM8250/A650.
Binary patches to Qualcomm drivers are kept **local only** (not redistributable); the findings are public:
- ACPI GPU0 `_CRS` used SM8180 addresses (0x2Cxxxxx); A650 is at 0x3D00000/0x3D60000/0x3D90000, and its RSCC is at 0x3DE0000 (not GMU+0x2D000 as on A640).
- qcsmmu must not write SMMU page index 0xFF; PIL/SCM/trustlet waits are bypassed (pipa has no VBS/hypervisor).
- GMU: A650 model path forced, PDC enabled as Linux does (`pdc_in_aop`), GMU firmware from linux-firmware `a650_gmu.bin`, chipid 0x06050200 in HFI_SFR_ADDR → FW_INIT_RESULT 0x100, HFI up.
- The driver's bus-bandwidth table comes from the PEP's BCM interface (GFX3D→GFX3D_CFG / EBI1); the PEP answers these with the BCMs Linux uses ([16a45cd](https://github.com/nishant713/woa-pipa-v2/commit/16a45cd)).
- Since then (2026-11-29 → 12-06): engine start, SQE, ME_INIT and zap load/authentication all work. The zap then hangs in its first idle wait. The full analysis is in [`docs/GPU_FINDINGS.md`](docs/GPU_FINDINGS.md). Paused.
- 2026-12-08 → 12-11: switched to the elish-based stack, which drives the desktop on the Adreno smoothly, in every orientation ([`docs/GPU_ELISH_PORT.md`](docs/GPU_ELISH_PORT.md)).

## Repository layout
| Path | Contents |
|---|---|
| `uefi/patches/` | Mu-Silicium pipaPkg fix (RAM manager / memory map) |
| `uefi/BUILD.md` | How to build the UEFI, root-cause and bisect notes |
| `uefi/AutoMassStorageDxe/` | Diagnostic DXE driver (2.3-era Mass Storage at ReadyToBoot) |
| `acpi/` | `make_pipa_k.py` + `pipa_k/AcpiTables.inf` (Kona-ID ACPI set) |
| `scripts/windows/` | PowerShell/batch tooling run on the Windows PC (see below) |
| `scripts/android/` | TWRP mass-storage gadget scripts (whole `sda`) |
| `logs/` | Device state from Windows (`pnputil` problem/all devices) |
| `docs/` | Status log, roadmap, PEP findings, QUP map |
| `pep/QualcommPEP/` | QualcommPEP with the SM8250 (`qcpep8250`) port: GCC/ICB/RPMh tables from Linux sm8250 |
| `qpep/` | Build scripts for the PEP on the Windows PC |
| `linux/` | Ubuntu side: GRUB boot menu config, UCM audio profile, WirePlumber rule, read-only register dump tools, 26.04 build script |
| `drivers/` | Own drivers: touch, backlight, battery, Bluetooth, power/SMMU helper (`pipapwr`), GPU power helper (`pipagpu`), speakers (`pipa-audio`), front camera + virtual camera (`pipacam`) |
| `tools/hw/` | Small test drivers for clocks, rails, sleep states, PCIe and the Wi-Fi/Bluetooth chip |
| `uefi/qtimer/` | Scripts that add an always-on timer entry (CSRT) to a Mu image |
| `tools/gpu_probe/` | D3D11 / ANGLE / Electron probes used to debug apps on the GPU |
| `debug/windbg/` | WinDbg scripts from the early qcpep debugging (see PEP_FINDINGS) |
| `debug/*.py` | capstone helpers used to disassemble qcpep8250.sys |

## Windows-side tooling (`scripts/windows/`)
Expects: `C:\platform-tools\adb.exe` / `fastboot.exe`, the scripts in a folder `claude\` inside a
workspace that also holds `install_pro.wim` (Win11 ARM64 22621) and `kona_bsp\Drivers` (Kona BSP copy).
UEFI images are not included (they contain proprietary Qualcomm binaries). Build your own (see `uefi/BUILD.md`).

| Script | What it does |
|---|---|
| `RUN_PHASE0B.bat` | READ-ONLY: dump all LUN partition tables, back up + MD5-verify every partition ≤512 MiB (TWRP) |
| `RUN_PHASE2_INSTALL.bat` | Format p34 (ESP) / p35 (Windows) after exact size checks + typed YES, DISM apply, unattend, offline registry, bcdboot, BCD testsigning |
| `RUN_TEST_*.bat` / `phase3_boot.ps1 -Img <img>` | `fastboot boot` a UEFI image (temporary) |
| `RUN_PHASE4B_UEFI_MSC.bat` | With UEFI Mass Storage active: compare LUN0 partitions with the backups, copy Windows logs/Enum hive/`C:\pipa-logs` |
| `RUN_PHASE5_BATCH*.bat` → `phase5_drivers.ps1` | Inject a Kona driver batch offline (DISM) after a full `System32\config` snapshot; installs a logon device-state dump |
| `RUN_PHASE5_UNDO2.bat` | Restore the last registry snapshot |
| `RUN_PHASE6_FLASH_UEFI.bat` / `RUN_PHASE6_RESTORE_BOOT_A.bat` | Flash the UEFI into `boot_a` (MD5, product, unlock, slot and size checks + typed FLASH) / write the original boot_a backup back |
| `RUN_PHASE9_KD_ON/OFF.bat` → `phase9_kdnet.ps1` | Enable/disable kernel debugging over USB in the tablet's BCD (UEFI Mass Storage) |
| `RUN_REBUILD_KNOWN_GOOD.bat` | Reinstall Windows + inject the known-good driver set before first boot |
| `RUN_DIAG_*.bat` | Read-only fastboot / disk diagnostics |
| `unattend.xml` | Skips OOBE, local account + auto-logon. **Set your own password** before use (the sample one is a placeholder) |

Disk layout used: sda p34 `esp` 1 GiB FAT32, p35 `win` 224.7 GiB NTFS (Android removed, LUN0 4096-byte sectors).
The size checks in the scripts are hard-coded for that layout. Adjust them for yours.

## Credits
Project Silicium (Mu-Silicium, Silicium-ACPI), WOA-Project (Kona BSP, Qualcomm reference ACPI and
definitions), Project Aloha, the original XDA pipa Windows guide authors, and Microsoft Project Mu.
