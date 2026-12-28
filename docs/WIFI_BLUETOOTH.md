# Wi-Fi and Bluetooth (QCA6390) on pipa: findings of 28 December 2026

## Bluetooth range: the antenna switch supply was off (fixed)
A mouse worked only within about 50 cm. The PMIC showed that **PM8150 LDO16 (L16A, 3.024 V, `vddasd`)** was set but
**not enabled** under Windows; the other four QCA6390 supplies were on. Stock Android and Linux list it as a chip supply.
Switching it on with [`tools/hw/btrail`](../tools/hw/btrail) (Mode 2) made the mouse work across the room at once.
It has to be switched on at every start (a start-up task for now, to be moved into `pipapwr`).

Also needed: **pipa's own** `htbtfw20.tlv` and `htnv20.bin` from its `bluetooth` partition. The generic linux-firmware
pair works but with a much shorter range. Always use the two files as a pair.

## Wi-Fi "code 10" on some starts: PCIe stream-id table never filled
On about 1 start in 15 the Qualcomm driver failed with code 10 (event 5006, "The version number is incorrect for this
driver"; that text is misleading). The driver's own trace shows the chip rejecting its first firmware image:
`MHIDownloadSBL: ERROR - image transfer failed`, `ERROR_CODE 0xef128100`.

**Cause.** The PCIe controller looks up which SMMU stream each request belongs to in a 256-word table (PARF + 0x2000).
It is SRAM without a reset value. Linux clears it and writes two entries (`qcom_pcie_config_sid_1_9_0` in
`pcie-qcom.c`); our UEFI and drivers never did, so it held **random data**, different after every power cycle of the link.

**Fix.** Clear the table, then entry `0x15` = `0x01000100` (bus 1, device 0 -> stream 0x1C01); entry `0` stays 0 (root
port -> 0x1C00). [`tools/hw/sidfix`](../tools/hw/sidfix) Mode 2 does this.
lgs3137's elish UEFI already does the same in its own `PcieInitDxe`
([windows_oem_xiaomi_elish](https://github.com/lgs3137/windows_oem_xiaomi_elish)), with an identical entry; we found it independently and only then saw theirs.

**Evidence** (chip switched off and on again each round):

| | First tries that worked | Retries after a failure |
|---|---|---|
| Without the fix | 68 of 75 | 0 of 9 |
| With the fix | 40 of 40 | 1 of 1, without a restart |

Not explained yet: why a failure without the fix repeats on every retry although the table changes each time.
**Still to do:** build it into the UEFI's `PcieInitDxe` (before Windows starts the Wi-Fi driver).

What it was not: the firmware file, the chip's state (switching both halves off did not help), the driver's buffer,
CPU cache attributes (tested with write-back, inner-shareable attributes: same failure rate).

### Tracing the Qualcomm Wi-Fi driver
It logs to ETW provider `{bb6f5b93-635c-47be-816f-e895e77064a8}` (all keywords, level 255):
`logman create trace wl -p {bb6f5b93-635c-47be-816f-e895e77064a8} 0xffffffffffffffff 0xff -o wl.etl -ets`.
`strings wl.etl` is readable.

## Switching the Wi-Fi chip off and on without a restart
[`tools/hw/wlpwr`](../tools/hw/wlpwr) does it. The step that matters is a pulse on `GCC_PCIE_0_LINK_DOWN_BCR` (0x16C014)
after power-up; restarting link training alone leaves the controller stuck, and a full `GCC_PCIE_0_BCR` reset makes
its registers read `ffffffff`. Fill the stream-id table afterwards. Never enable the root port while the chip has no power.
Saves about 30 mA in standby, see [`STANDBY.md`](STANDBY.md); not yet used automatically.
