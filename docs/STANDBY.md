# Modern standby on pipa: state at 28 December 2026

Standby works and wakes reliably, but it still uses about **0.55-0.6 W** (roughly 130 mA at 4.4 V, Wi-Fi disconnected).
The goal is full chip sleep. This page lists what was measured, including what did not help.

## What works
- **Real CPU cluster sleep** (PEP in `pep/`): in one 152-minute run 292,163 sleeps ended on time and none failed to resume.
  It is still a one-shot trial: set `Services\<pep service>\Parameters\LpiTrial=5` before a restart; the PEP clears it.
- GPU off while the screen is off (`ScreenOffGpuOff`), scanout stopped, GPU governor and CPU governor quiet in standby.
- Touch firmware is watched and reloaded when it has crashed.

## Three things that made deep sleep work
1. Refusing an idle request makes Windows ask again at once (12 million refusals in 35 min). Choose a light or deep state per request instead.
2. The RSC's own "TCS complete" interrupt (37) ended every deep sleep after 1-2 ms. It is muted while asleep.
3. The wake time must come from the always-on timer.

## Measured (charging stopped, Wi-Fi disconnected)
| Change | Effect |
|---|---|
| Real cluster sleep, 64,955 sleeps in the run | none measurable (132 mA against 126-130) |
| cx and mx rails two steps lower while asleep, 20 clocks off, bus votes 0 | about 4 mA |
| UFS auto-hibernate, touch chip sleep, display bias off, display controller clocks off | none measurable |
| **Wi-Fi half of the QCA6390 powered off** | **about 30 mA** |
| **Bluetooth half off as well** | **about 10 mA more** (132 -> 92 mA in total) |

Disabling the Wi-Fi adapter in Windows does **not** power the chip down. Drain differs by about 10 mA from boot to boot,
so compare only within one boot. Most rows are single runs.

Do not use `ScreenOffGatesMdpClocks=1`: it saved nothing and the one wake attempt with it failed.

## Open
- Switching the Wi-Fi chip off in standby waits for a fix of Wi-Fi code 10 (see [`WIFI_BLUETOOTH.md`](WIFI_BLUETOOTH.md)).
- Windows never requests the whole-system low-power state; the chip's own sleep counters (aosd, cxsd, ddr) stay at 0.
- USB and PCIe are not managed by the PEP, so their clocks stay on.
