/*
 * The vector (NEON) parts of the picture processing in isp.h. A file of its own: the compiler's arm_neon.h clashes with
 * the Windows headers.
 */
#include <arm_neon.h>
#include "pixels.h"

/* 16 values of 10 bits from 20 bytes of a raw line (the upper 8 bits of 4 pixels, then their low bits) */
void pixels_unpack(const unsigned char *line, unsigned short *to, unsigned width)
{
    static const uint8_t high[16] = {0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 16, 17, 18};
    static const uint8_t low[16] = {4, 4, 4, 4, 9, 9, 9, 9, 14, 14, 14, 14, 19, 19, 19, 19};
    static const int8_t shift[16] = {0, -2, -4, -6, 0, -2, -4, -6, 0, -2, -4, -6, 0, -2, -4, -6};
    uint8x16_t hi = vld1q_u8(high), lo = vld1q_u8(low), three = vdupq_n_u8(3);
    int8x16_t sh = vld1q_s8(shift);
    for (unsigned x = 0; x < width; x += 16, line += 20) {
        uint8x16x2_t in = {{vld1q_u8(line), vld1q_u8(line + 16)}};
        uint8x16_t upper = vqtbl2q_u8(in, hi), lower = vandq_u8(vshlq_u8(vqtbl2q_u8(in, lo), sh), three);
        vst1q_u16(to + x, vorrq_u16(vshll_n_u8(vget_low_u8(upper), 2), vmovl_u8(vget_low_u8(lower))));
        vst1q_u16(to + x + 8, vorrq_u16(vshll_n_u8(vget_high_u8(upper), 2), vmovl_u8(vget_high_u8(lower))));
    }
}

/* 2x2 color cells to one r, g, b each, black level taken off (stays negative where the noise goes below) */
void pixels_bin(const unsigned short *top, const unsigned short *bottom, short *r, short *g, short *b, unsigned width, unsigned red, int black_level)
{
    int16x8_t black = vdupq_n_s16((short)black_level);
    for (unsigned x = 0; x < width / 2; x += 8) {
        uint16x8x2_t t = vld2q_u16(top + 2 * x), u = vld2q_u16(bottom + 2 * x);
        uint16x8_t p[4] = {t.val[0], t.val[1], u.val[0], u.val[1]};
        /* red top left, top right, bottom left, bottom right: blue is opposite, green the other two */
        uint16x8_t green = vhaddq_u16(p[red ^ 1], p[red ^ 2]);
        vst1q_s16(r + x, vsubq_s16(vreinterpretq_s16_u16(p[red]), black));
        vst1q_s16(g + x, vsubq_s16(vreinterpretq_s16_u16(green), black));
        vst1q_s16(b + x, vsubq_s16(vreinterpretq_s16_u16(p[red ^ 3]), black));
    }
}

/* lens shading times white balance (16 pixels between two points of the shading grid), then the color matrix */
void pixels_shade_matrix(short *const in[3], unsigned short *const linear[3], unsigned width,
                         const int *const shade[3], const int k[3], const int m[9])
{
    static const int32_t count[4] = {0, 1, 2, 3};
    int32x4_t n = vld1q_s32(count), top = vdupq_n_s32(1023), zero = vdupq_n_s32(0);
    for (unsigned x = 0; x < width; x += 16) {
        int32x4_t gain[3], step[3];
        for (unsigned c = 0; c < 3; c++) {
            int delta = (shade[c][x / 16 + 1] - shade[c][x / 16]) * k[c] / 16; /* Q18 */
            gain[c] = vmlaq_n_s32(vdupq_n_s32(shade[c][x / 16] * k[c]), n, delta);
            step[c] = vdupq_n_s32(delta * 4);
        }
        for (unsigned i = 0; i < 16; i += 4) {
            int32x4_t v[3];
            for (unsigned c = 0; c < 3; c++) {
                int32x4_t value = vmovl_s16(vld1_s16(in[c] + x + i));
                v[c] = vminq_s32(vshrq_n_s32(vmulq_s32(value, vshrq_n_s32(gain[c], 8)), 10), top);
                gain[c] = vaddq_s32(gain[c], step[c]);
            }
            for (unsigned c = 0; c < 3; c++) {
                int32x4_t o = vmulq_n_s32(v[0], m[3 * c]);
                o = vmlaq_n_s32(o, v[1], m[3 * c + 1]);
                o = vmlaq_n_s32(o, v[2], m[3 * c + 2]);
                o = vminq_s32(vmaxq_s32(vshrq_n_s32(o, 10), zero), top);
                vst1_u16(linear[c] + x + i, vmovn_u32(vreinterpretq_u32_s32(o)));
            }
        }
    }
}

