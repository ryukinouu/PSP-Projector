/*
 * Host-side tests for the plugin code that has no PSP dependencies:
 * the audio ring, the audio packet builder, the pixel converters and the
 * pacing of the screen copies.
 *
 * Build with -fsanitize=address,undefined so that any out-of-bounds access
 * fails the run.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../protocol/pspprojector_proto.h"
#include "../plugin/ring.h"
#include "../plugin/audiopack.h"
#include "../plugin/convert.h"
#include "../plugin/pace.h"

static int g_fail;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

static uint32_t g_seed = 12345;

static uint32_t rnd(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed >> 8;
}

/* ---- protocol structure sizes ------------------------------------------- */

static void test_sizes(void)
{
    CHECK(sizeof(ppj_pkt_hdr) == PPJ_PKT_HDR_SIZE);
    CHECK(sizeof(ppj_info) == PPJ_INFO_SIZE);
    CHECK(sizeof(ppj_stats) == PPJ_STATS_SIZE);
    CHECK(sizeof(ppj_stats_more) == PPJ_STATS_MORE_SIZE);
    CHECK(sizeof(ppj_video_hdr) == PPJ_VIDEO_HDR_SIZE);
    CHECK(sizeof(ppj_audio_rec) == PPJ_AUDIO_REC_SIZE);
    CHECK(sizeof(ppj_cmd) == PPJ_CMD_SIZE);
    CHECK(sizeof(ppj_bye) == 4);
}

/* ---- ring ---------------------------------------------------------------- */

/* Random puts and gets checked against a plain byte queue. */
static void test_ring_model(uint32_t size)
{
    uint8_t *buf = malloc(size);
    uint8_t *model = malloc(1 << 20);
    uint32_t mhead = 0, mtail = 0;      /* model queue: [mhead, mtail)       */
    ring_t rg;
    int iter;

    ring_init(&rg, buf, size);
    for (iter = 0; iter < 20000; iter++) {
        if (rnd() % 3) {
            uint8_t hdr[16], data[300];
            uint32_t hl = rnd() % 17, dl = rnd() % 301, i;
            uint32_t used = ring_span(&rg, rg.r, rg.w);
            int ok;

            for (i = 0; i < hl; i++) hdr[i] = (uint8_t)rnd();
            for (i = 0; i < dl; i++) data[i] = (uint8_t)rnd();
            ok = ring_put(&rg, hdr, hl, data, dl);
            CHECK(ok == (hl + dl <= size - 1 - used));
            if (ok) {
                if (mtail + hl + dl > (1 << 20)) {
                    memmove(model, model + mhead, mtail - mhead);
                    mtail -= mhead;
                    mhead = 0;
                }
                memcpy(model + mtail, hdr, hl);
                memcpy(model + mtail + hl, data, dl);
                mtail += hl + dl;
            }
        } else {
            uint8_t out[400];
            uint32_t used = ring_span(&rg, rg.r, rg.w);
            uint32_t n = used ? rnd() % (used > 400 ? 401 : used + 1) : 0;

            ring_copy_out(&rg, rg.r, out, n);
            CHECK(memcmp(out, model + mhead, n) == 0);
            rg.r = ring_advance(&rg, rg.r, n);
            mhead += n;
        }
        CHECK(ring_span(&rg, rg.r, rg.w) == mtail - mhead);
        CHECK(rg.r < size && rg.w < size);
    }
    free(model);
    free(buf);
}

static void test_ring_edges(void)
{
    uint8_t buf[32], a[40], out[40];
    ring_t rg;
    int i;

    for (i = 0; i < 40; i++) a[i] = (uint8_t)(i + 1);

    ring_init(&rg, buf, sizeof(buf));
    CHECK(ring_span(&rg, rg.r, rg.w) == 0);
    CHECK(ring_put(&rg, a, 16, a + 16, 16) == 0);       /* 32 > capacity 31  */
    CHECK(ring_put(&rg, a, 16, a + 16, 15) == 1);       /* exactly full      */
    CHECK(ring_span(&rg, rg.r, rg.w) == 31);
    CHECK(ring_put(&rg, a, 1, a, 0) == 0);              /* full              */
    ring_copy_out(&rg, rg.r, out, 31);
    CHECK(memcmp(out, a, 31) == 0);
    rg.r = ring_advance(&rg, rg.r, 31);
    CHECK(rg.r == rg.w);

    /* A write that ends exactly on the last byte wraps the index to 0. */
    ring_init(&rg, buf, sizeof(buf));
    rg.r = rg.w = 20;
    CHECK(ring_put(&rg, a, 4, a + 4, 8) == 1);
    CHECK(rg.w == 0);
    ring_copy_out(&rg, 20, out, 12);
    CHECK(memcmp(out, a, 12) == 0);

    /* Header split across the end. */
    ring_init(&rg, buf, sizeof(buf));
    rg.r = rg.w = 30;
    CHECK(ring_put(&rg, a, 8, a + 8, 8) == 1);
    CHECK(rg.w == 14);
    ring_copy_out(&rg, 30, out, 16);
    CHECK(memcmp(out, a, 16) == 0);

    /* Zero-length pieces are harmless. */
    CHECK(ring_put(&rg, a, 0, a, 0) == 1);
    CHECK(rg.w == 14);
}

