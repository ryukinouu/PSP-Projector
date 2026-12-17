/*
 * PSP-Projector - streams the PSP's screen and sound to a PC over USB.
 *
 * Design rules, in order of importance:
 *   1. Never disturb the game. No firmware code is patched, no hardware
 *      register is written, no memory is used that was not allocated, and
 *      while no PC is streaming the plugin holds no buffers and does no work.
 *   2. Fail quietly. Whatever goes wrong (no memory, no USB, unknown
 *      firmware), the plugin gives up that feature and the game goes on.
 *   3. Nothing the game depends on can block: every wait on USB or on
 *      another thread has a timeout, and nothing is retried in a tight loop.
 *
 * Threads:
 *   sender  (high priority, almost always asleep): USB events, commands from
 *           the PC, sending audio and video packets.
 *   capture (low priority): copies the frame buffer after a vblank, when
 *           the game has put up a new picture. It runs below the game's
 *           threads by default, so a busy game costs the stream frames
 *           instead of the stream costing the game speed. If the PC asks for
 *           it to run ahead of them, it rests after each copy for twice as
 *           long as the copy took.
 */
#include <pspkernel.h>
#include <pspsdk.h>
#include <pspdisplay.h>
#include <pspsysmem_kernel.h>
#include <string.h>
#include "../protocol/pspprojector_proto.h"
#include "usb.h"
#include "mem.h"
#include "video.h"
#include "audio.h"
#include "threads.h"
#include "game.h"

PSP_MODULE_INFO("PSPProjector", PSP_MODULE_KERNEL, 1, 0);

#define SENDER_PRIO         14
#define CAPTURE_PRIO        40      /* default: below typical game threads  */

#define RETRY_DELAY_US      (3 * 1000 * 1000)
#define RETRY_DELAY_MAX_US  (60 * 1000 * 1000)
#define IDLE_WAIT_US        (250 * 1000)
#define TICK_US             8000    /* audio is flushed at least this often */
#define STATS_PERIOD_US     (1 * 1000 * 1000)
#define PARK_TIMEOUT_US     (200 * 1000)
#define AUDIO_PKTS_PER_TICK 4
#define GAME_INFOS_MAX      3       /* INFOs sent again in a stream for the
                                       game's code                          */

#define CAP_EV_RUN          1

#define WAIT_MASK (USB_EV_ATTACH | USB_EV_DETACH | USB_EV_RX | USB_EV_FRAME)

static SceUID g_cap_ev = -1;        /* CAP_EV_RUN while video is wanted     */
static SceUID g_cap_sema = -1;      /* held by the capture thread per frame */
static SceUID g_cap_thid = -1;
static int g_cap_prio = CAPTURE_PRIO;

static struct {
    int streaming;
    int free_pending;       /* buffers are still allocated and must go      */
    unsigned int gen;       /* USB attach generation the stream belongs to  */
    u8 flags;               /* PPJ_START_* in effect                       */
    u8 fps_div;
    u32 seq;                /* next packet sequence number                  */
    u32 frames;
    u32 send_us;
    u32 last_stats;
#if PPJ_GAME_REPORT
    u32 game_prefix;        /* the game's code as the last INFO told it     */
    u32 game_number;
    int game_infos;         /* INFOs sent again for it in this stream       */
#endif
} g;

/* Small control packets (INFO, STATS, BYE) are built here. */
static u8 g_small[128] __attribute__((aligned(64)));

/* ---- capture thread ----------------------------------------------------- */

static int capture_thread(SceSize args, void *argp)
{
    int retry = 0, retried, r;

    (void)args; (void)argp;

    for (;;) {
        /* Parked here, using no CPU, unless a stream wants video. */
        if (sceKernelWaitEventFlag(g_cap_ev, CAP_EV_RUN, PSP_EVENT_WAITOR,
                                   NULL, NULL) < 0) {
            sceKernelDelayThread(100 * 1000);
            continue;
        }
        /*
         * One grab per vblank, except right after a grab that was thrown away
         * because the game flipped while it was copied: then once more at
         * once, since the new picture has only just been put up. Without
         * this the grabs can lock into the wrong half of a 30 fps game's
         * frame and every one is thrown away (seen on hardware: no picture
         * for 5 s after plugging the cable in during a game).
         */
        if (!retry && sceDisplayWaitVblankStart() < 0)
            sceKernelDelayThread(16 * 1000);
        retried = retry;
        retry = 0;

        if (sceKernelWaitSema(g_cap_sema, 1, NULL) < 0) {
            sceKernelDelayThread(16 * 1000);
            continue;
        }
        r = video_capture_tick();
        if (r > 0)
            usb_signal(USB_EV_FRAME);
        else if (r < 0 && !retried)
            retry = 1;
        sceKernelSignalSema(g_cap_sema, 1);
    }
    return 0;
}

