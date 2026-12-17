#include <pspkernel.h>
#include <pspsdk.h>
#include <pspdisplay.h>
#include <pspdisplay_kernel.h>
#include <string.h>
#include "../protocol/pspprojector_proto.h"
#include "convert.h"
#include "mem.h"
#include "pace.h"
#include "video.h"

#define SCREEN_W            480
#define SCREEN_H            272

/* Each strip is one USB transfer: packet header, video header, pixel rows. */
#define STRIP_HDR           (PPJ_PKT_HDR_SIZE + PPJ_VIDEO_HDR_SIZE)
#define STRIP_PIXELS_MAX    32640
#define STRIP_STRIDE        ((STRIP_HDR + STRIP_PIXELS_MAX + 63) & ~63)
#define MAX_STRIPS          16

#define CAP_FULL32          (16 * STRIP_STRIDE)     /* 480x272, 4 bytes/px  */
#define CAP_FULL16          (8 * STRIP_STRIDE)      /* 480x272, 2 bytes/px  */
#define CAP_HALF16          (2 * STRIP_STRIDE)      /* 240x136, 2 bytes/px  */

#define MB                  (1024 * 1024)

enum { SLOT_FREE = 0, SLOT_READY, SLOT_TAKEN };

typedef struct {
    u8 *buf;
    volatile int state;
    u32 frame;
    int nstrips;
} slot_t;

static struct {
    mem_block mem;
    slot_t slot[2];
    int nslots;
    u32 slot_cap;               /* bytes per slot                           */
    int state;                  /* PPJ_VIDEO_*                             */
    volatile int on;
    int native32;
    int cached_read;
    u32 fps_div;
    u32 last_vcount;
    u32 frame;
    u32 capture_us;
    u32 torn;
    u32 torn_run;               /* grabs thrown away in a row               */
    /* Memory the frame buffer may legally live in (physical addresses). */
    u32 user_start, user_end;
    /*
     * Which buffer is on the screen and when that changed (see pace.h).
     * Written by the capture and the sender thread, with interrupts off.
     */
    pace_t pace;
    u32 grab_flips;             /* flip counter at the frame last sent      */
    int grabbed;                /* a frame has been sent since START        */
    u32 same;                   /* vblanks passed over: nothing new to copy */
    int capped;                 /* rest after each grab (see pace.h)        */
    int resting;
    u32 rest_until;
} g;

/* Possibly torn grabs discarded in a row before one is sent anyway. */
#define TORN_RUN_MAX    3

typedef struct {
    u32 phys;                   /* physical address of the first pixel      */
    int pitch;                  /* pixels per row in memory                 */
    int fmt;                    /* PSP_DISPLAY_PIXEL_FORMAT_*               */
} fb_t;

/* The buffer the display is showing. Returns 0 if there is none. */
static int displayed(void **top, int *pitch, int *fmt)
{
    int sync = 0;

    *top = NULL;
    /* Level 0 is set by the system (HOME screen, dialogs); 2 by the game. */
    if (sceDisplayGetFrameBufferInternal(0, top, pitch, fmt, &sync) < 0)
        *top = NULL;
    if (*top == NULL) {
        if (sceDisplayGetFrameBufferInternal(2, top, pitch, fmt, &sync) < 0)
            return 0;
    }
    return *top != NULL;
}

/*
 * Note which buffer is on the screen. Returns the flips counted so far, and
 * in `same` whether the picture is the one of the frame last sent.
 */
static u32 note_display(u32 phys, u32 vcount, int *same)
{
    int intr = pspSdkDisableInterrupts();
    u32 flips = pace_note(&g.pace, phys, vcount);

    if (same != NULL)
        *same = g.grabbed && pace_same(&g.pace, g.grab_flips, vcount);
    pspSdkEnableInterrupts(intr);
    return flips;
}

void video_watch(void)
{
    void *top;
    int pitch = 0, fmt = 0;

    if (g.on && displayed(&top, &pitch, &fmt))
        note_display((u32)top & 0x1FFFFFFF, sceDisplayGetVcount(), NULL);
}