/* ---- audio packet builder ------------------------------------------------ */

static uint32_t put_record(ring_t *rg, int ch, int mono, uint32_t samples, uint16_t call)
{
    ppj_audio_rec rec;
    uint8_t data[PPJ_AUDIO_MAX_SAMPLES * 4];
    uint32_t bytes = samples * (mono ? 2 : 4), i;

    memset(&rec, 0, sizeof(rec));
    rec.channel = (uint8_t)ch;
    rec.flags = mono ? PPJ_AF_MONO : 0;
    rec.samples = (uint16_t)samples;
    rec.freq = 44100;
    rec.call = call;
    for (i = 0; i < bytes; i++)
        data[i] = (uint8_t)(call + i);
    return ring_put(rg, &rec, sizeof(rec), data, bytes) ? sizeof(rec) + bytes : 0;
}

/* Walk a payload and verify every record in it. Returns the record count. */
static int verify_payload(const uint8_t *p, uint32_t len, uint16_t *next_call)
{
    uint32_t pos = 0;
    int n = 0;

    while (pos < len) {
        ppj_audio_rec rec;
        uint32_t bytes, i;

        CHECK(len - pos >= sizeof(rec));
        if (len - pos < sizeof(rec))
            return n;
        memcpy(&rec, p + pos, sizeof(rec));
        bytes = (uint32_t)rec.samples * ((rec.flags & PPJ_AF_MONO) ? 2 : 4);
        CHECK(rec.samples > 0 && rec.samples <= PPJ_AUDIO_MAX_SAMPLES);
        CHECK(rec.call == *next_call);
        CHECK(pos + sizeof(rec) + bytes <= len);
        if (pos + sizeof(rec) + bytes > len)
            return n;
        for (i = 0; i < bytes; i++) {
            if (p[pos + sizeof(rec) + i] != (uint8_t)(rec.call + i)) {
                CHECK(!"record data mismatch");
                break;
            }
        }
        pos += sizeof(rec) + bytes;
        (*next_call)++;
        n++;
    }
    return n;
}

static void test_audiopack(void)
{
    enum { RING = 9000, CAP = 5000 };
    uint8_t *buf = malloc(RING);
    uint8_t *dst = malloc(CAP);
    ring_t rg;
    uint16_t wcall = 0, rcall = 0;
    int iter, written = 0, readn = 0;

    ring_init(&rg, buf, RING);

    /* Empty ring gives nothing. */
    {
        uint32_t r = rg.r;
        CHECK(audiopack_drain(&rg, &r, rg.w, dst, CAP) == 0);
        CHECK(r == rg.r);
    }

    for (iter = 0; iter < 20000; iter++) {
        int k, burst = rnd() % 4;

        for (k = 0; k < burst; k++) {
            uint32_t samples = 1 + rnd() % PPJ_AUDIO_MAX_SAMPLES;
            if (put_record(&rg, rnd() % PPJ_AUDIO_CHANNELS, rnd() & 1, samples, wcall)) {
                wcall++;
                written++;
            }
        }
        if (rnd() & 1) {
            uint32_t r = rg.r, w = rg.w;
            uint32_t cap = (rnd() & 3) ? CAP : 16 + rnd() % 600;
            uint32_t out = audiopack_drain(&rg, &r, w, dst, cap);

            CHECK(out <= cap);
            readn += verify_payload(dst, out, &rcall);
            CHECK(ring_span(&rg, rg.r, r) <= ring_span(&rg, rg.r, w));
            rg.r = r;
        }
    }
    /* Drain what is left; everything written must come out, in order. */
    for (;;) {
        uint32_t r = rg.r;
        uint32_t out = audiopack_drain(&rg, &r, rg.w, dst, CAP);
        if (out == 0) {
            CHECK(r == rg.w);
            break;
        }
        readn += verify_payload(dst, out, &rcall);
        rg.r = r;
    }
    CHECK(written == readn);
    CHECK(written > 1000);

    /* A record that can never fit the destination must not loop or split. */
    ring_init(&rg, buf, RING);
    CHECK(put_record(&rg, 0, 0, 1024, 0) != 0);
    {
        uint32_t r = rg.r;
        CHECK(audiopack_drain(&rg, &r, rg.w, dst, 100) == 0);
        CHECK(r == rg.r);       /* left in place for a bigger buffer         */
    }

    /* Garbage in the ring is discarded, never read out of bounds. */
    for (iter = 0; iter < 2000; iter++) {
        uint32_t i, r, out;

        for (i = 0; i < RING; i++)
            buf[i] = (uint8_t)rnd();
        rg.r = rnd() % RING;
        rg.w = rnd() % RING;
        r = rg.r;
        out = audiopack_drain(&rg, &r, rg.w, dst, CAP);
        CHECK(out <= CAP);
        CHECK(r < RING);
        CHECK(ring_span(&rg, rg.r, r) <= ring_span(&rg, rg.r, rg.w));
    }

    free(dst);
    free(buf);
}