/*
 * Make sure the capture thread is outside the video buffers. Capture must
 * already be disabled, so once this returns 1 the thread cannot enter them
 * again. Returns 0 if the thread could not be reached in time.
 */
static int capture_parked(void)
{
    SceUInt timeout = PARK_TIMEOUT_US;
    int ok;

    /*
     * The capture thread may be in the middle of a frame while the game
     * keeps it off the CPU; lend it our priority so it can finish.
     */
    sceKernelChangeThreadPriority(g_cap_thid, SENDER_PRIO);
    ok = (sceKernelWaitSema(g_cap_sema, 1, &timeout) >= 0);
    if (ok)
        sceKernelSignalSema(g_cap_sema, 1);
    sceKernelChangeThreadPriority(g_cap_thid, g_cap_prio);
    return ok;
}

/* ---- control packets ---------------------------------------------------- */

static int send_small(int type, const void *payload, u32 length)
{
    ppj_pkt_hdr *ph = (ppj_pkt_hdr *)g_small;
    int ret;

    /* An uncollected transfer may still be reading from g_small. */
    if (!usb_tx_wait_idle())
        return -1;
    ph->magic = PPJ_PKT_MAGIC;
    ph->type = (u8)type;
    ph->flags = 0;
    ph->pad = ((PPJ_PKT_HDR_SIZE + length) & 63) ? 0 : 4;
    ph->length = length;
    ph->seq = g.seq;
    memcpy(g_small + PPJ_PKT_HDR_SIZE, payload, length);
    ret = usb_send(g_small, (int)(PPJ_PKT_HDR_SIZE + length + ph->pad));
    if (ret == 0)
        g.seq++;
    return ret;
}

static int send_info(void)
{
    ppj_info info;
    int ret;

    memset(&info, 0, sizeof(info));
    info.proto_version = PPJ_PROTO_VERSION;
    info.plugin_version = PPJ_PLUGIN_VERSION;
    info.devkit = sceKernelDevkitVersion();
    info.model = (u8)sceKernelGetModel();
    info.usb_speed = (u8)usb_speed();
    info.video_state = (u8)video_state();
    info.audio_state = (u8)audio_state();
    info.video_partition = (u8)video_partition();
    info.audio_partition = (u8)audio_partition();
    info.stream_flags = g.flags;
    info.fps_div = g.fps_div;
    info.free_kernel = mem_free_bytes(MEM_PART_KERNEL);
    info.free_user = mem_free_bytes(MEM_PART_USER);
    info.free_ext = mem_free_bytes(MEM_PART_EXTRA);
    info.time_us = sceKernelGetSystemTimeLow();
#if PPJ_GAME_REPORT
    game_code(&info.game_prefix, &info.game_number);
#endif
    ret = send_small(PPJ_PKT_INFO, &info, PPJ_INFO_SIZE);
#if PPJ_GAME_REPORT
    if (ret == 0) {
        g.game_prefix = info.game_prefix;
        g.game_number = info.game_number;
    }
#endif
    return ret;
}

static int send_stats(void)
{
    /* The statistics, and what plugin 1.1 added to them. */
    struct {
        ppj_stats st;
        ppj_stats_more more;
    } p;
    threads_report tr;

    threads_measure(g_cap_thid, &tr);
    memset(&p, 0, sizeof(p));
    p.st.time_us = sceKernelGetSystemTimeLow();
    p.st.frames = g.frames;
    p.st.audio_records = audio_records();
    p.st.audio_dropped = audio_dropped();
    p.st.capture_us = video_capture_us();
    p.st.send_us = g.send_us;
    p.st.vcount = sceDisplayGetVcount();
    p.st.video_torn = video_torn();
    p.more.game_flips = video_flips();
    p.more.video_same = video_same();
    p.more.busy_prio[0] = tr.busy_prio[0];
    p.more.busy_prio[1] = tr.busy_prio[1];
    p.more.busy_share[0] = tr.busy_share[0];
    p.more.busy_share[1] = tr.busy_share[1];
    p.more.capture_share = tr.capture_share;
    p.more.game_threads = tr.threads;
    return send_small(PPJ_PKT_STATS, &p, PPJ_STATS_SIZE + PPJ_STATS_MORE_SIZE);
}

