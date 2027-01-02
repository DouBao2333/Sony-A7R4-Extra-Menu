/* a7r4_de_blend-neon.c — NEON 加速的逐行像素混合（与 a7r4_de_core.c 标量版逐像素等价）。
 * 仅当运行时确认 CPU 支持 NEON 才由 core 调用；否则走标量实现。 */
#include "a7r4_de_core.h"
#include <arm_neon.h>

static inline uint16x8_t de_div255_neon(uint16x8_t x)
{
    uint16x8_t t = vaddq_u16(x, vdupq_n_u16(128));
    uint16x8_t u = vshrq_n_u16(t, 8);
    return vshrq_n_u16(vaddq_u16(t, u), 8);
}

#define DE_LOAD_U16(ptr, off) vmovl_u8(vld1_u8((ptr) + (off)))

int a7r4_de_blend_row_neon(unsigned char *dst, const unsigned char *const *src,
                           int n, int width, int mode)
{
    int len = width * 3;
    int x;
    const unsigned char *p0 = src[0];
    const unsigned char *p1 = src[1];
    const unsigned char *p2 = (n > 2) ? src[2] : src[0];
    const unsigned char *p3 = (n > 3) ? src[3] : src[0];

    if (len <= 0 || (len & 7) != 0 || n < 2 || n > 4)
        return 0;

    switch (mode) {
    case A7R4_DE_MODE_SCREEN:
        for (x = 0; x < len; x += 8) {
            uint16x8_t a = vsubq_u16(vdupq_n_u16(255), DE_LOAD_U16(p0, x));
            uint16x8_t b = vsubq_u16(vdupq_n_u16(255), DE_LOAD_U16(p1, x));
            uint16x8_t d = de_div255_neon(vmulq_u16(a, b));
            if (n > 2) {
                uint16x8_t c = vsubq_u16(vdupq_n_u16(255), DE_LOAD_U16(p2, x));
                d = de_div255_neon(vmulq_u16(d, c));
            }
            if (n > 3) {
                uint16x8_t c = vsubq_u16(vdupq_n_u16(255), DE_LOAD_U16(p3, x));
                d = de_div255_neon(vmulq_u16(d, c));
            }
            vst1_u8(dst + x, vmovn_u16(vsubq_u16(vdupq_n_u16(255), d)));
        }
        return 1;
    case A7R4_DE_MODE_AVERAGE:
        if (n == 2) {
            for (x = 0; x < len; x += 8) {
                uint16x8_t s = vaddq_u16(vaddq_u16(DE_LOAD_U16(p0, x), DE_LOAD_U16(p1, x)),
                                         vdupq_n_u16(1));
                vst1_u8(dst + x, vmovn_u16(vshrq_n_u16(s, 1)));
            }
            return 1;
        }
        if (n == 4) {
            for (x = 0; x < len; x += 8) {
                uint16x8_t s = vaddq_u16(DE_LOAD_U16(p0, x), DE_LOAD_U16(p1, x));
                s = vaddq_u16(s, vaddq_u16(DE_LOAD_U16(p2, x), DE_LOAD_U16(p3, x)));
                s = vaddq_u16(s, vdupq_n_u16(2));
                vst1_u8(dst + x, vmovn_u16(vshrq_n_u16(s, 2)));
            }
            return 1;
        }
        return 0;
    case A7R4_DE_MODE_ADD:
        for (x = 0; x < len; x += 8) {
            uint16x8_t v = vaddq_u16(DE_LOAD_U16(p0, x), DE_LOAD_U16(p1, x));
            if (n > 2) v = vaddq_u16(v, DE_LOAD_U16(p2, x));
            if (n > 3) v = vaddq_u16(v, DE_LOAD_U16(p3, x));
            vst1_u8(dst + x, vmovn_u16(vminq_u16(v, vdupq_n_u16(255))));
        }
        return 1;
    case A7R4_DE_MODE_LIGHTEN:
        for (x = 0; x < len; x += 8) {
            uint16x8_t v = vmaxq_u16(DE_LOAD_U16(p0, x), DE_LOAD_U16(p1, x));
            if (n > 2) v = vmaxq_u16(v, DE_LOAD_U16(p2, x));
            if (n > 3) v = vmaxq_u16(v, DE_LOAD_U16(p3, x));
            vst1_u8(dst + x, vmovn_u16(v));
        }
        return 1;
    case A7R4_DE_MODE_DARKEN:
        for (x = 0; x < len; x += 8) {
            uint16x8_t v = vminq_u16(DE_LOAD_U16(p0, x), DE_LOAD_U16(p1, x));
            if (n > 2) v = vminq_u16(v, DE_LOAD_U16(p2, x));
            if (n > 3) v = vminq_u16(v, DE_LOAD_U16(p3, x));
            vst1_u8(dst + x, vmovn_u16(v));
        }
        return 1;
    default:
        return 0;
    }
}
