#include "convert.h"

/* RGBA8888 (R in the low byte) to RGB565 (R in the low bits). */
static inline uint32_t px565(uint32_t p)
{
    return ((p >> 3) & 0x001F) | ((p >> 5) & 0x07E0) | ((p >> 8) & 0xF800);
}

void conv_copy16(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows)
{
    /* Two 16-bit pixels per 32-bit word. */
    conv_copy32(src, src_stride, dst, width / 2, rows);
}

void conv_copy32(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows)
{
    const uint8_t *srow = (const uint8_t *)src;
    uint32_t *d = (uint32_t *)dst;

    while (rows--) {
        const uint32_t *s = (const uint32_t *)srow;
        uint32_t n = width;

        while (n >= 8) {
            uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
            uint32_t f = s[4], g = s[5], h = s[6], i = s[7];
            d[0] = a; d[1] = b; d[2] = c; d[3] = e;
            d[4] = f; d[5] = g; d[6] = h; d[7] = i;
            s += 8;
            d += 8;
            n -= 8;
        }
        while (n--)
            *d++ = *s++;
        srow += src_stride;
    }
}

void conv_8888_to_565(const void *src, uint32_t src_stride, void *dst,
                      uint32_t width, uint32_t rows)
{
    const uint8_t *srow = (const uint8_t *)src;
    uint32_t *d = (uint32_t *)dst;

    while (rows--) {
        const uint32_t *s = (const uint32_t *)srow;
        uint32_t n = width / 2;

        while (n >= 4) {
            uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
            uint32_t f = s[4], g = s[5], h = s[6], i = s[7];
            d[0] = px565(a) | (px565(b) << 16);
            d[1] = px565(c) | (px565(e) << 16);
            d[2] = px565(f) | (px565(g) << 16);
            d[3] = px565(h) | (px565(i) << 16);
            s += 8;
            d += 4;
            n -= 4;
        }
        while (n--) {
            uint32_t a = s[0], b = s[1];
            *d++ = px565(a) | (px565(b) << 16);
            s += 2;
        }
        srow += src_stride;
    }
}

void conv_half16(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows)
{
    const uint8_t *srow = (const uint8_t *)src;
    uint32_t *d = (uint32_t *)dst;

    while (rows--) {
        /* Each 32-bit source word holds two pixels; keep the first one. */
        const uint32_t *s = (const uint32_t *)srow;
        uint32_t n = width / 2;

        while (n--) {
            uint32_t a = s[0], b = s[1];
            *d++ = (a & 0xFFFF) | (b << 16);
            s += 2;
        }
        srow += src_stride * 2;
    }
}

void conv_half_8888_to_565(const void *src, uint32_t src_stride, void *dst,
                           uint32_t width, uint32_t rows)
{
    const uint8_t *srow = (const uint8_t *)src;
    uint32_t *d = (uint32_t *)dst;

    while (rows--) {
        const uint32_t *s = (const uint32_t *)srow;
        uint32_t n = width / 2;

        while (n--) {
            uint32_t a = s[0], b = s[2];
            *d++ = px565(a) | (px565(b) << 16);
            s += 4;
        }
        srow += src_stride * 2;
    }
}
