#include <pspkernel.h>
#include <pspsdk.h>
#include <systemctrl.h>
#include <string.h>
#include "../protocol/pspprojector_proto.h"
#include "ring.h"
#include "audiopack.h"
#include "mem.h"
#include "audio.h"

#define RING_SIZE_BIG       (256 * 1024)    /* when spare memory exists     */
#define RING_SIZE_SMALL     (64 * 1024)
#define TX_SIZE             (16 * 1024)     /* one AUDIO packet             */
#define TX_PAYLOAD_MAX      (TX_SIZE - PPJ_PKT_HDR_SIZE - 64)

#define MB                  (1024 * 1024)

/* What the plugin knows about each output channel (8 = SRC / Output2). */
typedef struct {
    u16 samples;        /* sample frames per output call, 0 = not reserved  */
    u8  bps;            /* bytes per sample frame: 2 = mono, 4 = stereo     */
    u8  unused;
    u16 lvol, rvol;     /* last volume the game set                         */
    u16 freq;           /* sample rate                                      */
    u16 call;           /* output call counter                              */
} chan_t;

static chan_t g_ch[PPJ_AUDIO_CHANNELS];

static struct {
    mem_block mem;
    ring_t ring;
    u8 *tx;
    volatile int on;
    int hooked;
    int state;                  /* PPJ_AUDIO_*                             */
    u32 records;
    u32 dropped;
    /* Memory a game's audio buffer may legally live in (physical). */
    u32 user_start, user_end;
} g;

/* ---- capture ------------------------------------------------------------ */

static int user_buf_ok(const void *p, u32 len)
{
    u32 a = (u32)p, phys, end;

    if (a & 0x80000000)
        return 0;                               /* not a user address       */
    phys = a & 0x1FFFFFFF;
    end = phys + len;
    if (end < phys)
        return 0;
    if (phys >= g.user_start && end <= g.user_end)
        return 1;                               /* the game's memory        */
    if (phys >= 0x08400000 && end <= 0x08800000)
        return 1;                               /* volatile memory          */
    if (phys >= 0x00010000 && end <= 0x00014000)
        return 1;                               /* scratchpad               */
    return 0;
}

static u16 clamp_vol(int v)
{
    if (v < 0)
        return 0;
    if (v > 0xFFFF)
        return 0xFFFF;
    return (u16)v;
}

/*
 * Copy one accepted output buffer into the ring. Runs in the game's thread,
 * right after the audio driver took the buffer.
 */
static void capture(int ch, const void *buf, u32 samples)
{
    chan_t *c = &g_ch[ch];
    ppj_audio_rec rec;
    const u8 *p = (const u8 *)buf;
    u32 bps = c->bps;
    u32 k1;

    if (!g.on || buf == NULL || samples == 0 || (bps != 2 && bps != 4))
        return;
    if (samples > 0x100000 || !user_buf_ok(buf, samples * bps))
        return;

    k1 = pspSdkSetK1(0);

    rec.channel = (u8)ch;
    rec.flags = (bps == 2) ? PPJ_AF_MONO : 0;
    rec.samples = 0;
    rec.vol_left = c->lvol;
    rec.vol_right = c->rvol;
    rec.time_us = sceKernelGetSystemTimeLow();
    rec.freq = c->freq;
    rec.call = ++c->call;

    while (samples) {
        u32 n = (samples > PPJ_AUDIO_MAX_SAMPLES) ? PPJ_AUDIO_MAX_SAMPLES : samples;
        int intr, ok;

        rec.samples = (u16)n;
        /*
         * Interrupts are off only for one small chunk at a time (4 KB at
         * most), which also makes this safe against other threads and
         * against the stream being stopped underneath us.
         */
        intr = pspSdkDisableInterrupts();
        ok = g.on && ring_put(&g.ring, &rec, PPJ_AUDIO_REC_SIZE, p, n * bps);
        if (ok)
            g.records++;
        else
            g.dropped++;
        pspSdkEnableInterrupts(intr);
        if (!ok)
            break;              /* ring full: drop the rest of this call    */

        p += n * bps;
        samples -= n;
        rec.flags |= PPJ_AF_CONT;
    }

    pspSdkSetK1(k1);
}

/* ---- hooks: ordinary channels ------------------------------------------- */

