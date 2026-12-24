# Sensors (auto-rotate, ambient light)

pipa port of `dby-sensors` from [hhdy/matepad11-dby-w09-woa-drivers](https://github.com/hhdy/matepad11-dby-w09-woa-drivers)
(Huawei MatePad 11, same SM8250), BSD-2-Clause-Patent. SLPI + FastRPC + QMI sensor client -> HID sensors.
You need your own tablet's SLPI firmware and sensor registry (from `persist`, copied read-only); neither is included.
Do not call PAS_SHUTDOWN when the SLPI has not been started (it hangs TrustZone on pipa).
