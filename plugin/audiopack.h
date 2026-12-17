/*
 * Moves audio records out of the ring into a packet payload.
 *
 * This file has no PSP dependencies so it can be unit-tested on a PC.
 */
#ifndef PSPPROJECTOR_AUDIOPACK_H
#define PSPPROJECTOR_AUDIOPACK_H

#include <stdint.h>
#include "ring.h"

/*
 * Copy as many whole records as fit into `dst` (`cap` bytes), reading the
 * ring from `*r` up to `w`. `*r` is advanced past everything consumed.
 * Returns the number of bytes written to `dst`.
 *
 * Records are never split. If the ring does not hold a well-formed record
 * at `*r` (which would mean memory corruption), everything up to `w` is
 * discarded.
 */
uint32_t audiopack_drain(const ring_t *rg, uint32_t *r, uint32_t w,
                         uint8_t *dst, uint32_t cap);

#endif
