# pipacam — front camera (hi846) for Windows on Xiaomi Pad 6

See [`docs/CAMERA.md`](../../docs/CAMERA.md) for the hardware path, the findings and how to install.

| Path | |
|---|---|
| `pipacam.c`, `camss_stage2.c`, `pipacam_common.h`, `hi846_tables.h` | KMDF driver: power, clocks, CCI, CSIPHY4 / CSID2 / VFE-lite0, boot self-test (Stage 2) and streaming for user mode (Stage 3, `\\.\PipaCam`) |
| `pipacam_ioctl.h` | User-mode interface (START / STOP / SET_CTRL / GET_FRAME / GET_STATUS) |
| `viewer/pipacam_view.c` | Live view + photos |
| `vcam/pipavcam.cpp`, `vcam/pipavcam_setup.cpp`, `*.cmd` | Windows 11 virtual camera "pipa front camera" (Media Foundation source for the Frame Server) |
| `tools/vcamtest.cpp` | Opens the virtual camera like an app and logs every step |
| `build.sh` | Cross-build of the driver with clang-cl / lld-link + WDK 10.0.26100 headers and KMDF 1.33 (the tools/DLLs build with `zig c++ -target aarch64-windows-gnu`) |

The first bring-up (Stage 1/2 probe, hi846 tables, TPG path) was written by Gemini; CSIPHY4, streaming, the viewer and
the virtual camera by Claude. Registry: `HKLM\SYSTEM\CurrentControlSet\Services\pipacam\Parameters\Stage` (3 = stream on
demand). Flag files in `System32\drivers\pipa-cam` (`flag_off`, `flag_stage1`, `flag_tpg`, `flag_nosmmu`).
