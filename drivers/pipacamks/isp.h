/*
 * Raw frames to NV12, automatic exposure, white balance and focus. Included by pipacamks.c. From
 * windows_oem_xiaomi_umi (BSD-2-Clause-Patent); for pipa: flips, and a color for every sensor pixel (front camera). One output pixel per 2x2
 * color cell: black level, lens shading, white balance, color matrix for the light's color temperature, tone curve
 * (matrices, shading grids and curves: the phone's own tuning files, tuning.h), noise reduction over time. Six threads
 * share a frame. Exposure: always 30 frames per second; shutter in steps of 10 ms against 50 Hz flicker, then ISO
 * (sensor gain), then digital gain.
 */
#include "pixels.h"
#define WORKERS 6
#define CHUNK 16 /* lines a thread takes at a time: fast and slow cores each do what they can */
#define BLACK 64
#define MAX_W 1920
#define MAX_H 1080
#define MAX_PIXELS (1920 * 1088) /* 1088 wide when the picture is turned: lines are done 16 pixels at a time */
#define MAX_RAW 4880 /* widest sensor line, rounded up */
#define LSC_N (MAX_W / 16 + 2) /* shading gain points, either way round */
#define FRAME_US 33333u
#define FLICKER_US 10000u /* light from 50 Hz mains */
#define GAIN_1X 256u
#define DIGITAL_MAX (8u * 256u)

struct statistics {
    LONG64 all[3], neutral[3]; /* signed: noise around black goes both ways */
    ULONG64 contrast, light;
    ULONG n_all, n_neutral, clipped, n_pixels;
};
struct band {
    struct isp *isp;
    PETHREAD thread;
    KEVENT go, done;
    struct statistics s;
    LONG have[2];                 /* full resolution: which sensor lines rgbs[] holds */
    USHORT padded[8][MAX_RAW + 16]; /* unpacked sensor lines, by line number modulo 8 */
    LONG padded_line[8];
    SHORT rgbs[2][3][MAX_RAW / 2];
    /* one line at each stage */
    USHORT unpacked[2][MAX_RAW];
    SHORT bin[3][MAX_RAW / 2];
    SHORT in[3][MAX_W];
    int shade[3][MAX_W / 16 + 1];
    USHORT linear[3][MAX_W];
    UCHAR rgb[3][MAX_W];
};
struct isp {
    const struct sensor *sn;
    ULONG out_w, out_h;     /* of the frames handed out */
    ULONG turn;             /* 0, 90, 180, 270: makes the picture upright on the screen */
    ULONG width, height;    /* of the picture before a turn by 90 or 270 */
    BOOLEAN full, flip_v, flip_h, second;
    ULONG first_x, span;    /* full resolution: the sensor columns that are needed */
    ULONG crop_w, crop_h;   /* part of the binned sensor it shows */
    const UCHAR *raw;
    UCHAR *out;
    BOOLEAN quit, have_previous;
    volatile LONG next_line;
    ULONG saturation;       /* 1.0 = 256, less at high ISO */
    ULONG wb_r, wb_b;       /* white balance, 1.0 = 256 */
    ULONG digital;          /* 1.0 = 256 */
    int m[9];               /* color matrix, Q10 */
    ULONG nr_limit, nr_new, nr_motion; /* noise reduction, see pixels_blend() */
    ULONG64 total;          /* exposure: microseconds times sensor and digital gain (256 = 1x) */
    USHORT column[MAX_W];
    UCHAR column_part[MAX_W];   /* full resolution: share of the next column, 1/256 */
    USHORT lsc[3][LSC_N][LSC_N]; /* Q10 gain every 16 output pixels */
    UCHAR previous[MAX_PIXELS * 3 / 2];
    UCHAR upright[MAX_PIXELS * 3 / 2]; /* before the turn */
    UCHAR nv12[MAX_PIXELS * 3 / 2];    /* the finished picture, when the reader wants YUY2 */
    UCHAR *target;
    struct band band[WORKERS];
};

static void invalidate(const UCHAR *p, SIZE_T len)
{
    for (SIZE_T i = 0; i < len + 63; i += 64)
        __asm__ volatile("dc civac, %0" :: "r"(p + i) : "memory");
}

static __forceinline int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

