# pipa-audio — speakers (4x AW88261 via ADSP) for Windows on Xiaomi Pad 6

Based on **lgs3137's elish (Xiaomi Mi Pad 5 Pro) audio driver**,
[windows_oem_xiaomi_elish](https://github.com/lgs3137/windows_oem_xiaomi_elish), licensed BSD-2-Clause-Patent; this
directory keeps that licence. Changes for pipa (TERTIARY TDM RX, AW88261 profile/overrides, RPMh vote flag, logging)
are marked in the source. See [`docs/AUDIO.md`](../../docs/AUDIO.md).

Not included: firmware. You need the ADSP image (`adsp.mdt`, `adsp.b00`–`b18`) and the Awinic profile
(`aw88230_2113_pipa.bin`) from your own device's vendor partitions, in `System32\drivers\pipa-audio`.

This is build 0x0006 (11 Dec). Later builds with all 57 profile registers and per-amp mute flags exist on the
development PC and will follow.
