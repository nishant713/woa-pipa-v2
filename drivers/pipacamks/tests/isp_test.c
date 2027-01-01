/* host test of isp.h (aarch64, qemu): artificial scene -> RAW10 as the sensor would send it -> NV12. usage: isp_test rear|front W H in.rgb out.nv12
 * in.rgb: sensor-size 8 bit RGB, upright */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
typedef uint32_t ULONG; typedef int32_t LONG; typedef uint8_t UCHAR, BOOLEAN; typedef uint16_t USHORT; typedef int16_t SHORT; typedef int64_t LONG64, LONGLONG; typedef uint64_t ULONG64, ULONGLONG; typedef size_t SIZE_T; typedef int NTSTATUS; typedef void *PVOID, *HANDLE; typedef int KEVENT; typedef int *PETHREAD; typedef int OBJECT_ATTRIBUTES;
#define TRUE 1
#define FALSE 0
#define __forceinline inline
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define __dsb(x) __asm__ volatile("dsb sy")
#define InterlockedExchangeAdd(p, v) __sync_fetch_and_add(p, v)
#define KeSetPriorityThread(a, b)
#define KeGetCurrentThread() 0
#define KeWaitForSingleObject(a, b, c, d, e)
#define KeSetEvent(a, b, c)
#define PsTerminateSystemThread(a)
#define ObDereferenceObject(a)
#define InitializeObjectAttributes(a, b, c, d, e)
#define KeInitializeEvent(a, b, c)
#define NT_SUCCESS(s) ((s) >= 0)
#define PsCreateSystemThread(a, ...) ((void)band_thread, -1)
#define ObReferenceObjectByHandle(...)
#define ZwClose(a)
#define STATUS_SUCCESS 0
#define LINE_STRIDE(w) (((w) * 10u / 8u + 15u) & ~15u)
#include "../tuning.h"
#include "sensor_gen.h"
#include "../isp.h"
int main(int c, char **v)
{
    const struct sensor *sn = !strcmp(v[1], "rear") ? &sensor_rear : &sensor_front;
    ULONG w = atoi(v[2]), h = atoi(v[3]), W = sn->width, H = sn->height, st = LINE_STRIDE(W);
    uint8_t *rgb = malloc(W * H * 3), *raw = calloc(st, H + 1), *out = malloc(w * h * 3 / 2);
    FILE *f = fopen(v[4], "rb"); if (fread(rgb, 3, W * H, f) != W * H) return 1; fclose(f);
    for (ULONG y = 0; y < H; y++) for (ULONG x = 0; x < W; x++) {
        ULONG sy = sn->flip_v ? H - 1 - y : y, sx = sn->flip_h ? W - 1 - x : x; /* where the scene falls on the sensor */
        int col = (y & 1) == sn->red_y && (x & 1) == sn->red_x ? 0 : (y & 1) != sn->red_y && (x & 1) != sn->red_x ? 2 : 1;
        double l = rgb[(sy * W + sx) * 3 + col] / 255.0; l *= l; int val = 64 + (int)(l * 850 * (col == 0 ? .55 : col == 2 ? .6 : 1));
        raw[y * st + x / 4 * 5 + x % 4] = val >> 2; raw[y * st + x / 4 * 5 + 4] |= (val & 3) << (2 * (x % 4));
    }
    struct isp *p = calloc(1, sizeof *p); isp_start(p, sn, w, h, c > 6 ? atoi(v[6]) : 0); ULONG lines, gain; p->total = 30000ull * 256; exposure_split(p, &lines, &gain); p->wb_r = 465; p->wb_b = 427; color_matrix(p);
    clock_t t = clock(); convert(p, raw, out); printf("%s: %.0f ms in qemu, one thread\n", v[1], (clock() - t) * 1e3 / CLOCKS_PER_SEC);
    f = fopen(v[5], "wb"); fwrite(out, 1, w * h * 3 / 2, f); return 0;
}
