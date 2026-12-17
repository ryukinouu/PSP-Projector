/*
 * Byte ring buffer that carries audio records from the audio hooks (many
 * writers, interrupts disabled while writing) to the sender thread (one
 * reader).
 *
 * This file has no PSP dependencies so it can be unit-tested on a PC.
 *
 * Locking contract:
 *   - ring_put() must be called with the ring lock held (on the PSP: with
 *     interrupts disabled). It only changes `w` and bytes in the free area.
 *   - The single reader may copy committed bytes without the lock, and takes
 *     the lock only to sample `w` and to publish a new `r`.
 */
#ifndef PSPPROJECTOR_RING_H
#define PSPPROJECTOR_RING_H

#include <stdint.h>

typedef struct {
    uint8_t *buf;
    uint32_t size;          /* capacity is size - 1 bytes                   */
    volatile uint32_t r;    /* next byte to read                            */
    volatile uint32_t w;    /* next byte to write                           */
} ring_t;

void ring_init(ring_t *rg, uint8_t *buf, uint32_t size);

/* Bytes stored between read index `r` and write index `w`. */
static inline uint32_t ring_span(const ring_t *rg, uint32_t r, uint32_t w)
{
    return (w >= r) ? (w - r) : (rg->size - r + w);
}

/*
 * Append `hdr_len` bytes of header and `data_len` bytes of data as one unit.
 * Returns 1 on success, 0 if there is not enough room (nothing is written).
 */
int ring_put(ring_t *rg, const void *hdr, uint32_t hdr_len,
             const void *data, uint32_t data_len);

/* Copy `len` bytes starting at ring position `pos` (wraps) into `dst`. */
void ring_copy_out(const ring_t *rg, uint32_t pos, void *dst, uint32_t len);

/* Position `pos` advanced by `len` bytes (wraps). */
static inline uint32_t ring_advance(const ring_t *rg, uint32_t pos, uint32_t len)
{
    pos += len;
    if (pos >= rg->size)
        pos -= rg->size;
    return pos;
}

#endif