/* colors of sensor line sy at full resolution, kept for the next output line */
static ULONG sensor_line(struct band *bd, LONG sy, ULONG keep)
{
    struct isp *p = bd->isp;
    const struct sensor *sn = p->sn;
    LONG height = (LONG)sn->height, width = (LONG)p->span;
    SIZE_T bytes = p->span / 4 * 5;
    const USHORT *l[5];
    if (bd->have[0] == sy)
        return 0;
    if (bd->have[1] == sy)
        return 1;
    ULONG slot = keep == 0 ? 1 : 0;
    for (LONG i = 0; i < 5; i++) {
        LONG at = sy + i - 2;
        at = at < 0 ? -at : at >= height ? 2 * height - 2 - at : at; /* mirrored: the color pattern goes on */
        const UCHAR *line = p->raw + (SIZE_T)at * LINE_STRIDE(sn->width) + p->first_x / 4 * 5;
        USHORT *to = bd->padded[at & 7] + 8;
        l[i] = to;
        if (bd->padded_line[at & 7] == at)
            continue;
        bd->padded_line[at & 7] = at;
        invalidate(line, bytes);
        __dsb(_ARM64_BARRIER_SY);
        pixels_unpack(line, to, p->span);
        to[-1] = to[1];
        to[-2] = to[2];
        to[width] = to[width - 2];
        to[width + 1] = to[width - 3];
    }
    BOOLEAN red_row = ((ULONG)sy & 1) == sn->red_y;
    pixels_demosaic(l, bd->rgbs[slot][0], bd->rgbs[slot][1], bd->rgbs[slot][2], p->span, red_row,
                    red_row ? sn->red_x : sn->red_x ^ 1, BLACK);
    bd->have[slot] = sy;
    return slot;
}

/* one output line at full resolution, between four sensor pixels */
static void full_line(struct band *bd, ULONG y)
{
    struct isp *p = bd->isp;
    const struct sensor *sn = p->sn;
    ULONG at = ((2 * y + 1) * p->crop_h * 128) / p->height; /* line center, 1/256 */
    LONG pos = (LONG)((sn->height - p->crop_h) / 2 * 256 + at) - 128;
    pos = clamp(pos, 0, (int)(sn->height - 1) * 256);
    if (p->flip_v)
        pos = (LONG)(sn->height - 1) * 256 - pos;
    LONG up = pos >> 8, part = pos & 255, next = min(up + 1, (LONG)sn->height - 1);
    ULONG a = sensor_line(bd, up, 2), b = sensor_line(bd, next, a);
    for (ULONG c = 0; c < 3; c++) {
        const SHORT *u = bd->rgbs[a][c], *d = bd->rgbs[b][c];
        SHORT *line = bd->bin[c], *out = bd->in[c];
        pixels_between(u, d, line, p->span, part);
        for (ULONG x = 0; x < p->width; x++) {
            const SHORT *k = line + p->column[x];
            out[x] = (SHORT)(k[0] + (((k[1] - k[0]) * (int)p->column_part[x]) >> 8));
        }
    }
}