static int (*orig_Output)(int ch, int vol, void *buf);
static int (*orig_OutputBlocking)(int ch, int vol, void *buf);
static int (*orig_OutputPanned)(int ch, int lvol, int rvol, void *buf);
static int (*orig_OutputPannedBlocking)(int ch, int lvol, int rvol, void *buf);
static int (*orig_ChReserve)(int ch, int samples, int format);
static int (*orig_OneshotOutput)(int ch, int samples, int format, int lvol, int rvol, void *buf);
static int (*orig_ChRelease)(int ch);
static int (*orig_SetChannelDataLen)(int ch, int samples);
static int (*orig_ChangeChannelConfig)(int ch, int format);
static int (*orig_ChangeChannelVolume)(int ch, int lvol, int rvol);

/* The driver keeps the previous volume when it is handed a negative one. */
static void note_volume(int ch, int lvol, int rvol)
{
    if (lvol >= 0)
        g_ch[ch].lvol = clamp_vol(lvol);
    if (rvol >= 0)
        g_ch[ch].rvol = clamp_vol(rvol);
}

static void output_done(int ret, int ch, int lvol, int rvol, void *buf)
{
    if (ret < 0 || (unsigned int)ch >= 8)
        return;
    note_volume(ch, lvol, rvol);
    if (buf != NULL)
        capture(ch, buf, g_ch[ch].samples);
}

static int hook_Output(int ch, int vol, void *buf)
{
    int ret;

    ret = orig_Output(ch, vol, buf);
    output_done(ret, ch, vol, vol, buf);
    return ret;
}

static int hook_OutputBlocking(int ch, int vol, void *buf)
{
    int ret;

    ret = orig_OutputBlocking(ch, vol, buf);
    output_done(ret, ch, vol, vol, buf);
    return ret;
}

static int hook_OutputPanned(int ch, int lvol, int rvol, void *buf)
{
    int ret;

    ret = orig_OutputPanned(ch, lvol, rvol, buf);
    output_done(ret, ch, lvol, rvol, buf);
    return ret;
}

static int hook_OutputPannedBlocking(int ch, int lvol, int rvol, void *buf)
{
    int ret;

    ret = orig_OutputPannedBlocking(ch, lvol, rvol, buf);
    output_done(ret, ch, lvol, rvol, buf);
    return ret;
}

static int hook_ChReserve(int ch, int samples, int format)
{
    int ret;

    ret = orig_ChReserve(ch, samples, format);

    /* On success the driver returns the channel it picked. */
    if (ret >= 0 && ret < 8) {
        chan_t *c = &g_ch[ret];
        c->samples = (u16)samples;
        c->bps = format ? 2 : 4;
        c->lvol = 0;
        c->rvol = 0;
    }
    return ret;
}

static int hook_OneshotOutput(int ch, int samples, int format, int lvol, int rvol, void *buf)
{
    int ret;

    ret = orig_OneshotOutput(ch, samples, format, lvol, rvol, buf);

    if (ret >= 0 && ret < 8) {
        chan_t *c = &g_ch[ret];
        c->bps = format ? 2 : 4;
        note_volume(ret, lvol, rvol);
        if (buf != NULL && samples > 0)
            capture(ret, buf, (u32)samples);
    }
    return ret;
}

static int hook_ChRelease(int ch)
{
    int ret;

    ret = orig_ChRelease(ch);

    if (ret >= 0 && (unsigned int)ch < 8)
        g_ch[ch].samples = 0;
    return ret;
}

static int hook_SetChannelDataLen(int ch, int samples)
{
    int ret;

    ret = orig_SetChannelDataLen(ch, samples);

    if (ret >= 0 && (unsigned int)ch < 8)
        g_ch[ch].samples = (u16)samples;
    return ret;
}

static int hook_ChangeChannelConfig(int ch, int format)
{
    int ret;

    ret = orig_ChangeChannelConfig(ch, format);

    if (ret >= 0 && (unsigned int)ch < 8)
        g_ch[ch].bps = format ? 2 : 4;
    return ret;
}

static int hook_ChangeChannelVolume(int ch, int lvol, int rvol)
{
    int ret;

    ret = orig_ChangeChannelVolume(ch, lvol, rvol);

    if (ret >= 0 && (unsigned int)ch < 8)
        note_volume(ch, lvol, rvol);
    return ret;
}

/* ---- hooks: SRC / Output2 channel ---------------------------------------- */

