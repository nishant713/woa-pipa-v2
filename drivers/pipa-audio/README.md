# pipa-audio — speakers (4x AW88261 via ADSP) for Windows on Xiaomi Pad 6

Based on **lgs3137's elish (Xiaomi Mi Pad 5 Pro) audio driver**,
[windows_oem_xiaomi_elish](https://github.com/lgs3137/windows_oem_xiaomi_elish), licensed BSD-2-Clause-Patent; this
directory keeps that licence. Changes for pipa (TERTIARY TDM RX, AW88261 profile/overrides, RPMh vote flag, logging)
are marked in the source. See [`docs/AUDIO.md`](../../docs/AUDIO.md).

Not included: firmware. You need the ADSP image (`adsp.mdt`, `adsp.b00`–`b18`) and the Awinic profile
(`aw88230_2113_pipa.bin`) from your own device's vendor partitions, in `System32\drivers\pipa-audio`.

Flags are files in `System32\drivers\pipa-audio`; each counts as on when it is not empty:
- `flag_mic`: main microphone, powered only while an app records.
- `flag_tv`: second output "TV", sound over HDMI / DisplayPort (`src/pipa_dpaudio.c`). Needs GPU driver 1.0.0.127 or newer, which
  reports when the TV's audio clock runs. Tested with one hub and one TV.
- `flag_norails`: no direct LCX/LMX vote. Set it; the vote restarts the tablet after some minutes.
- `flag_dspby`: amplifier DSP bypassed, as on the author's tablet.
