# Ubuntu 26.04 next to Windows on pipa (no PC needed to switch)

Mu-Silicium boots the fallback `\EFI\Boot\bootaa64.efi`. That file is replaced by **GRUB 2.12 (arm64-efi)** with
a graphical menu offering **Windows 11 / Ubuntu 26.04 / Reboot / Power off**. Volume keys move the selection and the
power key selects. The menu remembers the last choice. Mu itself is still started with `fastboot boot`; nothing is flashed.

## Boot menu (`linux/bootmenu/`)
- Lives in `\EFI\pipaboot\` on the ESP: `grubaa64.efi` (built with `grub-mkimage`, prefix `/EFI/pipaboot`;
  modules gfxmenu, png, loadenv, regexp, memrw, fdt), `grub.cfg`, `Image`, `pipa.dtb`, theme and fonts.
- Installed or removed from Windows in Mass Storage mode with `scripts/windows/install_bootmenu.ps1` (`-Remove`
  restores). The original Windows loader is kept as `\EFI\Boot\bootaa64.efi.windows`.
- `set gfxterm_font="DejaVu Sans Regular 40"` is needed. Otherwise gfxterm picks the 110 px font and falls back to
  the text menu ("glyphs too large").
- **Wi-Fi fix:** Mu leaves the QCA6390 powered with the PCIe link up, and Linux 6.12 cannot recover the link once its
  power sequencer takes over. The Ubuntu entry drives `WLAN_EN` (TLMM GPIO 20) low first:
  `write_dword 0x0F914004 0; write_dword 0x0F914000 0x200`.
- The kernel cmdline adds `acpi=off efi=noruntime`. Because of that the clock shows 1970 until NTP syncs.

## Ubuntu 26.04 (`linux/tools/build_2604.sh`)
- Built with debootstrap (resolute) from the earlier 25.04 install, keeping that install's pipa kernel, modules and
  firmware. Adds the Mozilla Firefox .deb, NetworkManager, bluez, rmtfs, tqftpserv and pd-mapper.
- The old 25.04 partition was later merged into 26.04 from inside the running system (`linux/tools/merge_old_ubuntu.sh`:
  sfdisk delete + `-N ',+'`, `partx -u`, online `resize2fs`).
  **Windows and Linux number these GPT entries differently**, so identify partitions by PARTUUID.
- **GPU:** works (`FD650`, Accelerated: yes).

### Bluetooth: needs a BD address
The QCA6390 only has the NVM placeholder address, so `hci0` stays *unconfigured* and GNOME cannot turn Bluetooth on.
Running `btmgmt public-addr` from a systemd service hangs because there is no tty. The clean fix is a
`local-bd-address` property in the device tree, which hci_qca applies itself:

```
fdtput -t bx pipa.dtb /soc@0/geniqup@9c0000/serial@998000/bluetooth local-bd-address 22 68 69 cf 9b fc
```
(Little-endian, so this is FC:9B:CF:69:68:22. Use your own address.)

### Speakers: UCM profile + 16-bit
- Card `sm8250 - Xiaomi Pad 6` (long name `Xiaomi-Pad6-pipa-M82`). Without a UCM profile the kernel logs
  *"no backend DAIs enabled for MultiMedia1"* and GNOME shows *Dummy Output*.
- `linux/ucm2/` routes `MultiMedia1 → TERT_TDM_RX_0` (four AW88261 amps). Copy it to `/usr/share/alsa/ucm2/`.
- PipeWire must use **S16LE**: `linux/wireplumber-51-pipa-speakers.conf`. With 24/32-bit samples the speakers
  are almost silent.
- Open: at 100% the speakers distort. The AW88261 `PCM Playback Volume-chN` (0–720, attenuation in 1/8 dB) is
  being evaluated as a fixed cap.

### Look
- `linux/tools/mac_look.sh` installs vinceliuice's MacTahoe GTK/Shell/icon/cursor themes, the Inter font and a bottom
  dock. `undo` reverts.