static int send_bye(u32 reason)
{
    ppj_bye bye;

    bye.reason = reason;
    return send_small(PPJ_PKT_BYE, &bye, sizeof(bye));
}

/* ---- stream control ----------------------------------------------------- */

/*
 * Give the stream's memory back. Two things can still be using it: a USB
 * transfer the PC never collected, and the capture thread. If either is not
 * finished the buffers are kept and the main loop tries again later.
 */
static void release_buffers(void)
{
    g.free_pending = 1;
    /* A transfer nobody is collecting is asked back from the bus driver. */
    if ((usb_tx_busy() && !usb_tx_cancel()) || !capture_parked())
        return;
    video_release();
    audio_release();
    g.free_pending = 0;
}

static void stream_stop(void)
{
    g.streaming = 0;
    g.flags = 0;
    sceKernelClearEventFlag(g_cap_ev, ~CAP_EV_RUN);
    video_disable();
    audio_disable();
    release_buffers();
}

static void stream_start(const ppj_cmd *cmd)
{
    unsigned int prio = (cmd->arg0 >> 8) & 0xFF;
    int allow_user;

    stream_stop();
    if (g.free_pending)
        return;             /* old buffers still in use; the PC asks again  */

    /* The game may not have had its audio driver loaded when we started. */
    audio_install_hooks();

    g.flags = cmd->flags & (PPJ_START_VIDEO | PPJ_START_AUDIO |
                            PPJ_START_NATIVE32 | PPJ_START_USERMEM |
                            PPJ_START_CACHEDFB);
    allow_user = (g.flags & PPJ_START_USERMEM) != 0;
    g.fps_div = (u8)(cmd->arg0 & 0xFF);
    if (g.fps_div < 1)
        g.fps_div = 2;
    if (g.fps_div > 6)
        g.fps_div = 6;

    g_cap_prio = CAPTURE_PRIO;
    if (prio >= PPJ_PRIO_MIN && prio <= PPJ_PRIO_MAX)
        g_cap_prio = (int)prio;
    sceKernelChangeThreadPriority(g_cap_thid, g_cap_prio);

    g.seq = 0;
    g.frames = 0;
    g.send_us = 0;
    g.gen = usb_generation();
    g.last_stats = sceKernelGetSystemTimeLow();
#if PPJ_GAME_REPORT
    g.game_infos = 0;
#endif
    threads_reset();

    if (g.flags & PPJ_START_VIDEO)
        video_start((g.flags & PPJ_START_NATIVE32) != 0, g.fps_div, allow_user,
                    (g.flags & PPJ_START_CACHEDFB) != 0, g_cap_prio < CAPTURE_PRIO);
    if (g.flags & PPJ_START_AUDIO)
        audio_start(allow_user);

    if (send_info() < 0) {
        stream_stop();
        return;
    }
    g.streaming = 1;
    if (video_state() == PPJ_VIDEO_FULL || video_state() == PPJ_VIDEO_HALF)
        sceKernelSetEventFlag(g_cap_ev, CAP_EV_RUN);
}

static void handle_commands(void)
{
    ppj_cmd cmd;
    int n;

    while ((n = usb_poll_rx(&cmd, sizeof(cmd))) > 0) {
        if (n < PPJ_CMD_SIZE || cmd.magic != PPJ_CMD_MAGIC)
            continue;
        switch (cmd.cmd) {
        case PPJ_CMD_HELLO:
            send_info();
            break;
        case PPJ_CMD_START:
            stream_start(&cmd);
            break;
        case PPJ_CMD_STOP:
            stream_stop();
            send_bye(PPJ_BYE_STOPPED);
            break;
        default:
            break;
        }
    }
}

/* Send whatever audio is waiting. Returns < 0 if the link failed. */
static int flush_audio(int max_packets)
{
    while (max_packets-- > 0) {
        int size;
        void *pkt = audio_build_packet(g.seq, &size);

        if (pkt == NULL)
            break;
        if (usb_send(pkt, size) < 0)
            return -1;
        g.seq++;
    }
    return 0;
}