static void convert_lines(struct band *bd, ULONG first, ULONG last)
{
    struct isp *p = bd->isp;
    const struct sensor *sn = p->sn;
    const UCHAR *tone = sn->tuning->tone;
    ULONG w = p->width, h = p->height;
    ULONG bin_w = sn->width / 2, bin_h = sn->height / 2, stride = LINE_STRIDE(sn->width);
    ULONG crop_h = p->crop_h, red = sn->red_y * 2 + sn->red_x;
    /* sensor white (959 above black) becomes full scale */
    int k[3] = {(int)(p->wb_r * p->digital / 256 * 1023 / 959), (int)(p->digital * 1023 / 959),
                (int)(p->wb_b * p->digital / 256 * 1023 / 959)};
    /* at high ISO the matrix goes part of the way back to "no correction": it multiplies the noise */
    int m[9];
    for (ULONG i = 0; i < 9; i++) {
        int unit = i % 4 ? 0 : 1024;
        m[i] = unit + (((p->m[i] - unit) * (int)p->saturation) >> 8);
    }
    struct statistics s = bd->s;
    bd->have[0] = bd->have[1] = -1;
    for (ULONG i = 0; i < 8; i++)
        bd->padded_line[i] = -1;
    for (ULONG y = first; y < last; y++) {
        UCHAR *line = p->out + (SIZE_T)y * w, *uv = p->out + (SIZE_T)w * h + (SIZE_T)(y / 2) * w;
        UCHAR *old = p->previous + (SIZE_T)y * w, *old_uv = p->previous + (SIZE_T)w * h + (SIZE_T)(y / 2) * w;
        ULONG gy = y / 16, fy = y % 16;
        BOOLEAN middle_line = y - h / 3 < h / 3, weighted_line = y - h / 4 < h / 2;
        if (p->full) {
            full_line(bd, y);
        } else {
            ULONG by = (bin_h - crop_h) / 2 + y * crop_h / h;
            if (p->flip_v)
                by = bin_h - 1 - by;
            const UCHAR *top = p->raw + (SIZE_T)by * 2 * stride, *bottom = top + stride;
            invalidate(top, stride * 2);
            __dsb(_ARM64_BARRIER_SY);
            pixels_unpack(top, bd->unpacked[0], sn->width);
            pixels_unpack(bottom, bd->unpacked[1], sn->width);
            pixels_bin(bd->unpacked[0], bd->unpacked[1], bd->bin[0], bd->bin[1], bd->bin[2], sn->width, red, BLACK);
            for (ULONG x = 0; x < w; x++) { /* the output's columns, scaled */
                ULONG bx = p->column[x];
                bd->in[0][x] = bd->bin[0][bx];
                bd->in[1][x] = bd->bin[1][bx];
                bd->in[2][x] = bd->bin[2][bx];
            }
        }
        /* lens shading on this line at every 16th pixel; statistics there */
        for (ULONG c = 0; c < 3; c++)
            for (ULONG gx = 0; gx <= w / 16; gx++)
                bd->shade[c][gx] = (p->lsc[c][gy][gx] * (16 - fy) + p->lsc[c][gy + 1][gx] * fy) >> 4;
        if (!(y & 15))
            for (ULONG x = 0; x < w; x += 16) {
                int sr = (bd->in[0][x] * bd->shade[0][x / 16]) >> 10, sg = (bd->in[1][x] * bd->shade[1][x / 16]) >> 10;
                int sb = (bd->in[2][x] * bd->shade[2][x / 16]) >> 10, g = bd->in[1][x];
                int weight = weighted_line && x - w / 4 < w / 2 ? 3 : 1; /* signed like the values */
                s.all[0] += sr * weight;
                s.all[1] += sg * weight;
                s.all[2] += sb * weight;
                s.n_all += weight;
                s.n_pixels++;
                s.clipped += g >= 1000 - BLACK;
                int rr = (int)(sr * p->wb_r >> 8), bb = (int)(sb * p->wb_b >> 8);
                if (sg > 16 && g < 900 && (rr > sg ? rr - sg : sg - rr) * 10 < sg * 3 && (bb > sg ? bb - sg : sg - bb) * 10 < sg * 3) {
                    s.neutral[0] += sr;
                    s.neutral[1] += sg;
                    s.neutral[2] += sb;
                    s.n_neutral++;
                }
            }
        /* lens shading, white balance, color matrix */
        short *in[3] = {bd->in[0], bd->in[1], bd->in[2]};
        unsigned short *linear[3] = {bd->linear[0], bd->linear[1], bd->linear[2]};
        const int *shade[3] = {bd->shade[0], bd->shade[1], bd->shade[2]};
        pixels_shade_matrix(in, linear, w, shade, k, m);
        for (ULONG x = 0; x < w; x++) { /* the tone curve */
            bd->rgb[0][x] = tone[bd->linear[0][x]];
            bd->rgb[1][x] = tone[bd->linear[1][x]];
            bd->rgb[2][x] = tone[bd->linear[2][x]];
        }
        if (middle_line && !(y & 1)) { /* focus: blocks of 4 pixels, against noise */
            int before = -1;
            for (ULONG x = (w / 3 + 3) & ~3u; x < w / 3 + w / 3 + 4 && x + 4 <= w; x += 4) {
                int block = 0, inside = 0;
                for (ULONG i = x; i < x + 4; i++)
                    if (i - w / 3 < w / 3) {
                        block += bd->rgb[1][i];
                        inside++;
                    }
                if (inside < 4)
                    break;
                if (before >= 0) {
                    int diff = block > before ? block - before : before - block;
                    if (diff > 12 + (int)p->nr_limit) /* more than grain */
                        s.contrast += (ULONG64)diff * diff;
                }
                s.light += block;
                before = block;
            }
        }
        UCHAR *rgb[3] = {bd->rgb[0], bd->rgb[1], bd->rgb[2]};
        pixels_yuv(rgb, line, y & 1 ? NULL : uv, w, p->saturation);
        /* noise reduction over time, without trails: see pixels_blend() */
        pixels_blend(line, old, y & 1 ? NULL : uv, old_uv, w, p->have_previous, p->nr_limit, p->nr_new, p->nr_motion);
    }
    bd->s = s;
}