/* 128 + ((sum * saturation * scale / 128) >> 10), kept in video range */
static inline uint8x8_t chroma8(int16x8_t sum, unsigned saturation, int scale)
{
    int32x4_t lo = vmulq_n_s32(vmovl_s16(vget_low_s16(sum)), (int)saturation), hi = vmulq_n_s32(vmovl_high_s16(sum), (int)saturation);
    if (scale != 128) { /* divide as C does, toward zero */
        lo = vmulq_n_s32(lo, scale);
        hi = vmulq_n_s32(hi, scale);
        lo = vshrq_n_s32(vaddq_s32(lo, vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(lo, 31)), 25))), 7);
        hi = vshrq_n_s32(vaddq_s32(hi, vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(hi, 31)), 25))), 7);
    }
    int16x8_t v = vcombine_s16(vqmovn_s32(vshrq_n_s32(lo, 10)), vqmovn_s32(vshrq_n_s32(hi, 10)));
    v = vminq_s16(vmaxq_s16(vaddq_s16(v, vdupq_n_s16(128)), vdupq_n_s16(16)), vdupq_n_s16(240));
    return vmovn_u16(vreinterpretq_u16_s16(v));
}

/* NV12 line from r, g, b: BT.709, full range in, video range out; uv (or null): the color of two neighbors together */
void pixels_yuv(unsigned char *const rgb[3], unsigned char *line, unsigned char *uv, unsigned width, unsigned saturation)
{
    for (unsigned x = 0; x < width; x += 16) {
        uint8x16_t r = vld1q_u8(rgb[0] + x), g = vld1q_u8(rgb[1] + x), b = vld1q_u8(rgb[2] + x);
        uint16x8_t lo = vmlal_u8(vmlal_u8(vmull_u8(vget_low_u8(r), vdup_n_u8(54)), vget_low_u8(g), vdup_n_u8(183)), vget_low_u8(b), vdup_n_u8(19));
        uint16x8_t hi = vmlal_u8(vmlal_u8(vmull_u8(vget_high_u8(r), vdup_n_u8(54)), vget_high_u8(g), vdup_n_u8(183)), vget_high_u8(b), vdup_n_u8(19));
        uint8x16_t luma = vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
        uint8x8_t l = vshrn_n_u16(vmull_u8(vget_low_u8(luma), vdup_n_u8(220)), 8);
        uint8x8_t h = vshrn_n_u16(vmull_u8(vget_high_u8(luma), vdup_n_u8(220)), 8);
        vst1q_u8(line + x, vaddq_u8(vcombine_u8(l, h), vdupq_n_u8(16)));
        if (!uv)
            continue;
        /* sums of the two neighbors' red - Y and blue - Y */
        int16x8_t yy = vreinterpretq_s16_u16(vpaddlq_u8(luma));
        int16x8_t red = vsubq_s16(vreinterpretq_s16_u16(vpaddlq_u8(r)), yy);
        int16x8_t blue = vsubq_s16(vreinterpretq_s16_u16(vpaddlq_u8(b)), yy);
        uint8x8x2_t c;
        c.val[0] = chroma8(blue, saturation, 128);
        c.val[1] = chroma8(red, saturation, 150);
        vst2_u8(uv + x, c);
    }
}

static inline uint8x8_t blend8(uint8x8_t cur, uint8x8_t was, uint8x8_t limit, int16_t share)
{
    int16x8_t d = vreinterpretq_s16_u16(vsubl_u8(cur, was));
    uint16x8_t moved = vmovl_u8(vcge_u8(vabd_u8(cur, was), limit));
    int16x8_t k = vbslq_s16(vtstq_u16(moved, moved), vdupq_n_s16(256), vdupq_n_s16(share));
    int16x8_t step = vcombine_s16(vrshrn_n_s32(vmull_s16(vget_low_s16(d), vget_low_s16(k)), 8),
                                  vrshrn_n_s32(vmull_high_s16(d, k), 8));
    return vmovn_u16(vreinterpretq_u16_s16(vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(was)), step)));
}