static int (*orig_SRCChReserve)(int samples, int freq, int channels);
static int (*orig_SRCChRelease)(void);
static int (*orig_SRCOutputBlocking)(int vol, void *buf);
static int (*orig_Output2Reserve)(int samples);
static int (*orig_Output2Release)(void);
static int (*orig_Output2OutputBlocking)(int vol, void *buf);
static int (*orig_Output2ChangeLength)(int samples);

static void src_reserved(int samples, int freq)
{
    chan_t *c = &g_ch[PPJ_AUDIO_CH_SRC];

    c->samples = (samples > 0 && samples <= 0xFFFF) ? (u16)samples : 0;
    c->bps = 4;
    c->freq = (freq > 0 && freq <= 48000) ? (u16)freq : 44100;
}

static void src_output_done(int ret, int vol, void *buf)
{
    chan_t *c = &g_ch[PPJ_AUDIO_CH_SRC];

    if (ret < 0 || buf == NULL)
        return;
    c->lvol = c->rvol = clamp_vol(vol);
    capture(PPJ_AUDIO_CH_SRC, buf, c->samples);
}

static int hook_SRCChReserve(int samples, int freq, int channels)
{
    int ret;

    ret = orig_SRCChReserve(samples, freq, channels);

    if (ret >= 0)
        src_reserved(samples, freq);
    return ret;
}

static int hook_SRCChRelease(void)
{
    int ret;

    ret = orig_SRCChRelease();

    if (ret >= 0)
        g_ch[PPJ_AUDIO_CH_SRC].samples = 0;
    return ret;
}

static int hook_SRCOutputBlocking(int vol, void *buf)
{
    int ret;

    ret = orig_SRCOutputBlocking(vol, buf);
    src_output_done(ret, vol, buf);
    return ret;
}

static int hook_Output2Reserve(int samples)
{
    int ret;

    ret = orig_Output2Reserve(samples);

    if (ret >= 0)
        src_reserved(samples, 44100);
    return ret;
}

static int hook_Output2Release(void)
{
    int ret;

    ret = orig_Output2Release();

    if (ret >= 0)
        g_ch[PPJ_AUDIO_CH_SRC].samples = 0;
    return ret;
}

static int hook_Output2OutputBlocking(int vol, void *buf)
{
    int ret;

    ret = orig_Output2OutputBlocking(vol, buf);
    src_output_done(ret, vol, buf);
    return ret;
}

static int hook_Output2ChangeLength(int samples)
{
    int ret;

    ret = orig_Output2ChangeLength(samples);

    if (ret >= 0 && samples > 0 && samples <= 0xFFFF)
        g_ch[PPJ_AUDIO_CH_SRC].samples = (u16)samples;
    return ret;
}

/* ---- installation -------------------------------------------------------- */

#define HOOK(nid, name) { nid, (void *)hook_##name, (void **)&orig_##name }

/* NIDs of the user-mode "sceAudio" library; these never changed. */
static const struct {
    u32 nid;
    void *hook;
    void **orig;
} g_hooks[] = {
    HOOK(0x8C1009B2, Output),
    HOOK(0x136CAF51, OutputBlocking),
    HOOK(0xE2D56B2D, OutputPanned),
    HOOK(0x13F592BC, OutputPannedBlocking),
    HOOK(0x5EC81C55, ChReserve),
    HOOK(0x41EFADE7, OneshotOutput),
    HOOK(0x6FC46853, ChRelease),
    HOOK(0xCB2E439E, SetChannelDataLen),
    HOOK(0x95FD0C2D, ChangeChannelConfig),
    HOOK(0xB7E1D8E7, ChangeChannelVolume),
    HOOK(0x38553111, SRCChReserve),
    HOOK(0x5C37C0AE, SRCChRelease),
    HOOK(0xE0727056, SRCOutputBlocking),
    HOOK(0x01562BA3, Output2Reserve),
    HOOK(0x43196845, Output2Release),
    HOOK(0x2D53F36E, Output2OutputBlocking),
    HOOK(0x63F2889C, Output2ChangeLength),
};

#define NHOOKS (sizeof(g_hooks) / sizeof(g_hooks[0]))