/* Layout of the frame the display is showing. Returns 0 if unusable. */
static int query_fb(fb_t *fb)
{
    void *top = NULL;
    int pitch = 0, fmt = 0;
    u32 phys, bytes, end;

    if (!displayed(&top, &pitch, &fmt))
        return 0;
    if (fmt < PSP_DISPLAY_PIXEL_FORMAT_565 || fmt > PSP_DISPLAY_PIXEL_FORMAT_8888)
        return 0;
    /* The converters read whole 32-bit words, so rows must be word-aligned. */
    if (pitch < SCREEN_W || pitch > 1024 || (pitch & 3))
        return 0;

    phys = (u32)top & 0x1FFFFFFF;
    if (phys & 3)
        return 0;
    bytes = (u32)pitch * SCREEN_H * ((fmt == PSP_DISPLAY_PIXEL_FORMAT_8888) ? 4 : 2);
    end = phys + bytes;

    /* Video memory (and its mirrors), or the game's own RAM. */
    if (!(phys >= 0x04000000 && end <= 0x04800000) &&
        !(phys >= g.user_start && end <= g.user_end))
        return 0;

    fb->phys = phys;
    fb->pitch = pitch;
    fb->fmt = fmt;
    return 1;
}

static void put_headers(u8 *strip, u32 frame, u32 time_us, u32 vcount,
                        int w, int h, int y, int rows, int fmt, int flags,
                        u32 pixel_bytes)
{
    ppj_pkt_hdr *ph = (ppj_pkt_hdr *)strip;
    ppj_video_hdr *vh = (ppj_video_hdr *)(strip + PPJ_PKT_HDR_SIZE);
    u32 length = PPJ_VIDEO_HDR_SIZE + pixel_bytes;

    ph->magic = PPJ_PKT_MAGIC;
    ph->type = PPJ_PKT_VIDEO;
    ph->flags = 0;
    /* Never let a transfer be a whole number of USB packets. */
    ph->pad = ((PPJ_PKT_HDR_SIZE + length) & 63) ? 0 : 4;
    ph->length = length;
    ph->seq = 0;                /* filled in by the sender                  */

    vh->frame = frame;
    vh->time_us = time_us;
    vh->width = w;
    vh->height = h;
    vh->y = y;
    vh->rows = rows;
    vh->format = fmt;
    vh->flags = flags;
    vh->vcount = (u16)vcount;
}

/*
 * Write back and drop the CPU cache's copy of a memory range. Done in pieces
 * because the kernel routine treats ranges of 64 KB and more by a different
 * method (it compares cache tags with the given address), which cannot be
 * relied on for kernel-segment addresses.
 */
static void flush_range(const u8 *p, u32 bytes)
{
    while (bytes) {
        u32 n = (bytes > 0x8000) ? 0x8000 : bytes;

        sceKernelDcacheWritebackInvalidateRange(p, n);
        p += n;
        bytes -= n;
    }
}

/* Copy the displayed frame into `s`. Returns 1 on success. */
static int grab(slot_t *s, const fb_t *fb, u32 frame, u32 vcount)
{
    /*
     * By default the frame buffer is read around the CPU cache. The graphics
     * chip writes video memory behind the cache's back, so reading through
     * the cache could pick up stale lines and, worse, leave lines in the
     * cache that are stale by the time the game touches them. Read this way,
     * the picture is exactly what the screen shows and the cache is not
     * involved at all.
     */
    const u8 *src = (const u8 *)(fb->phys | (g.cached_read ? 0x80000000 : 0xA0000000));
    int src_bpp = (fb->fmt == PSP_DISPLAY_PIXEL_FORMAT_8888) ? 4 : 2;
    u32 src_stride = (u32)fb->pitch * src_bpp;
    int half = (g.state == PPJ_VIDEO_HALF);
    int out_w = half ? SCREEN_W / 2 : SCREEN_W;
    int out_h = half ? SCREEN_H / 2 : SCREEN_H;
    int out_bpp, out_fmt, rows_per_strip, nstrips, i, y;
    u32 row_bytes, time_us;

    if (src_bpp == 4) {
        if (!half && g.native32 && g.slot_cap >= CAP_FULL32) {
            out_bpp = 4;
            out_fmt = PPJ_FMT_8888;
        } else {
            out_bpp = 2;
            out_fmt = PPJ_FMT_565;
        }
    } else {
        out_bpp = 2;
        out_fmt = fb->fmt;      /* the 16-bit formats share their numbers   */
    }

    row_bytes = (u32)out_w * out_bpp;
    rows_per_strip = STRIP_PIXELS_MAX / row_bytes;
    nstrips = (out_h + rows_per_strip - 1) / rows_per_strip;
    if (rows_per_strip < 1 || nstrips > MAX_STRIPS ||
        (u32)nstrips * STRIP_STRIDE > g.slot_cap)
        return 0;

    time_us = sceKernelGetSystemTimeLow();

    /*
     * Cached reading: drop any cached copy of the source rows first, and
     * again afterwards so no stale lines are left for the game to trip over.
     * Write-back-and-invalidate never discards data the game wrote itself.
     */
    if (g.cached_read)
        flush_range(src, src_stride * SCREEN_H);

    for (i = 0, y = 0; i < nstrips; i++, y += rows_per_strip) {
        u8 *strip = s->buf + (u32)i * STRIP_STRIDE;
        u8 *dst = strip + STRIP_HDR;
        int rows = (out_h - y < rows_per_strip) ? (out_h - y) : rows_per_strip;
        int flags = (i == 0 ? PPJ_VF_FIRST : 0) |
                    (i == nstrips - 1 ? PPJ_VF_LAST : 0);
        const u8 *srow = src + (u32)(half ? y * 2 : y) * src_stride;

        put_headers(strip, frame, time_us, vcount, out_w, out_h, y, rows,
                    out_fmt, flags, (u32)rows * row_bytes);

        if (half) {
            if (src_bpp == 4)
                conv_half_8888_to_565(srow, src_stride, dst, out_w, rows);
            else
                conv_half16(srow, src_stride, dst, out_w, rows);
        } else if (src_bpp == 2) {
            conv_copy16(srow, src_stride, dst, out_w, rows);
        } else if (out_bpp == 4) {
            conv_copy32(srow, src_stride, dst, out_w, rows);
        } else {
            conv_8888_to_565(srow, src_stride, dst, out_w, rows);
        }
    }

    if (g.cached_read)
        flush_range(src, src_stride * SCREEN_H);

    s->nstrips = nstrips;
    return 1;
}