/* the turn by 90 or 270 degrees; first, last: lines of the finished frame, multiples of 8 */
static void turn_lines(struct isp *p, ULONG first, ULONG last)
{
    ULONG w = p->width, h = p->height, W = p->out_w, H = p->out_h;
    const UCHAR *in = p->upright, *in_uv = in + (SIZE_T)w * h;
    BOOLEAN left = p->turn == 270;
    for (ULONG y = first; y < last; y += 8)
        pixels_turn(in, w, h, p->target + (SIZE_T)y * W, W, left ? H - 1 - y : y, left);
    for (ULONG y = first / 2; y < last / 2; y += 4)
        pixels_turn_uv(in_uv, w / 2, h / 2, p->target + (SIZE_T)W * H + (SIZE_T)y * W, W / 2, left ? H / 2 - 1 - y : y, left);
}

static void take_lines(struct band *bd)
{
    struct isp *p = bd->isp;
    if (p->second) {
        for (;;) {
            ULONG first = (ULONG)(InterlockedExchangeAdd(&p->next_line, 24));
            if (first >= p->out_h)
                return;
            turn_lines(p, first, min(first + 24, p->out_h));
        }
    }
    for (;;) {
        ULONG first = (ULONG)(InterlockedExchangeAdd(&p->next_line, CHUNK));
        if (first >= p->height)
            break;
        convert_lines(bd, first, min(first + CHUNK, p->height));
    }
}

