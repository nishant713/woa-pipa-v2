# Low-level test drivers for pipa (SM8250)

Small kernel drivers used to find out what the hardware really does. Each one starts on demand, reads or changes a
few named registers, writes a log to `C:\Windows\pipa-*.log` and (unless noted) unloads itself by failing
`DriverEntry`, so `sc start` reporting **error 31 is normal**. They need test signing.

> ⚠️ Every address here is for SM8250 / pipa. Reading a block that is not powered can freeze the tablet, and the
> tools marked "writes" change hardware state until the next restart. Read the source before you run one.

Build: `WDK=<folder with inc/ and lib/> bash <tool>/build.sh` (clang-cl + lld-link 18 on Linux).
Settings are DWORDs in `HKLM\SYSTEM\CurrentControlSet\Services\<tool>\Parameters`.

| Tool | Does | Writes? |
|---|---|---|
| `btrail` | QCA6390 supplies. Mode 1: what the PMICs really output. Mode 2: switch **L16A** (antenna switch supply) on, 3: off. This fixes the Bluetooth range | L16A vote only |
| `wlpwr` | Switches the Wi-Fi chip off (2) and on again (3) with a full PCIe bring-up, without a restart. Disable the adapter and the root port first, and only enable them again if `Result` is 3 | yes |
| `sidfix` | PCIe stream-id table (PARF 0x2000). Mode 1 look, 2 fill it like Linux | that table |
| `smmuattr` | Memory attributes of the Wi-Fi SMMU context bank (experiment) | one register |
| `wlfail` | Snapshot of the PCIe host side for Wi-Fi code 10 | no |
| `pinset` | Drives WLAN_EN, BT_EN and the display bias pins | four pins |
| `rpmhrd` | Live RPMh state: rails, bus votes, regulators (`Short=1` or `Rails=1`; **do not run it without one of them**) | no (uses a spare TCS) |
| `platrd`, `sleeprd`, `rscstat`, `smemstat`, `pscistat` | Clocks and power domains, sleep timers, RSC state, SMEM sleep counters, PSCI counters | no |
| `cpupd` | Shows with a marker whether idle really powers a core down | per-core marker |
| `psciosi` | Queries the PSCI suspend mode; one-shot OS-initiated mode (not needed in the end) | optional |
| `ufsah8` | UFS auto-hibernate timer (no measurable saving) | one register |
| `kpsswd`, `pipawd` | Watchdog safety nets for sleep tests. **Not proven to reset the tablet** | watchdog |
| `dbgcap` | Stays loaded: writes the PEP's debug prints to a file without a kernel debugger | no |