void pixels_blend(unsigned char *line, unsigned char *old, unsigned char *uv, unsigned char *old_uv, unsigned width,
                  int have_previous, int limit_value, int new_share, int motion_limit)
{
    uint8x8_t limit = vdup_n_u8((uint8_t)limit_value);
    for (unsigned x = 0; x < width; x += 8) {
        uint8x8_t cur = vld1_u8(line + x), was = vld1_u8(old + x);
        int sum = vaddlvq_s16(vreinterpretq_s16_u16(vsubl_u8(cur, was)));
        int motion = (sum < 0 ? -sum : sum) / 8;
        int share = !have_previous || motion >= motion_limit * 2 ? 256
                  : motion <= motion_limit ? new_share
                  : new_share + (256 - new_share) * (motion - motion_limit) / motion_limit;
        uint8x8_t mixed = blend8(cur, was, limit, (int16_t)share);
        vst1_u8(line + x, mixed);
        vst1_u8(old + x, mixed);
        if (uv) {
            mixed = blend8(vld1_u8(uv + x), vld1_u8(old_uv + x), limit, (int16_t)share);
            vst1_u8(uv + x, mixed);
            vst1_u8(old_uv + x, mixed);
        }
    }
}

void pixels_demosaic(const unsigned short *const l[5], short *r, short *g, short *b, unsigned width, int red_row, unsigned color_x, int black_level)
{
    static const uint16_t odd_even[8] = {0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF};
    uint16x8_t color = vld1q_u16(odd_even);
    int16x8_t black = vdupq_n_s16((short)black_level), top = vdupq_n_s16(1023), zero = vdupq_n_s16(0);
    short *same = red_row ? r : b, *other = red_row ? b : r;
    if (!color_x)
        color = vmvnq_u16(color);
#define AT(n, o) vreinterpretq_s16_u16(vld1q_u16(l[n] + (int)x + (o)))
#define DONE(v) vsubq_s16(vminq_s16(vmaxq_s16(vrshrq_n_s16(v, 4), zero), top), black)
    for (unsigned x = 0; x < width; x += 8) {
        int16x8_t c = AT(2, 0), ew = vaddq_s16(AT(2, -1), AT(2, 1)), ns = vaddq_s16(AT(1, 0), AT(3, 0));
        int16x8_t eeww = vaddq_s16(AT(2, -2), AT(2, 2)), nnss = vaddq_s16(AT(0, 0), AT(4, 0));
        int16x8_t diag = vaddq_s16(vaddq_s16(AT(1, -1), AT(1, 1)), vaddq_s16(AT(3, -1), AT(3, 1)));
        int16x8_t far = vaddq_s16(eeww, nnss), c16 = vshlq_n_s16(c, 4);
        /* on a red or blue pixel: green, and the opposite color */
        int16x8_t green = vsubq_s16(vaddq_s16(vshlq_n_s16(c, 3), vshlq_n_s16(vaddq_s16(ew, ns), 2)), vshlq_n_s16(far, 1));
        int16x8_t opposite = vsubq_s16(vaddq_s16(vmulq_n_s16(c, 12), vshlq_n_s16(diag, 2)), vmulq_n_s16(far, 3));
        /* on a green pixel: the color of this line (left and right) and of the lines above and below */
        int16x8_t c10 = vmulq_n_s16(c, 10);
        int16x8_t across = vaddq_s16(vsubq_s16(vaddq_s16(c10, vshlq_n_s16(ew, 3)), vshlq_n_s16(vaddq_s16(eeww, diag), 1)), nnss);
        int16x8_t down = vaddq_s16(vsubq_s16(vaddq_s16(c10, vshlq_n_s16(ns, 3)), vshlq_n_s16(vaddq_s16(nnss, diag), 1)), eeww);
        vst1q_s16(same + x, DONE(vbslq_s16(color, c16, across)));
        vst1q_s16(g + x, DONE(vbslq_s16(color, green, c16)));
        vst1q_s16(other + x, DONE(vbslq_s16(color, opposite, down)));
    }
#undef AT
#undef DONE
}

