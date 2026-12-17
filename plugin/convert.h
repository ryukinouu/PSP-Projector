/*
 * Frame buffer copy / conversion routines.
 *
 * This file has no PSP dependencies so it can be unit-tested on a PC.
 *
 * `src` points at the first pixel of the first source row, `src_stride` is
 * the distance between source rows in bytes. `dst` receives tightly packed
 * rows. Source and destination must be 4-byte aligned, and `width` must be
 * even.
 */
#ifndef PSPPROJECTOR_CONVERT_H
#define PSPPROJECTOR_CONVERT_H

#include <stdint.h>

/* 16-bit source, copied as is. */
void conv_copy16(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows);

/* 32-bit source, copied as is. */
void conv_copy32(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows);

/* 32-bit RGBA source to 16-bit 5:6:5 (red in the low bits). */
void conv_8888_to_565(const void *src, uint32_t src_stride, void *dst,
                      uint32_t width, uint32_t rows);

/*
 * Half-size variants: every second pixel of every second row.
 * `width` and `rows` describe the destination (half the source size).
 */
void conv_half16(const void *src, uint32_t src_stride, void *dst,
                 uint32_t width, uint32_t rows);
void conv_half_8888_to_565(const void *src, uint32_t src_stride, void *dst,
                           uint32_t width, uint32_t rows);

#endif
