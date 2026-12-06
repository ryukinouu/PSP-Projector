#include <string.h>
#include "ring.h"

void ring_init(ring_t *rg, uint8_t *buf, uint32_t size)
{
    rg->buf = buf;
    rg->size = size;
    rg->r = 0;
    rg->w = 0;
}

/* Copy `len` bytes into the ring at `pos`, wrapping; returns the new position. */
static uint32_t ring_copy_in(ring_t *rg, uint32_t pos, const void *src, uint32_t len)
{
    uint32_t tail = rg->size - pos;

    if (len < tail) {
        memcpy(rg->buf + pos, src, len);
        return pos + len;
    }
    memcpy(rg->buf + pos, src, tail);
    memcpy(rg->buf, (const uint8_t *)src + tail, len - tail);
    return len - tail;
}

int ring_put(ring_t *rg, const void *hdr, uint32_t hdr_len,
             const void *data, uint32_t data_len)
{
    uint32_t w = rg->w;
    uint32_t used = ring_span(rg, rg->r, w);
    uint32_t total = hdr_len + data_len;

    /* One byte stays unused so that r == w always means "empty". */
    if (total < hdr_len || total > rg->size - 1 - used)
        return 0;

    w = ring_copy_in(rg, w, hdr, hdr_len);
    w = ring_copy_in(rg, w, data, data_len);
    rg->w = w;
    return 1;
}

void ring_copy_out(const ring_t *rg, uint32_t pos, void *dst, uint32_t len)
{
    uint32_t tail = rg->size - pos;

    if (len <= tail) {
        memcpy(dst, rg->buf + pos, len);
    } else {
        memcpy(dst, rg->buf + pos, tail);
        memcpy((uint8_t *)dst + tail, rg->buf, len - tail);
    }
}
