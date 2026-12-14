# GPU probes (apps on the Adreno)

| File | What it shows |
|---|---|
| `d3d11caps.c` | What a D3D11 app sees on the adapter: feature level, CheckFormatSupport/2 for the formats ANGLE + Skia use, threading/options blocks, MSAA, and whether the shared-texture kinds Chromium creates can be made. Writes `C:\elish\d3d11caps.txt` (sets `ELISH_UMD=1` / `ELISH_TRACE=1` itself). |
| `angletest.c` | Loads a stand-alone ANGLE (`libEGL.dll` / `libGLESv2.dll`) on the D3D11 backend and checks RGBA8/BGRA8 framebuffers. Edge 159 links ANGLE statically, so it needs an ANGLE build of its own. |
| `electron_app/`, `run_electron_gpu.cmd` | Runs Electron (same Chromium GPU stack as Edge) 3 times (default / no DirectComposition / validating decoder) and records `app.getGPUInfo('complete')`, feature status and GPU-process crashes to `C:\elish\electron_gpu_*.json`. Electron itself (`electron-v45.7.0-win32-arm64.zip`) is downloaded separately. |

Build: `zig cc -target aarch64-windows-gnu -O2 d3d11caps.c -ld3d11 -ldxgi -luser32`.
