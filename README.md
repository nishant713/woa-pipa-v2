# woa-pipa: Windows 11 ARM64 on Xiaomi Pad 6 (pipa)

Bring-up notes, patches and tooling for running **Windows 11 Pro ARM64** on the
**Xiaomi Pad 6 (pipa, Snapdragon 870 / SM8250-AC)** with
[Project Silicium Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) UEFI and the
[WOA-Project Kona BSP](https://github.com/WOA-Project/windows_silicon_qcom_kona).

> ⚠️ Experimental. Works as a daily desktop on the author's tablet: touch, Wi-Fi, Bluetooth, GPU, sound, both cameras, sensors,
> video decoding, HDMI over USB-C with sound, wireless display, magnetic cover and 15 W charging. Charging above 15 W does not work, and standby
> still uses more power than Android. Everything here can brick your device if misused. Back up all partitions first, and prefer
> `fastboot boot` over flashing.

## Installing
This repository holds source, patches and notes. The installer and the driver downloads are in
**[woa-pipa-installer-v2](https://github.com/nishant713/woa-pipa-installer-v2)**. It replaces the older
woa-pipa-installer, which used a wrong Wi-Fi driver, left out drivers and needed a recovery that does not work on many tablets.

## Status (2027-01-02)
State of the author's tablet. 🔒 = included in the driver pack, but this version's source is not in this repository yet.

| Area | State |
|---|---|
| Windows 11 Pro 22621 (22H2) install + boot | ✅ unattended, boots to desktop. A fresh Windows from the installer (in a virtual disk on the author's tablet) came up with all 17 parts of the self-test running. Newer Windows versions are untested |
| Mu-Silicium UEFI | ✅ with [`0001-pipa-fix-boot-ram-manager.patch`](uefi/patches/0001-pipa-fix-boot-ram-manager.patch) + DSDT edits (see `acpi/`) |
| **PEP (power engine)** | ✅ own SM8250 port of open-source [QualcommPEP](https://github.com/NikkaGames/QualcommPEP) in [`pep/`](pep/), built by [`qpep/`](qpep/). The tablet runs a newer build with standby work 🔒 |
| UFS, display (UEFI GOP framebuffer) | ✅ |
| Power and volume buttons | ✅ [`drivers/pipabtn`](drivers/pipabtn) corrects Windows' button driver, which loses track after one missed signal and then restarts the tablet (stop code 0x1C8) |
| Restarts | ✅ after about 7 restarts the boot loader used to stop in FASTBOOT, because Windows never reported a good start. The installer reports it since v2027.01.03 (`tablet/slot-ok.ps1` there) |
| SPMI, PMIC, PMIC GPIO, ADC, TLMM, QUP I2C/SPI | ✅ |
| Touch (Novatek NT36532 over SPI) | ✅ own driver [`drivers/nt36532spi`](drivers/nt36532spi), multi-touch, runs together with the GPU driver. Needs `nt36532_csot.bin` / `nt36532_tianma.bin` in `System32\drivers` (see [pipa-mainline/xiaomi-pipa-firmware](https://github.com/pipa-mainline/xiaomi-pipa-firmware)). A reload for a rare start without touch is new and not yet proven 🔒 |
| Backlight (KTZ8866) | ✅ own driver [`drivers/ktz8866`](drivers/ktz8866) |
| Battery gauge | ✅ own driver [`drivers/pipabatt`](drivers/pipabatt) |
| Wi-Fi (QCA6390, PCIe) | ✅ needs `PCI0._CCA = 0`, the SMMU mapping in [`drivers/pipapwr`](drivers/pipapwr) and **pipa's own board data** (`bd_pipa255.elf` as `bdwlan.*`, [`scripts/windows/RUN_WIFI_BDF_PIPA.bat`](scripts/windows/RUN_WIFI_BDF_PIPA.bat)); the generic reference-board file breaks WPA and internet. Random "code 10" starts: fixed in the UEFI on the author's tablet since 28 Dec 🔒, cause in [`docs/WIFI_BLUETOOTH.md`](docs/WIFI_BLUETOOTH.md) |
| Bluetooth (QCA6390, UART) | ✅ set up by [`drivers/pipapwr`](drivers/pipapwr). **Range fixed on 28 Dec**: the antenna switch supply L16A was off, see [`docs/WIFI_BLUETOOTH.md`](docs/WIFI_BLUETOOTH.md) |
| USB-C: mouse, keyboard, hub | ✅ the port supplies 5 V, own driver [`drivers/pipausbc`](drivers/pipausbc). Hubs with their own power work too: the tablet charges through them and can show its picture on a TV at the same time (tested with one hub) |
| USB-C: tablet connected to a PC | ✅ file access from the PC, automatic switching between PC, accessories and charger ([`drivers/pipausbsw`](drivers/pipausbsw); the file access program is not published here yet 🔒). USB 2 speed. If nothing appears, plug the cable in again at the PC |
| USB-C: HDMI / DisplayPort | ✅ desktop on a TV through a USB-C hub: 1080p at 60 Hz, 4K at 30 Hz, extended or duplicated, plug either way round, back by itself after replugging, standby and plugging power into the hub. Sound on the TV as a second output. Tested with one hub and one TV |
| Wireless display (Miracast) | ✅ Win + K, extended or duplicated, tested with a Windows PC as the receiver, with some delay and a low frame rate; not tested with a TV. Needs `ForceEnableDWMClone` = 1 (DWORD) under `HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers` and a restart |
| **GPU (Adreno 650)** | ✅ Direct3D 11 for ARM64, x64 and 32-bit apps, OpenGL 4.6 (OpenGL and 32-bit checked with small test programs only), 🚧 Direct3D 12 (basic test only). Smooth 120 Hz desktop, brightness, sleep/wake, all orientations. Driver 1.0.0.133, source in [`gpu/a650/`](gpu/a650) |
| Video decoding (Venus) | ✅ H.264, HEVC and VP9 up to 4K in tests, 1080p60 VP9 in Edge with some dropped frames 🔒. No AV1 (not supported by the chip); 10-bit VP9 untested |
| **Speakers** (4× AW88261 via ADSP, TDM) | ✅ own driver [`drivers/pipa-audio`](drivers/pipa-audio), based on lgs3137's elish audio driver (BSD-2-Clause-Patent). No crackle at full volume since 1 Jan. See [`docs/AUDIO.md`](docs/AUDIO.md) |
| Microphone | ✅ main microphone, mono 🔒 |
| **Cameras** (back OV13B10, front hi846) | ✅ own driver [`drivers/pipacamks`](drivers/pipacamks), from windows_oem_xiaomi_umi: up to 1080p at 30 fps, Camera app, browsers, Firefox. No autofocus on the back camera, colours only roughly tuned, one program and one camera at a time. Replaces [`drivers/pipacam`](drivers/pipacam) |
| Magnetic cover | ✅ own driver [`drivers/pipalid`](drivers/pipalid): Windows treats the cover as a laptop lid (screen off when closed, on when opened) |
| Unknown devices in Device Manager | ✅ [`drivers/pipanull`](drivers/pipanull) names the parts of Qualcomm's reference tablet that the Pad 6 does not have |
| Flashlight (rear LED) | ✅ own driver and toggle program [`drivers/pipatorch`](drivers/pipatorch) |
| Sensors (accelerometer/gyro, ambient light) | ✅ auto-rotate and auto-brightness, [`drivers/pipasensors`](drivers/pipasensors) |
| CPU frequency scaling, system cache | ✅ own governor [`drivers/pipadvfs`](drivers/pipadvfs); the chip's 3 MB cache is switched on by [`drivers/pipallcc`](drivers/pipallcc) |
| Charging | ✅ up to 15 W (5 V 3 A) from a Type-C 3 A charger, never more than a USB-PD source or hub allows. A long 15 W charge from an empty battery is untested |
| Modern standby | 🚧 sleeps and wakes. About 0.45 W measured over a night and over 5 hours with the cover closed, Wi-Fi and Bluetooth chips switched off. The whole chip does not reach its deepest sleep yet. See [`docs/STANDBY.md`](docs/STANDBY.md) |
| Charging above 15 W (USB-PD / charge pump), official keyboard on the pin connector | ⏳ not working |
| **Ubuntu 26.04 dual boot** | ✅ GRUB menu on the ESP (no PC needed to switch), GPU-accelerated Linux, Wi-Fi, Bluetooth, speakers. See [`docs/LINUX_DUALBOOT.md`](docs/LINUX_DUALBOOT.md) |

Details: [`docs/STATUS_LOG.md`](docs/STATUS_LOG.md) · PEP debugging: [`docs/PEP_FINDINGS.md`](docs/PEP_FINDINGS.md) · Plan: [`docs/ROADMAP.md`](docs/ROADMAP.md) · UEFI build: [`uefi/BUILD.md`](uefi/BUILD.md)

### GPU history
The tablet runs the Adreno 650 port in [`gpu/a650/`](gpu/a650) since late December. Before that:

The Kona BSP Adreno driver is an 8cx/SM8180 build and needs many fixes for SM8250/A650.
Binary patches to Qualcomm drivers are kept **local only** (not redistributable); the findings are public:
- ACPI GPU0 `_CRS` used SM8180 addresses (0x2Cxxxxx); A650 is at 0x3D00000/0x3D60000/0x3D90000, and its RSCC is at 0x3DE0000 (not GMU+0x2D000 as on A640).
- qcsmmu must not write SMMU page index 0xFF; PIL/SCM/trustlet waits are bypassed (pipa has no VBS/hypervisor).
- GMU: A650 model path forced, PDC enabled as Linux does (`pdc_in_aop`), GMU firmware from linux-firmware `a650_gmu.bin`, chipid 0x06050200 in HFI_SFR_ADDR → FW_INIT_RESULT 0x100, HFI up.
- The driver's bus-bandwidth table comes from the PEP's BCM interface (GFX3D→GFX3D_CFG / EBI1); the PEP answers these with the BCMs Linux uses ([16a45cd](https://github.com/nishant713/woa-pipa-v2/commit/16a45cd)).
- Since then (2026-11-29 → 12-06): engine start, SQE, ME_INIT and zap load/authentication all work. The zap then hangs in its first idle wait. The full analysis is in [`docs/GPU_FINDINGS.md`](docs/GPU_FINDINGS.md). Paused.
- 2026-12-08 → 12-11: switched to the elish-based stack, which drives the desktop on the Adreno smoothly, in every orientation ([`docs/GPU_ELISH_PORT.md`](docs/GPU_ELISH_PORT.md)). Now replaced.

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
| `drivers/` | Own drivers: touch, backlight, battery, charging (`pipachg`), CPU governor (`pipadvfs`), Bluetooth and power/SMMU helper (`pipapwr`), Bluetooth probe (`pipabt`), GPU power helper (`pipagpu`), speakers (`pipa-audio`), flashlight (`pipatorch`), cameras (`pipacamks`; `pipacam` is the older front camera only), USB-C port (`pipausbc`, `pipausbsw`), magnetic cover (`pipalid`), side buttons (`pipabtn`), system cache (`pipallcc`), device names (`pipanull`), sensors (`pipasensors`) |
| `gpu/a650/` | Adreno 650 driver patches (up to 1.0.0.133) and build files for Direct3D 11/12, Vulkan and OpenGL (AGPL-3.0) |
| `tools/hw/` | Small test drivers for clocks, rails, sleep states, PCIe and the Wi-Fi/Bluetooth chip |
| `uefi/qtimer/` | Scripts that add an always-on timer entry (CSRT) to a Mu image |
| `tools/gpu_probe/` | D3D11 / ANGLE / Electron probes used to debug apps on the GPU |
| `debug/windbg/` | WinDbg scripts from the early qcpep debugging (see PEP_FINDINGS) |
| `debug/*.py` | capstone helpers used to disassemble qcpep8250.sys |

## Windows-side tooling (`scripts/windows/`)
Expects: `C:\platform-tools\adb.exe` / `fastboot.exe`, the scripts in a folder `claude\` inside a
workspace that also holds `install_pro.wim` (Win11 ARM64 22621) and `kona_bsp\Drivers` (Kona BSP copy).
UEFI images are not in this repository: build your own (see `uefi/BUILD.md`) or take the one from the installer releases.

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
- Project Silicium (Mu-Silicium, Silicium-ACPI), Microsoft Project Mu, WOA-Project (Kona BSP, Qualcomm reference ACPI and
  definitions), Project Aloha, and the original XDA pipa Windows guide authors.
- [NikkaGames/QualcommPEP](https://github.com/NikkaGames/QualcommPEP): base of the power driver.
- [JopangJovan/windows_oem_xiaomi_umi](https://github.com/JopangJovan/windows_oem_xiaomi_umi) and
  [SharkyWoA](https://github.com/SharkyWoA): GPU driver stack. Mesa (Turnip, Zink), DXVK and vkd3d-proton: graphics APIs.
- lgs3137 (`windows_oem_xiaomi_elish`): audio driver base. hhdy (`matepad11-dby-w09-woa-drivers`): sensor and video decoder drivers.
- [pipa-mainline](https://github.com/pipa-mainline): Linux on pipa, touch reference and firmware.