static void band_thread(PVOID context)
{
    struct band *bd = context;
    KeSetPriorityThread(KeGetCurrentThread(), 12);
    for (;;) {
        KeWaitForSingleObject(&bd->go, Executive, KernelMode, FALSE, NULL);
        if (bd->isp->quit)
            break;
        take_lines(bd);
        KeSetEvent(&bd->done, 0, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void all_threads(struct isp *p)
{
    p->next_line = 0;
    ULONG running = 0;
    for (ULONG i = 0; i < WORKERS; i++)
        if (p->band[i].thread) {
            running++;
            KeSetEvent(&p->band[i].go, 0, FALSE);
        }
    if (!running)
        take_lines(&p->band[0]); /* no threads: do it here */
    for (ULONG i = 0; i < WORKERS; i++)
        if (p->band[i].thread)
            KeWaitForSingleObject(&p->band[i].done, Executive, KernelMode, FALSE, NULL);
}

static void convert(struct isp *p, const UCHAR *raw, UCHAR *out)
{
    BOOLEAN side = p->turn == 90 || p->turn == 270;
    p->raw = raw;
    p->target = out;
    p->out = side ? p->upright : out;
    p->second = FALSE;
    all_threads(p);
    p->have_previous = TRUE;
    if (side) {
        p->second = TRUE;
        all_threads(p);
    }
}

/* which sensor pixels make the picture. Nothing is mirrored or turned for the screen: the Camera app does that itself
 * from the screen's orientation (seen on screenshots in all four orientations), for front and rear cameras. */
static void isp_layout(struct isp *p)
{
    const struct sensor *sn = p->sn;
    ULONG bin_w = sn->width / 2, bin_h = sn->height / 2, w, h;
    BOOLEAN side = p->turn == 90 || p->turn == 270;
    p->full = sn->full || side;
    p->flip_v = sn->flip_v ^ (p->turn == 180);
    p->flip_h = sn->flip_h ^ (p->turn == 180);
    if (side) { /* lines of the sensor become columns: its whole height is the width of the picture */
        w = p->width = (p->out_h + 15) & ~15u;
        h = p->height = p->out_w;
        p->crop_h = sn->height;
        p->crop_w = (sn->height * w / h) & ~1u;
    } else {
        w = p->width = p->out_w;
        h = p->height = p->out_h;
        p->crop_w = p->full ? sn->width : bin_w >= 1920 ? 1920 : bin_w; /* in sensor pixels, or in color cells */
        p->crop_h = (p->crop_w * h / w) & ~1u;
        if (p->crop_h > (p->full ? sn->height : bin_h)) {
            p->crop_h = p->full ? sn->height : bin_h;
            p->crop_w = (p->crop_h * w / h) & ~1u;
        }
    }
    p->first_x = 0;
    p->span = sn->width;
    if (p->full && p->crop_w < sn->width) {
        p->first_x = ((sn->width - p->crop_w) / 2 - 16) & ~15u;
        p->span = min((p->crop_w + 47) & ~15u, sn->width - p->first_x);
        if (p->flip_h)
            p->first_x = (sn->width - p->first_x - p->span) & ~15u;
    }
    p->have_previous = FALSE;
    ULONG crop_w = p->crop_w, crop_h = p->crop_h;
    for (ULONG x = 0; x < w; x++) {
        if (p->full) {
            LONG pos = (LONG)(((2 * x + 1) * crop_w * 128) / w) - 128 + (LONG)((sn->width - crop_w) / 2) * 256;
            pos = clamp(pos, 0, (int)(sn->width - 1) * 256 - 1);
            if (p->flip_h)
                pos = (LONG)(sn->width - 1) * 256 - 1 - pos;
            pos -= (LONG)p->first_x * 256;
            p->column[x] = (USHORT)(pos >> 8);
            p->column_part[x] = (UCHAR)(pos & 255);
        } else {
            ULONG bx = (bin_w - crop_w) / 2 + x * crop_w / w;
            p->column[x] = (USHORT)(p->flip_h ? bin_w - 1 - bx : bx);
        }
    }
    if (p->full) { /* the shading grid below counts in color cells */
        crop_w /= 2;
        crop_h /= 2;
    }
    /* lens shading: the grid covers the whole sensor; find where each output point lies on it (in 1/65536 of it) */
    for (ULONG j = 0; j < h / 16 + 2; j++) {
        ULONG by = (bin_h - crop_h) / 2 + min(j * 16, h - 1) * crop_h / h;
        ULONG v = (ULONG)(((ULONG64)(2 * by + 1) * 1000 / sn->height) * 65536 / 1000);
        for (ULONG i = 0; i < w / 16 + 1; i++) {
            ULONG bx = (bin_w - crop_w) / 2 + min(i * 16, w - 1) * crop_w / w;
            ULONG u = (ULONG)(((ULONG64)(2 * bx + 1) * 1000 / sn->width) * 65536 / 1000);
            ULONG gx = min(u * 16 >> 16, 15), gy = min(v * 12 >> 16, 11);
            ULONG fx = u * 16 - (gx << 16), fy = v * 12 - (gy << 16);
            for (ULONG c = 0; c < 3; c++) {
                const USHORT(*t)[17] = sn->tuning->lsc[c];
                ULONG a = (ULONG)(((ULONG64)t[gy][gx] * (65536 - fx) + (ULONG64)t[gy][gx + 1] * fx) >> 16);
                ULONG b = (ULONG)(((ULONG64)t[gy + 1][gx] * (65536 - fx) + (ULONG64)t[gy + 1][gx + 1] * fx) >> 16);
                p->lsc[c][j][i] = (USHORT)(((ULONG64)a * (65536 - fy) + (ULONG64)b * fy) >> 16);
            }
        }
    }
}

static void isp_end(struct isp *p)
{
    p->quit = TRUE;
    for (ULONG i = 0; i < WORKERS; i++) {
        if (!p->band[i].thread)
            continue;
        KeSetEvent(&p->band[i].go, 0, FALSE);
        KeWaitForSingleObject(p->band[i].thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(p->band[i].thread);
        p->band[i].thread = NULL;
    }
}

/* color temperature from the white balance (warm light needs little red and much blue gain), and its matrix */
static ULONG color_matrix(struct isp *p)
{
    static const ULONG q[] = {550, 850, 1150, 1400}, t[] = {2800, 4000, 5000, 6500};
    ULONG ratio = p->wb_r * 1000 / p->wb_b, kelvin = t[0];
    if (ratio >= q[3])
        kelvin = t[3];
    else
        for (ULONG i = 0; i < 3; i++)
            if (ratio >= q[i] && ratio < q[i + 1])
                kelvin = t[i] + (ratio - q[i]) * (t[i + 1] - t[i]) / (q[i + 1] - q[i]);
    const struct tuning *tn = p->sn->tuning;
    const struct ccm *low = &tn->ccm[0], *high = &tn->ccm[0];
    for (ULONG i = 0; i < tn->n_ccm; i++) {
        high = &tn->ccm[i];
        if (high->kelvin >= kelvin)
            break;
        low = high;
    }
    int span = high->kelvin - low->kelvin, part = (int)kelvin - low->kelvin;
    part = span <= 0 ? 0 : clamp(part, 0, span);
    for (ULONG i = 0; i < 9; i++)
        p->m[i] = low->m[i] + (span > 0 ? (high->m[i] - low->m[i]) * part / span : 0);
    return kelvin;
}

/* splits the wanted exposure into shutter lines, sensor gain and digital gain */
static void exposure_split(struct isp *p, ULONG *lines, ULONG *gain)
{
    const struct sensor *sn = p->sn;
    ULONG64 us = p->total / GAIN_1X;
    if (us >= FLICKER_US) {
        us = us / FLICKER_US * FLICKER_US; /* whole flicker periods, the longest that fit a frame: lowest ISO */
        if (us > 3 * FLICKER_US)
            us = 3 * FLICKER_US;
    }
    if (us < 60)
        us = 60;
    ULONG64 g = p->total / us;
    g = g < GAIN_1X ? GAIN_1X : g;
    ULONG64 digital = 256;
    if (g > sn->max_gain) {
        digital = g * 256 / sn->max_gain;
        g = sn->max_gain;
    }
    p->digital = (ULONG)(digital > DIGITAL_MAX ? DIGITAL_MAX : digital);
    ULONG l = (ULONG)(us * sn->frame_lines / FRAME_US);
    *lines = l < 4 ? 4 : l > sn->frame_lines - 8 ? sn->frame_lines - 8 : l;
    *gain = (ULONG)g;
    /* more noise reduction at high ISO */
    ULONG all = (ULONG)(g * p->digital / 256) / GAIN_1X;
    p->nr_limit = all <= 2 ? 6 : all <= 8 ? 10 : all <= 32 ? 18 : 26;
    p->nr_new = all <= 2 ? 192 : all <= 8 ? 144 : all <= 32 ? 112 : 96;
    p->nr_motion = all <= 2 ? 2 : all <= 8 ? 2 : all <= 32 ? 3 : 4;
    p->saturation = all <= 4 ? 272 : all >= 64 ? 128 : 272 - (all - 4) * (272 - 128) / 60;
}

static void isp_start(struct isp *p, const struct sensor *sn, ULONG w, ULONG h, ULONG turn)
{
    p->sn = sn;
    p->turn = turn;
    p->out_w = w;
    p->out_h = h;
    p->quit = p->have_previous = FALSE;
    p->wb_r = 500;
    p->wb_b = 440;
    p->total = 30000ull * 4 * GAIN_1X;
    p->saturation = 256;
    color_matrix(p);
    isp_layout(p);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    for (ULONG i = 0; i < WORKERS; i++) {
        struct band *bd = &p->band[i];
        HANDLE t;
        bd->isp = p;
        bd->thread = NULL;
        RtlZeroMemory(&bd->s, sizeof(bd->s));
        KeInitializeEvent(&bd->go, SynchronizationEvent, FALSE);
        KeInitializeEvent(&bd->done, SynchronizationEvent, FALSE);
        if (!NT_SUCCESS(PsCreateSystemThread(&t, THREAD_ALL_ACCESS, &oa, NULL, NULL, band_thread, bd)))
            continue;
        ObReferenceObjectByHandle(t, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&bd->thread, NULL);
        ZwClose(t);
    }
}
