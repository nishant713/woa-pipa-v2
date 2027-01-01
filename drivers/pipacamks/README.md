# pipacamks: back and front camera of the Xiaomi Pad 6

AVStream driver with two cameras (OV13B10 back, hi846 front), NV12 and YUY2, 640x480 to 1920x1080 at 30 fps.
Built from `qccamavs8250` of [windows_oem_xiaomi_umi](https://github.com/JopangJovan/windows_oem_xiaomi_umi) (BSD-2-Clause-Patent) with our own hardware part.

**Licence: GPL-2.0 for the driver as a whole**, because `ov13b10_tables.h` and `hi846_tables.h` hold register tables from the Linux drivers
`ov13b10.c` and `hi846.c`. The parts from umi stay available under BSD-2-Clause-Patent (`CAMERA-BSD-2-Clause-Patent.txt`).

The device node is `ROOT\PIPACAMKS`. The raw pictures are turned into colour on the processor.
Open: autofocus (the motor's supply is refused), lens shading and colours, programs that need picture time stamps of a DirectShow clock.
