/*
 * pipacam_ioctl.h - user-mode interface of pipacam.sys (Claude, 14 Dec 2026).
 * Device: \\.\PipaCam  (any user may open it).
 *
 *   IOCTL_PIPACAM_START      in: PIPACAM_CTRL (optional)  - power the front camera and stream continuously
 *   IOCTL_PIPACAM_STOP       -                            - stop streaming, power the camera off
 *   IOCTL_PIPACAM_SET_CTRL   in: PIPACAM_CTRL             - exposure / gains, applied at the next frame
 *   IOCTL_PIPACAM_GET_FRAME  in: ULONG last_seq           - waits up to 250 ms for a frame newer than last_seq
 *                            out: PIPACAM_FRAME_HDR + RAW10 data (MIPI packed, bpl bytes per line)
 *   IOCTL_PIPACAM_GET_STATUS out: PIPACAM_STATUS
 *
 * Streaming stops by itself when the handle is closed or nobody asked for a frame for 5 s.
 * Sensor: SK Hynix hi846, 1632x1224 RAW10, Bayer GBRG, image arrives upside down + mirrored
 * (front camera: a vertical flip gives the true image).
 */
#pragma once

#define PIPACAM_DEVICE_TYPE     0x8C01
#define PIPACAM_CTL(fn, m)      CTL_CODE(PIPACAM_DEVICE_TYPE, (fn), (m), FILE_ANY_ACCESS)

#define IOCTL_PIPACAM_START      PIPACAM_CTL(0x800, METHOD_BUFFERED)
#define IOCTL_PIPACAM_STOP       PIPACAM_CTL(0x801, METHOD_BUFFERED)
#define IOCTL_PIPACAM_SET_CTRL   PIPACAM_CTL(0x802, METHOD_BUFFERED)
#define IOCTL_PIPACAM_GET_FRAME  PIPACAM_CTL(0x803, METHOD_OUT_DIRECT)
#define IOCTL_PIPACAM_GET_STATUS PIPACAM_CTL(0x804, METHOD_BUFFERED)

#define PIPACAM_IF_VERSION      1u

/* exposure in sensor lines (6 .. 65529; one line = 1/(30*2526) s at the 30 fps frame length 2526,
 * longer exposures stretch the frame), analog gain 0..240 (gain = 1 + val/16), digital gain
 * 512..8191 (512 = 1x).  A field of 0xFFFFFFFF leaves that setting unchanged. */
typedef struct _PIPACAM_CTRL {
    unsigned long exposure_lines;
    unsigned long analog_gain;
    unsigned long digital_gain;
    unsigned long reserved;
} PIPACAM_CTRL;

#define PIPACAM_KEEP            0xFFFFFFFFu

typedef struct _PIPACAM_FRAME_HDR {
    unsigned long version;          /* PIPACAM_IF_VERSION */
    unsigned long seq;              /* 1, 2, 3 ... */
    unsigned long width, height;    /* 1632 x 1224 */
    unsigned long bpl;              /* bytes per line (2048) */
    unsigned long bytes;            /* data bytes after the header */
    unsigned long long qpc_time;    /* KeQueryPerformanceCounter at frame done */
    unsigned long exposure_lines, analog_gain, digital_gain;
    unsigned long reserved[5];
} PIPACAM_FRAME_HDR;

#define PIPACAM_STATE_IDLE      0u
#define PIPACAM_STATE_STARTING  1u
#define PIPACAM_STATE_STREAMING 2u
#define PIPACAM_STATE_STOPPING  3u
#define PIPACAM_STATE_FAILED    4u

typedef struct _PIPACAM_STATUS {
    unsigned long version;
    unsigned long state;            /* PIPACAM_STATE_* */
    unsigned long frames;           /* frames delivered since start */
    unsigned long drops;            /* frames done while the copy was still busy / out of order */
    unsigned long csid_errors;      /* CSID rx error irqs seen */
    unsigned long fps_x10;          /* measured over the last second */
    unsigned long exposure_lines, analog_gain, digital_gain;
    unsigned long last_error;       /* NTSTATUS of a failed start */
    char          message[128];     /* last state message */
} PIPACAM_STATUS;
