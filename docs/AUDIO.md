# Speakers on Windows (pipa) — 11–13 Dec 2026

**Status:** all four speakers play in Windows: "Xiaomi Pad 6 speakers", volume keys and Quick Settings volume work.
- The left pair is clean up to 100 %. The right pair crackles above about 68 % (calibration still open).
- The overall level is below Android's.
- The microphone is not done yet.

The driver ([`drivers/pipa-audio`](../drivers/pipa-audio)) is based on **lgs3137's elish (Mi Pad 5 Pro) audio driver**
from [windows_oem_xiaomi_elish](https://github.com/lgs3137/windows_oem_xiaomi_elish), BSD-2-Clause-Patent. The pipa
changes are marked in the source. Firmware (ADSP `adsp.mdt/.bNN`, Awinic `aw88230_2113_pipa.bin`) is not in this
repository: copy it from your own device.

## Path
```
WaveRT (portcls) -> APR/ASM -> ADM -> AFE TERTIARY_TDM_RX_0 (0x9020) -> 4x AW88261 amplifiers
ADSP loaded by PAS (SMC) from the driver; SMEM / SMP2P / GLINK / APR brought up by the driver itself
```
- **TDM:** 4 channels, 8 slots x 32 bit, slot mask 0x0F, slot map 0/4/8/12, sync mode 1, data delay 1,
  TER_TDM_IBIT 12.288 MHz (as Linux `sm8250-xiaomi-pipa`).
- **Amplifiers:** 4x AW88261 on a bit-banged I2C bus. The profile comes from the Awinic ACF file; its header offsets
  are at 0x38/0x3C (the first assumption was wrong). On top of the profile the driver sets:
  - SYSCTRL 0x3240;
  - I2SCTRL1 0x04E8;
  - I2SCTRL2 0x5000 | slot << 4 | slot;
  - I2SCTRL3 0x00F6.

  The right pair has a volume floor of 69.
- **Periodic silent SoC reset (~6 min after boot), root cause:** the elish `rpmh_rails()` writes its LCX/LMX vote
  straight into the apps RSC **DRV2 TCS0**, which the PEP's own RPMh client also uses. Skipping it (`flag_norails`)
  removed the resets: 3 h 35 min, then 25+ min of playback. The proper fix is to drop that raw TCS write or vote
  through the PEP.
- Driver flag files (in `System32\drivers\pipa-audio`):
  - `flag_norails` skips the raw RPMh vote;
  - `flag_noaudio` / `flag_adsponly` switch audio off or stop after starting the ADSP, for debugging;
  - per-amplifier mute flags were added in later builds.

## Open
- Right-pair crackle above about 68 % and the overall level. Later builds write all 57 profile registers instead of the
  Linux whitelist of 12; those builds are not in this repository yet.
- The proper RPMh vote, microphone (WCD9380), USB-C audio switching.