/* ---- pixel conversion ---------------------------------------------------- */

static uint16_t ref565(uint32_t p)
{
    uint32_t r = p & 0xFF, g = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
    return (uint16_t)((r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11));
}

#define GUARD 64

static void test_convert_case(uint32_t w, uint32_t h, uint32_t pitch)
{
    uint32_t stride32 = pitch * 4, stride16 = pitch * 2;
    uint32_t *src32 = malloc(stride32 * h);
    uint16_t *src16 = malloc(stride16 * h);
    uint8_t *dst = malloc(w * h * 4 + 2 * GUARD);
    uint8_t *d = dst + GUARD;
    uint32_t x, y, i;

    for (i = 0; i < pitch * h; i++) {
        src32[i] = (rnd() << 8) ^ rnd();
        src16[i] = (uint16_t)rnd();
    }

#define RESET() memset(dst, 0xA5, w * h * 4 + 2 * GUARD)
#define GUARDS_OK(bytes) do { \
        for (i = 0; i < GUARD; i++) { \
            CHECK(dst[i] == 0xA5); \
            CHECK(d[(bytes) + i] == 0xA5); \
        } \
    } while (0)

    RESET();
    conv_copy16(src16, stride16, d, w, h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (((uint16_t *)d)[y * w + x] != src16[y * pitch + x]) { CHECK(!"copy16"); y = h; break; }
    GUARDS_OK(w * h * 2);

    RESET();
    conv_copy32(src32, stride32, d, w, h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (((uint32_t *)d)[y * w + x] != src32[y * pitch + x]) { CHECK(!"copy32"); y = h; break; }
    GUARDS_OK(w * h * 4);

    RESET();
    conv_8888_to_565(src32, stride32, d, w, h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (((uint16_t *)d)[y * w + x] != ref565(src32[y * pitch + x])) { CHECK(!"8888_to_565"); y = h; break; }
    GUARDS_OK(w * h * 2);

    RESET();
    conv_half16(src16, stride16, d, w / 2, h / 2);
    for (y = 0; y < h / 2; y++)
        for (x = 0; x < w / 2; x++)
            if (((uint16_t *)d)[y * (w / 2) + x] != src16[(y * 2) * pitch + x * 2]) { CHECK(!"half16"); y = h; break; }
    GUARDS_OK((w / 2) * (h / 2) * 2);

    RESET();
    conv_half_8888_to_565(src32, stride32, d, w / 2, h / 2);
    for (y = 0; y < h / 2; y++)
        for (x = 0; x < w / 2; x++)
            if (((uint16_t *)d)[y * (w / 2) + x] != ref565(src32[(y * 2) * pitch + x * 2])) { CHECK(!"half8888"); y = h; break; }
    GUARDS_OK((w / 2) * (h / 2) * 2);

    free(dst);
    free(src16);
    free(src32);
}

static void test_convert(void)
{
    /* Known colours: pure red, green, blue, white. */
    uint32_t px[4] = { 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFFFFFFFF };
    uint16_t out[4];

    conv_8888_to_565(px, 16, out, 4, 1);
    CHECK(out[0] == 0x001F);
    CHECK(out[1] == 0x07E0);
    CHECK(out[2] == 0xF800);
    CHECK(out[3] == 0xFFFF);

    test_convert_case(480, 272, 512);   /* the real screen                   */
    test_convert_case(480, 34, 512);    /* one 16-bit strip                  */
    test_convert_case(480, 17, 512);    /* one 32-bit strip                  */
    test_convert_case(480, 272, 480);   /* no padding between rows           */
    test_convert_case(480, 4, 1024);
    test_convert_case(4, 2, 4);         /* shorter than the unrolled loops   */
    test_convert_case(12, 4, 16);
    test_convert_case(20, 6, 32);
}

/* ---- pace ----------------------------------------------------------------- */

#define BUF_A 0x04000000u
#define BUF_B 0x04088000u

/*
 * The capture thread's choice at each of `vblanks` vblanks, for a game that
 * puts up another picture every `every` vblanks (0: never, it draws into the
 * one buffer). Returns the number of copies made.
 */
static int pace_copies(uint32_t every, uint32_t vblanks)
{
    pace_t p;
    uint32_t v, grab_flips = 0;
    int grabbed = 0, copies = 0;

    pace_reset(&p);
    for (v = 1000; v < 1000 + vblanks; v++) {
        uint32_t buf = (every && (((v - 1000) / every) & 1)) ? BUF_B : BUF_A;
        uint32_t flips = pace_note(&p, buf, v);

        if (grabbed && pace_same(&p, grab_flips, v))
            continue;
        copies++;
        grab_flips = flips;
        grabbed = 1;
    }
    return copies;
}

static void test_pace(void)
{
    pace_t p;
    uint32_t n, v;

    /* One copy for each picture of the game, whatever its frame rate (a copy at
       every vblank only until the game is known to flip). */
    CHECK(pace_copies(1, 600) == 600);
    CHECK(pace_copies(2, 600) >= 300 && pace_copies(2, 600) <= 300 + 2 * PACE_MIN_FLIPS);
    CHECK(pace_copies(3, 600) >= 200 && pace_copies(3, 600) <= 200 + 3 * PACE_MIN_FLIPS);
    CHECK(pace_copies(6, 600) >= 100 && pace_copies(6, 600) <= 100 + 6 * PACE_MIN_FLIPS);
    /* A game that never flips is copied by the clock. */
    CHECK(pace_copies(0, 600) == 600);
    /* So is one that flips too rarely to tell anything. */
    CHECK(pace_copies(PACE_FRESH_VBLANKS * 2, 600) > 300);

    /* A game that stops flipping (a loading screen) is copied by the clock again
       after a moment, and by its flips once they come back. */
    pace_reset(&p);
    n = 0;
    for (v = 0; v < 20; v++)
        n = pace_note(&p, (v & 1) ? BUF_B : BUF_A, v);
    CHECK(n == 20);
    CHECK(pace_same(&p, n, 20));
    CHECK(pace_same(&p, n, 19 + PACE_FRESH_VBLANKS - 1));
    CHECK(!pace_same(&p, n, 19 + PACE_FRESH_VBLANKS));
    CHECK(pace_note(&p, BUF_B, 500) == n);
    CHECK(!pace_same(&p, n, 500));
    CHECK(pace_note(&p, BUF_A, 501) == n + 1);
    CHECK(pace_same(&p, n + 1, 501) && !pace_same(&p, n, 501));

    /* The vblank counter wraps around. */
    pace_reset(&p);
    for (v = 0; v < 8; v++)
        n = pace_note(&p, (v & 1) ? BUF_B : BUF_A, 0xFFFFFFF8u + v);
    CHECK(pace_same(&p, n, 3));
    CHECK(!pace_same(&p, n, PACE_FRESH_VBLANKS));

    /* A flip to the other buffer and back while a copy runs: the address is the
       same afterwards, the count is not (the sender thread saw the other one). */
    pace_reset(&p);
    for (v = 0; v < 8; v++)
        pace_note(&p, (v & 1) ? BUF_B : BUF_A, v);
    n = pace_note(&p, BUF_A, 8);
    pace_note(&p, BUF_B, 9);
    CHECK(pace_note(&p, BUF_A, 10) == n + 2);

    /* The rest after a copy: twice as long as the copy took, within a limit. */
    CHECK(pace_rest_until(1000, 21000) == 61000);
    CHECK(pace_resting(60999, 61000) && !pace_resting(61000, 61000) && !pace_resting(90000, 61000));
    CHECK(pace_rest_until(0, 1000000) == 1000000 + PACE_REST_MAX_US);
    CHECK(pace_rest_until(0xFFFFF000u, 0x00000800u) == 0x00003800u);
    CHECK(pace_resting(0xFFFFFFF0u, 0x00003800u) && !pace_resting(0x00003800u, 0x00003800u));
}

int main(void)
{
    test_sizes();
    test_pace();
    test_ring_edges();
    test_ring_model(64);
    test_ring_model(257);
    test_ring_model(4096);
    test_audiopack();
    test_convert();

    if (g_fail) {
        printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("all plugin tests passed\n");
    return 0;
}