int audio_install_hooks(void)
{
    u32 addr[NHOOKS];
    unsigned int i;

    if (g.hooked)
        return 0;

    for (i = 0; i < PPJ_AUDIO_CHANNELS; i++) {
        g_ch[i].bps = 4;
        g_ch[i].freq = 44100;
    }

    /* All or nothing: resolve every function before touching anything. */
    for (i = 0; i < NHOOKS; i++) {
        addr[i] = sctrlHENFindFunction("sceAudio_Driver", "sceAudio", g_hooks[i].nid);
        if (addr[i] == 0)
            return -1;
    }
    /*
     * Every original pointer is set before the first syscall is redirected,
     * so a hook can never run with a NULL original. Should the firmware
     * export one function under two names, the first hook simply serves
     * both: the paired functions (Output2 / SRC) behave identically.
     */
    for (i = 0; i < NHOOKS; i++)
        *g_hooks[i].orig = (void *)addr[i];
    for (i = 0; i < NHOOKS; i++)
        sctrlHENPatchSyscall((void *)addr[i], g_hooks[i].hook);

    g.hooked = 1;
    return 0;
}

/* ---- stream control (sender thread) -------------------------------------- */

int audio_start(int allow_user)
{
    unsigned int start, size;
    u32 ring_size;
    int intr;

    audio_disable();
    audio_release();

    if (!g.hooked) {
        g.state = PPJ_AUDIO_NOHOOK;
        return g.state;
    }

    g.user_start = 0x08800000;
    g.user_end = 0x0A000000;
    if (mem_partition_range(MEM_PART_USER, &start, &size)) {
        g.user_start = start;
        g.user_end = start + size;
    }

    ring_size = RING_SIZE_BIG;
    if (mem_alloc(&g.mem, "PSPProjectorAudio", ring_size + TX_SIZE, MEM_PART_EXTRA, 1 * MB) < 0) {
        ring_size = RING_SIZE_SMALL;
        if (mem_alloc(&g.mem, "PSPProjectorAudio", ring_size + TX_SIZE, MEM_PART_KERNEL, 1 * MB) < 0 &&
            (!allow_user ||
             mem_alloc(&g.mem, "PSPProjectorAudio", ring_size + TX_SIZE, MEM_PART_USER, 3 * MB) < 0)) {
            g.state = PPJ_AUDIO_NOMEM;
            return g.state;
        }
    }

    /* Use the cached kernel view of the block, whatever its partition. */
    g.tx = (u8 *)(((u32)g.mem.ptr & 0x1FFFFFFF) | 0x80000000);
    g.records = 0;
    g.dropped = 0;

    intr = pspSdkDisableInterrupts();
    ring_init(&g.ring, g.tx + TX_SIZE, ring_size);
    g.on = 1;
    pspSdkEnableInterrupts(intr);

    g.state = PPJ_AUDIO_ON;
    return g.state;
}

void audio_disable(void)
{
    int intr = pspSdkDisableInterrupts();
    g.on = 0;
    pspSdkEnableInterrupts(intr);
}

void audio_release(void)
{
    /* g.on is 0 and was cleared with interrupts off, so no hook is inside
       the ring any more. */
    g.tx = NULL;
    mem_free(&g.mem);
    g.state = PPJ_AUDIO_OFF;
}

int audio_state(void)
{
    return g.state;
}

int audio_partition(void)
{
    return g.mem.partition;
}

unsigned int audio_records(void)
{
    return g.records;
}

unsigned int audio_dropped(void)
{
    return g.dropped;
}

void *audio_build_packet(unsigned int seq, int *size)
{
    ppj_pkt_hdr *ph;
    uint32_t r, w, out;
    int intr;

    if (!g.on || g.tx == NULL)
        return NULL;

    intr = pspSdkDisableInterrupts();
    r = g.ring.r;
    w = g.ring.w;
    pspSdkEnableInterrupts(intr);

    out = audiopack_drain(&g.ring, &r, w, g.tx + PPJ_PKT_HDR_SIZE, TX_PAYLOAD_MAX);

    intr = pspSdkDisableInterrupts();
    g.ring.r = r;
    pspSdkEnableInterrupts(intr);

    if (out == 0)
        return NULL;

    ph = (ppj_pkt_hdr *)g.tx;
    ph->magic = PPJ_PKT_MAGIC;
    ph->type = PPJ_PKT_AUDIO;
    ph->flags = 0;
    ph->pad = ((PPJ_PKT_HDR_SIZE + out) & 63) ? 0 : 4;
    ph->length = out;
    ph->seq = seq;
    *size = (int)(PPJ_PKT_HDR_SIZE + out + ph->pad);
    return g.tx;
}
