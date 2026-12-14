# Front camera on Windows (pipa) — 13–14 Dec 2026

**Status:** the front camera (SK Hynix hi846) works in Windows. It streams live, auto exposure and white balance work, it can
take photos, and Windows apps see it as the **"pipa front camera"** webcam: browsers work, and so does anything that uses
Media Foundation through the Windows Frame Server.

The Windows Camera app and the Settings > Cameras preview do not work yet: `0xA00F429F WindowShowFailed (0x887A0004)`.
Both create a Direct3D 11 device with video support on the default adapter. That is our Adreno, whose UMD has no D3D11
video DDI and refuses processes that are not on its allow-list, and these two apps do not fall back to WARP.
That is GPU work (see [`GPU_ELISH_PORT.md`](GPU_ELISH_PORT.md)), not camera work.

The rear camera has not been started yet (its L3C rail is off).

## Hardware path
```
hi846 (CCI1, addr 0x20, 2 MIPI lanes, 1632x1224 RAW10 GBRG)
  -> CSIPHY4 (0x0AC72000)  -> CSID2 RDI0 -> VFE-lite0 write master -> RAM (ping-pong buffers)
```
- Power: titan_top GDSC + camcc clocks at XO, PEP votes LDO1_C 1.8 V and LDO2_C 1.2 V (through our QualcommPEP port),
  gpio84 = VANA enable, gpio97 = MCLK3, gpio109 = reset, gpio107/108 = CCI1 SDA/SCL.
- **The front sensor is on CSIPHY4, not CSIPHY3.** The stock pipa dtbo (`cam-sensor@1`, `csiphy-sd-index = 4`) says so.
  With CSIPHY3 the sensor streamed (0x0A00=1) but the PHY never saw a lane. The settings for CSIPHY4:
  - camcc csi4phytimer RCGR 0x6080 / CBCR 0x6098, csiphy4 CBCR 0x609C;
  - CSID2 RX_CFG0: lanes-1, lane assign 0x10 << 4, phy_num_sel 4 << 20.
- Frame format: RAW10 MIPI-packed (4 pixels in 5 bytes), 2048 bytes per line, black level 64. Bayer GBRG
  (row 0: G B, row 1: R G).
- Orientation: the sensor image is upside down and mirrored. A **vertical flip gives the true image**; rotating 180°
  gives the selfie (mirror) view.
- hi846 controls (as in Linux `hi846.c`):
  - frame length 0x0006 (2526 lines = 30 fps);
  - exposure 0x0074 (16-bit, lines);
  - analog gain 0x0077 (0..240, gain = 1 + v/16);
  - digital gain 0x0078..0x007F (Gr/Gb/R/B, 512 = 1x);
  - grouped parameter hold 0x0046.

  The first frames were almost black: exposure was already at the 30 fps maximum but the analog gain was 1x.
- The SMMU currently uses a bypass setup for the camera stream IDs (SID 0x801 had no free writable SMR slot). That
  works, but a proper context bank is still to do.

## Software (in [`drivers/pipacam`](../drivers/pipacam))
| Part | What it does |
|---|---|
| `pipacam.sys` (KMDF, non-PnP) | Bring-up and streaming. With registry `Parameters\Stage = 3` it does nothing at boot and opens `\\.\PipaCam` (any user may open it; [`pipacam_ioctl.h`](../drivers/pipacam/pipacam_ioctl.h)): START / STOP / SET_CTRL / GET_FRAME / GET_STATUS. A streaming thread polls the VFE bus status about every 1 ms (no camera IRQ wired yet) and copies each finished frame into a cached buffer. Exposure and gains are applied by that thread only. Streaming stops when the handle that started it closes, or after 5 s without a GET_FRAME. `Stage = 2` is the old one-frame self-test at boot. |
| `viewer/pipacam_view.exe` | Live view: half-resolution debayer, auto exposure (exposure first, then analog, then digital gain), gray-world white balance, sRGB gamma. S saves a full-resolution BMP (+ the raw frame) to `Pictures\pipacam`. |
| `vcam/pipavcam.dll` + `pipavcam_setup.exe` | Windows 11 virtual camera (`MFCreateVirtualCamera`, system lifetime, all users): a Media Foundation source that runs inside the Frame Server. It offers NV12 and RGB32 at 816x612 (default), 1632x1224 and 640x480, 30 fps. Log: `C:\ProgramData\pipacam\pipavcam.log`. |
| `tools/vcamtest.exe` | Opens "pipa front camera" the way apps do (MFEnumDeviceSources → ActivateObject → source reader), reads every media type, logs each step's HRESULT and saves sample frames. |

### What the Frame Server needed (found step by step from the source's own log, compared with [smourier/VCamSample](https://github.com/smourier/VCamSample))
1. The registered CLSID must create an **`IMFActivate`**, not the media source. Otherwise `IMFVirtualCamera::Start`
   fails with 0x80004002.
2. Activator attributes: `MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES = 1` and
   `MFT_TRANSFORM_CLSID_Attribute = <CLSID>`.
3. Source attribute `MF_DEVICEMFT_SENSORPROFILE_COLLECTION`: a Legacy profile with filter `((RES==;FRT<=30,1;SUT==))`.
4. **`IMFSampleAllocatorControl` with `MFSampleAllocatorUsage_UsesProvidedAllocator`**, and samples taken from the
   Frame Server's `IMFVideoSampleAllocator`. With `DoesNotAllocate`, the Frame Server shut the source down right after
   probing it. This was the decisive fix.
5. `IKsControl::KsProperty` with `KSPROPERTY_TYPE_SETSUPPORT` and `Set = GUID_NULL` is answered `S_OK` (empty list).
   Every other property returns `ERROR_SET_NOT_FOUND`.
6. The Frame Server runs as **LOCAL SERVICE** and the Frame Server Monitor as SYSTEM. The log folder needs write access
   for them (the setup runs `icacls`), and `\\.\PipaCam` allows read/write for Everyone.

Quick open/close sessions in the log (ActivateObject → privacy KsProperty → Shutdown, or the probe right after
installation) are normal. They are the Frame Server checking the device, not failures.

### Install / update
1. Copy `pipavcam.dll` to `C:\Windows\System32`.
2. Run `install_virtual_camera.cmd` (as administrator); `remove_virtual_camera.cmd` undoes it.

To replace the DLL while Windows runs, first run `net stop FrameServerMonitor` and `net stop FrameServer`: the
Frame Server keeps the old DLL loaded.

## Next
- Windows Camera app / Settings preview: needs D3D11 video support (or a WARP fallback for refused processes) in the
  GPU UMD.
- Camera interrupt instead of polling; a proper SMMU context bank; rear camera; mic.