int video_capture_tick(void)
{
    fb_t fb, fb2;
    slot_t *s = NULL;
    u32 vcount, t0, t1, flips, flips2;
    int i, same;

    if (!g.on)
        return 0;
    vcount = sceDisplayGetVcount();
    if (vcount - g.last_vcount < g.fps_div)
        return 0;
    for (i = 0; i < g.nslots; i++) {
        if (g.slot[i].state == SLOT_FREE) {
            s = &g.slot[i];
            break;
        }
    }
    if (s == NULL)
        return 0;               /* the sender is still busy                 */
    if (!query_fb(&fb))
        return 0;

    /*
     * The game has put up no new picture since the last frame: there is
     * nothing to copy. So a game that shows fewer pictures than the stream
     * asks for is not copied more often than it draws, and a copy begins
     * right after a picture was put up, when the next one is furthest away.
     */
    flips = note_display(fb.phys, vcount, &same);
    if (same) {
        g.same++;
        return 0;
    }

    t0 = sceKernelGetSystemTimeLow();
    if (g.resting) {
        if (pace_resting(t0, g.rest_until))
            return 0;
        g.resting = 0;
    }
    if (!grab(s, &fb, g.frame + 1, vcount))
        return 0;
    t1 = sceKernelGetSystemTimeLow();
    if (g.capped) {
        g.rest_until = pace_rest_until(t0, t1);
        g.resting = 1;
    }

    /*
     * This thread may have been preempted while copying. If the game put up
     * another picture meanwhile, it may also have started drawing into the
     * buffer just copied, so the copy is thrown away rather than sent as a
     * torn frame. The flip counter tells: the sender thread watches the
     * screen too, so a second flip back to the same buffer is not missed,
     * and a copy that merely took long is kept. A changed layout always
     * means a useless copy. When every copy is like that (seen on hardware
     * while the HOME menu is open; a game that flips every vblank while a
     * copy takes longer than one) the picture would freeze, so after
     * TORN_RUN_MAX discards in a row the next such copy is sent.
     */
    if (!query_fb(&fb2) || fb2.fmt != fb.fmt || fb2.pitch != fb.pitch) {
        g.torn++;
        return -1;
    }
    flips2 = note_display(fb2.phys, sceDisplayGetVcount(), NULL);
    if (flips2 != flips && g.torn_run < TORN_RUN_MAX) {
        g.torn++;
        g.torn_run++;
        return -1;
    }
    g.torn_run = 0;

    g.capture_us = t1 - t0;
    g.last_vcount = vcount;
    g.grab_flips = flips2;
    g.grabbed = 1;
    g.frame++;
    s->frame = g.frame;
    s->state = SLOT_READY;
    return 1;
}