void pixels_between(const short *a, const short *b, short *to, unsigned width, int part)
{
    for (unsigned x = 0; x < width; x += 8) {
        int16x8_t u = vld1q_s16(a + x), d = vsubq_s16(vld1q_s16(b + x), u);
        int16x4_t lo = vshrn_n_s32(vmull_n_s16(vget_low_s16(d), (short)part), 8), hi = vshrn_n_s32(vmull_n_s16(vget_high_s16(d), (short)part), 8);
        vst1q_s16(to + x, vaddq_s16(u, vcombine_s16(lo, hi)));
    }
}

/* 90: line i, pixel x = in[line h - 1 - x][column + i]; 270: in[line x][column - i] */
void pixels_turn(const unsigned char *in, unsigned w, unsigned h, unsigned char *to, unsigned pitch, unsigned column, int left)
{
    unsigned c = left ? column - 7 : column;
    for (unsigned x = 0; x + 8 <= h; x += 8) {
        uint8x8_t r[8];
        for (unsigned k = 0; k < 8; k++)
            r[k] = vld1_u8(in + (unsigned long long)(left ? x + k : h - 1 - x - k) * w + c);
        uint8x8x2_t a0 = vtrn_u8(r[0], r[1]), a1 = vtrn_u8(r[2], r[3]), a2 = vtrn_u8(r[4], r[5]), a3 = vtrn_u8(r[6], r[7]);
        uint16x4x2_t b0 = vtrn_u16(vreinterpret_u16_u8(a0.val[0]), vreinterpret_u16_u8(a1.val[0])), b1 = vtrn_u16(vreinterpret_u16_u8(a0.val[1]), vreinterpret_u16_u8(a1.val[1]));
        uint16x4x2_t b2 = vtrn_u16(vreinterpret_u16_u8(a2.val[0]), vreinterpret_u16_u8(a3.val[0])), b3 = vtrn_u16(vreinterpret_u16_u8(a2.val[1]), vreinterpret_u16_u8(a3.val[1]));
        uint32x2x2_t c0 = vtrn_u32(vreinterpret_u32_u16(b0.val[0]), vreinterpret_u32_u16(b2.val[0])), c1 = vtrn_u32(vreinterpret_u32_u16(b1.val[0]), vreinterpret_u32_u16(b3.val[0]));
        uint32x2x2_t c2 = vtrn_u32(vreinterpret_u32_u16(b0.val[1]), vreinterpret_u32_u16(b2.val[1])), c3 = vtrn_u32(vreinterpret_u32_u16(b1.val[1]), vreinterpret_u32_u16(b3.val[1]));
        uint32x2_t o[8] = {c0.val[0], c1.val[0], c2.val[0], c3.val[0], c0.val[1], c1.val[1], c2.val[1], c3.val[1]};
        for (unsigned i = 0; i < 8; i++)
            vst1_u8(to + i * pitch + x, vreinterpret_u8_u32(o[left ? 7 - i : i]));
    }
}

void pixels_turn_uv(const unsigned char *in, unsigned w, unsigned h, unsigned char *to, unsigned pitch, unsigned column, int left)
{
    unsigned c = left ? column - 3 : column;
    for (unsigned x = 0; x + 4 <= h; x += 4) {
        uint16x4_t r[4];
        for (unsigned k = 0; k < 4; k++)
            r[k] = vreinterpret_u16_u8(vld1_u8(in + ((unsigned long long)(left ? x + k : h - 1 - x - k) * w + c) * 2));
        uint16x4x2_t a0 = vtrn_u16(r[0], r[1]), a1 = vtrn_u16(r[2], r[3]);
        uint32x2x2_t b0 = vtrn_u32(vreinterpret_u32_u16(a0.val[0]), vreinterpret_u32_u16(a1.val[0])), b1 = vtrn_u32(vreinterpret_u32_u16(a0.val[1]), vreinterpret_u32_u16(a1.val[1]));
        uint32x2_t o[4] = {b0.val[0], b1.val[0], b0.val[1], b1.val[1]};
        for (unsigned i = 0; i < 4; i++)
            vst1_u8(to + (i * pitch + x) * 2, vreinterpret_u8_u32(o[left ? 3 - i : i]));
    }
}

void pixels_yuy2(const unsigned char *line, const unsigned char *uv, unsigned char *to, unsigned width)
{
    for (unsigned x = 0; x < width; x += 16) {
        uint8x16x2_t o = {{vld1q_u8(line + x), vld1q_u8(uv + x)}};
        vst2q_u8(to + 2 * x, o);
    }
}
