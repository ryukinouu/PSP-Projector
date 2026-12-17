#include "../protocol/pspprojector_proto.h"
#include "audiopack.h"

uint32_t audiopack_drain(const ring_t *rg, uint32_t *r, uint32_t w,
                         uint8_t *dst, uint32_t cap)
{
    uint32_t pos = *r;
    uint32_t used = ring_span(rg, pos, w);
    uint32_t out = 0;

    while (used >= PPJ_AUDIO_REC_SIZE) {
        ppj_audio_rec rec;
        uint32_t total;

        ring_copy_out(rg, pos, &rec, PPJ_AUDIO_REC_SIZE);
        total = PPJ_AUDIO_REC_SIZE +
                (uint32_t)rec.samples * ((rec.flags & PPJ_AF_MONO) ? 2 : 4);
        if (rec.samples == 0 || rec.samples > PPJ_AUDIO_MAX_SAMPLES ||
            rec.channel >= PPJ_AUDIO_CHANNELS || total > used) {
            pos = w;            /* not a record we wrote: start clean       */
            break;
        }
        if (total > cap - out)
            break;
        ring_copy_out(rg, pos, dst + out, total);
        out += total;
        used -= total;
        pos = ring_advance(rg, pos, total);
    }
    if (used > 0 && used < PPJ_AUDIO_REC_SIZE)
        pos = w;                /* a partial header can only be corruption  */

    *r = pos;
    return out;
}