int video_take_ready(void)
{
    int i, best = -1;

    for (i = 0; i < g.nslots; i++) {
        if (g.slot[i].state != SLOT_READY)
            continue;
        if (best < 0 || (int)(g.slot[i].frame - g.slot[best].frame) < 0)
            best = i;
    }
    if (best >= 0)
        g.slot[best].state = SLOT_TAKEN;
    return best;
}

int video_strip_count(int slot)
{
    return g.slot[slot].nstrips;
}

void *video_strip(int slot, int i)
{
    return g.slot[slot].buf + (u32)i * STRIP_STRIDE;
}

void video_done(int slot)
{
    g.slot[slot].state = SLOT_FREE;
}

static int try_alloc(u32 slot_cap, int nslots, int partition, u32 reserve)
{
    if (mem_alloc(&g.mem, "PSPProjectorVideo", slot_cap * nslots, partition, reserve) < 0)
        return 0;
    g.slot_cap = slot_cap;
    g.nslots = nslots;
    return 1;
}

int video_start(int native32, unsigned int fps_div, int allow_user, int cached_read,
                int capped)
{
    unsigned int start, size;
    int i;

    video_disable();
    video_release();

    g.native32 = native32;
    g.cached_read = cached_read;
    g.fps_div = (fps_div < 1) ? 1 : (fps_div > 6 ? 6 : fps_div);

    /* Where a frame buffer outside video memory may live. */
    g.user_start = 0x08800000;
    g.user_end = 0x0A000000;
    if (mem_partition_range(MEM_PART_USER, &start, &size)) {
        g.user_start = start;
        g.user_end = start + size;
    }

    g.state = PPJ_VIDEO_FULL;
    if (native32 && try_alloc(CAP_FULL32, 2, MEM_PART_EXTRA, 1 * MB)) {
        /* two 32-bit frames in the spare memory of a PSP-2000 or later */
    } else if (try_alloc(CAP_FULL16, 2, MEM_PART_EXTRA, 1 * MB)) {
    } else if (try_alloc(CAP_FULL16, 1, MEM_PART_EXTRA, 256 * 1024)) {
    } else if (try_alloc(CAP_FULL16, 1, MEM_PART_KERNEL, 1 * MB)) {
    } else if (allow_user && try_alloc(CAP_FULL16, 1, MEM_PART_USER, 3 * MB)) {
    } else {
        g.state = PPJ_VIDEO_HALF;
        if (try_alloc(CAP_HALF16, 1, MEM_PART_KERNEL, 512 * 1024)) {
        } else if (allow_user && try_alloc(CAP_HALF16, 1, MEM_PART_USER, 1 * MB)) {
        } else {
            g.state = PPJ_VIDEO_NOMEM;
            g.nslots = 0;
            return g.state;
        }
    }

    for (i = 0; i < 2; i++) {
        /* Use the cached kernel view of the block, whatever its partition. */
        g.slot[i].buf = (i < g.nslots)
            ? (u8 *)((((u32)g.mem.ptr + (u32)i * g.slot_cap) & 0x1FFFFFFF) | 0x80000000)
            : NULL;
        g.slot[i].state = SLOT_FREE;
        g.slot[i].frame = 0;
        g.slot[i].nstrips = 0;
    }
    g.frame = 0;
    g.capture_us = 0;
    g.torn = 0;
    g.torn_run = 0;
    pace_reset(&g.pace);
    g.grab_flips = 0;
    g.grabbed = 0;
    g.same = 0;
    g.capped = capped;
    g.resting = 0;
    g.rest_until = 0;
    g.last_vcount = sceDisplayGetVcount() - g.fps_div;
    g.on = 1;
    return g.state;
}

void video_disable(void)
{
    g.on = 0;
}

void video_release(void)
{
    g.nslots = 0;
    g.slot[0].buf = NULL;
    g.slot[1].buf = NULL;
    g.slot[0].state = SLOT_FREE;
    g.slot[1].state = SLOT_FREE;
    mem_free(&g.mem);
    g.state = PPJ_VIDEO_OFF;
}

int video_state(void)
{
    return g.state;
}

int video_partition(void)
{
    return g.mem.partition;
}

unsigned int video_capture_us(void)
{
    return g.capture_us;
}

unsigned int video_torn(void)
{
    return g.torn;
}

unsigned int video_flips(void)
{
    return g.pace.flips;
}

unsigned int video_same(void)
{
    return g.same;
}