/* One round of streaming work. Returns < 0 if the link failed. */
static int stream_tick(void)
{
    int slot, i, n;
    u32 now;

    if (flush_audio(AUDIO_PKTS_PER_TICK) < 0)
        return -1;

    slot = video_take_ready();
    if (slot >= 0) {
        u32 t0 = sceKernelGetSystemTimeLow();

        n = video_strip_count(slot);
        for (i = 0; i < n; i++) {
            ppj_pkt_hdr *ph = (ppj_pkt_hdr *)video_strip(slot, i);

            ph->seq = g.seq;
            if (usb_send(ph, (int)(PPJ_PKT_HDR_SIZE + ph->length + ph->pad)) < 0)
                return -1;
            g.seq++;
            video_watch();
            /* Keep sound flowing while a frame is on the wire. */
            if (flush_audio(1) < 0)
                return -1;
        }
        video_done(slot);
        g.frames++;
        g.send_us = sceKernelGetSystemTimeLow() - t0;
    }

    now = sceKernelGetSystemTimeLow();
    if (now - g.last_stats >= STATS_PERIOD_US) {
        g.last_stats = now;
        if (send_stats() < 0)
            return -1;
#if PPJ_GAME_REPORT
        /*
         * The firmware may have the game's code only after the stream has
         * started (a game that is still starting up): the PC is then told
         * with one more INFO. A few times at most, so that a code which kept
         * changing could never fill the stream with them.
         */
        if (g.game_infos < GAME_INFOS_MAX) {
            u32 prefix, number;

            game_code(&prefix, &number);
            if (prefix != g.game_prefix || number != g.game_number) {
                g.game_infos++;
                if (send_info() < 0)
                    return -1;
            }
        }
#endif
    }
    return 0;
}

/* ---- sender thread ------------------------------------------------------ */

static int sender_thread(SceSize args, void *argp)
{
    SceUInt delay = RETRY_DELAY_US;
    int ret;

    (void)args; (void)argp;

    /*
     * USB is brought up at once, while the game itself is still being
     * loaded, so that none of this work falls into the game's own start-up.
     */
    while (usb_init() < 0)
        sceKernelDelayThread(RETRY_DELAY_US);
    while ((ret = usb_start()) < 0) {
        sceKernelDelayThread(delay);
        /*
         * A busy bus is just asked again. If our own function was refused,
         * each attempt starts and stops the bus driver, so ask ever more
         * rarely.
         */
        if (ret == -2 && delay < RETRY_DELAY_MAX_US)
            delay *= 2;
    }

    for (;;) {
        usb_wait(WAIT_MASK, g.streaming ? TICK_US : IDLE_WAIT_US);

        usb_reclaim();
        handle_commands();

        if (g.streaming) {
            video_watch();
            if (!usb_attached() || usb_generation() != g.gen || stream_tick() < 0)
                stream_stop();
        } else if (g.free_pending) {
            release_buffers();
        }
    }
    return 0;
}

/* ---- module entry ------------------------------------------------------- */

int module_start(SceSize args, void *argp)
{
    SceUID thid;

    (void)args; (void)argp;

    /*
     * From the moment the audio hooks are installed this module must stay
     * loaded, so this function never reports failure: the custom firmware
     * unloads a plugin whose module_start returns an error.
     */
    g_cap_ev = sceKernelCreateEventFlag("PSPProjectorCap", 0, 0, NULL);
    g_cap_sema = sceKernelCreateSema("PSPProjectorCap", 0, 1, 1, NULL);
    if (g_cap_ev < 0 || g_cap_sema < 0)
        return 0;

    g_cap_thid = sceKernelCreateThread("PSPProjectorCapture", capture_thread,
                                       CAPTURE_PRIO, 0x2000, 0, NULL);
    if (g_cap_thid < 0)
        return 0;
    thid = sceKernelCreateThread("PSPProjectorSender", sender_thread,
                                 SENDER_PRIO, 0x4000, 0, NULL);
    if (thid < 0)
        return 0;

    /*
     * Hook now, before the game starts, so that every audio channel it
     * reserves is seen. Without the hooks the stream simply has no sound.
     */
    audio_install_hooks();

    sceKernelStartThread(g_cap_thid, 0, NULL);
    sceKernelStartThread(thid, 0, NULL);
    return 0;
}
