/*
 * PSP-Projector wire protocol, shared by the PSP plugin and the PC app.
 *
 * Transport: USB, vendor-specific interface, one bulk IN endpoint (PSP -> PC)
 * and one bulk OUT endpoint (PC -> PSP). All fields are little-endian.
 *
 * PSP -> PC is a stream of packets. Each packet is sent as exactly one USB
 * transfer: a 16-byte header, `length` payload bytes, then `pad` filler bytes.
 * The plugin chooses `pad` so that a transfer is never a multiple of the USB
 * packet size, which guarantees every transfer ends with a short packet and
 * the host never waits for more data. The PC side must still parse the data
 * as a byte stream and resynchronise on the magic value.
 *
 * PC -> PSP is a stream of fixed 16-byte commands.
 */
#ifndef PSPPROJECTOR_PROTO_H
#define PSPPROJECTOR_PROTO_H

#include <stdint.h>

#define PPJ_USB_VID            0x054C
#define PPJ_USB_PID            0x01C9      /* "PSP Type B" */
#define PPJ_EP_IN              0x81
#define PPJ_EP_OUT             0x02

#define PPJ_PROTO_VERSION      1

/*
 * 1 builds the plugin that tells the PC which game is running (plugin 1.2),
 * and PC programs that offer it to a PSP with an older plugin. 0 builds
 * plugin 1.1, which does not look for the game at all and sends 0 in the two
 * fields, and PC programs that take 1.1 as up to date. It stays 0 until the
 * plugin's reading of the game's code has been tried on a real PSP.
 */
#ifndef PPJ_GAME_REPORT
#define PPJ_GAME_REPORT        0
#endif

#if PPJ_GAME_REPORT
#define PPJ_PLUGIN_VERSION     0x0102      /* 1.2: INFO tells which game is
                                               running (ppj_info.game_prefix)  */
#else
#define PPJ_PLUGIN_VERSION     0x0101      /* 1.1: statistics tell of the game's
                                               own pictures (ppj_stats_more)   */
#endif

#define PPJ_PKT_MAGIC          0x50535053u /* bytes "SPSP" */
#define PPJ_CMD_MAGIC          0x43535053u /* bytes "SPSC" */

/* ---- PSP -> PC ---------------------------------------------------------- */

enum {
    PPJ_PKT_INFO  = 1,     /* payload: ppj_info                           */
    PPJ_PKT_VIDEO = 2,     /* payload: ppj_video_hdr + pixel rows         */
    PPJ_PKT_AUDIO = 3,     /* payload: one or more audio records           */
    PPJ_PKT_STATS = 4,     /* payload: ppj_stats                          */
    PPJ_PKT_BYE   = 5      /* payload: ppj_bye; the stream has stopped    */
};

typedef struct {
    uint32_t magic;         /* PPJ_PKT_MAGIC                               */
    uint8_t  type;          /* PPJ_PKT_*                                   */
    uint8_t  flags;         /* reserved, 0                                  */
    uint16_t pad;           /* filler bytes after the payload               */
    uint32_t length;        /* payload bytes                                */
    uint32_t seq;           /* +1 per packet, restarts at 0 on each START   */
} ppj_pkt_hdr;

#define PPJ_PKT_HDR_SIZE       16
#define PPJ_MAX_PAYLOAD        (64 * 1024) /* sanity limit for parsers     */

/* video_state */
enum {
    PPJ_VIDEO_OFF      = 0,    /* not requested                            */
    PPJ_VIDEO_FULL     = 1,    /* 480x272                                  */
    PPJ_VIDEO_HALF     = 2,    /* 240x136, PSP is short of memory          */
    PPJ_VIDEO_NOMEM    = 3     /* no buffer could be allocated             */
};

/* audio_state */
enum {
    PPJ_AUDIO_OFF      = 0,    /* not requested                            */
    PPJ_AUDIO_ON       = 1,
    PPJ_AUDIO_NOHOOK   = 2,    /* audio functions were not found           */
    PPJ_AUDIO_NOMEM    = 3     /* no buffer could be allocated             */
};

/*
 * INFO answers HELLO and START. Since plugin 1.2 it is also sent again
 * during a stream, if the game's code is then another than the last INFO
 * said (it can become known only after the stream has started).
 */
typedef struct {
    uint16_t proto_version;     /* PPJ_PROTO_VERSION                       */
    uint16_t plugin_version;    /* PPJ_PLUGIN_VERSION                      */
    uint32_t devkit;            /* firmware, e.g. 0x06060110 for 6.61       */
    uint8_t  model;             /* 0 = PSP-1000, 1 = 2000, 2 = 3000, ...    */
    uint8_t  usb_speed;         /* value the USB driver reported on attach  */
    uint8_t  video_state;       /* PPJ_VIDEO_*                             */
    uint8_t  audio_state;       /* PPJ_AUDIO_*                             */
    uint8_t  video_partition;   /* memory partition holding the frame       */
    uint8_t  audio_partition;   /* memory partition holding the audio ring  */
    uint8_t  stream_flags;      /* PPJ_START_* in effect, 0 when idle      */
    uint8_t  fps_div;           /* capture every Nth vblank at most         */
    uint32_t free_kernel;       /* bytes free, partition 1                  */
    uint32_t free_user;         /* bytes free, partition 2                  */
    uint32_t free_ext;          /* bytes free, partition 9 (0 if absent)    */
    uint32_t time_us;           /* PSP clock, microseconds (low 32 bits)    */
    uint32_t game_prefix;       /* the running game's product code, such as
                                   ULUS10391: its four capital letters, as
                                   four ASCII bytes in order ('U' is the
                                   lowest byte); 0 = not known. Since plugin
                                   1.2 (PPJ_GAME_REPORT); an older plugin
                                   sends 0                                  */
    uint32_t game_number;       /* and its five digits as a number, 0..99999 */
} ppj_info;

#define PPJ_INFO_SIZE          40

/*
 * The product code in ppj_info. Both sides use these two functions, so the
 * code is put into the fields and taken out of them in one way only.
 */
#define PPJ_GAME_ID_SIZE       10          /* "ULUS10391" and its 0        */

/*
 * Reads a product code from the first `len` bytes of `text`: exactly four
 * capital letters, a hyphen or none, five digits, and then the end of the
 * text (the last byte, a 0, or the '|' that follows the code on a disc).
 * Returns 1 and fills the two fields; for anything else returns 0 and
 * sets both to 0, which is "not known".
 */
static inline int ppj_game_parse(const char *text, unsigned int len,
                                 uint32_t *prefix, uint32_t *number)
{
    uint32_t p = 0, n = 0;
    unsigned int i = 0, k;

    *prefix = 0;
    *number = 0;
    for (k = 0; k < 4; k++, i++) {
        if (i >= len || text[i] < 'A' || text[i] > 'Z')
            return 0;
        p |= (uint32_t)(unsigned char)text[i] << (8 * k);
    }
    if (i < len && text[i] == '-')
        i++;
    for (k = 0; k < 5; k++, i++) {
        if (i >= len || text[i] < '0' || text[i] > '9')
            return 0;
        n = n * 10 + (uint32_t)(text[i] - '0');
    }
    if (i < len && text[i] != '\0' && text[i] != '|')
        return 0;
    *prefix = p;
    *number = n;
    return 1;
}

/*
 * The code of the two fields as text, without a hyphen: "ULUS10391".
 * Returns 1; for "not known" and for fields that hold no code (a prefix
 * that is not four capital letters, a number above 99999) returns 0 and
 * leaves `out` an empty text.
 */
static inline int ppj_game_id(uint32_t prefix, uint32_t number,
                              char out[PPJ_GAME_ID_SIZE])
{
    unsigned int k;

    out[0] = '\0';
    if (number > 99999)
        return 0;
    for (k = 0; k < 4; k++) {
        unsigned int c = (prefix >> (8 * k)) & 0xFF;

        if (c < 'A' || c > 'Z') {
            out[0] = '\0';
            return 0;
        }
        out[k] = (char)c;
    }
    for (k = 0; k < 5; k++) {
        out[8 - k] = (char)('0' + number % 10);
        number /= 10;
    }
    out[9] = '\0';
    return 1;
}

typedef struct {
    uint32_t time_us;           /* PSP clock when sent                      */
    uint32_t frames;            /* frames sent since START                  */
    uint32_t audio_records;     /* audio records captured since START       */
    uint32_t audio_dropped;     /* audio records lost because of overflow   */
    uint32_t capture_us;        /* duration of the last frame grab          */
    uint32_t send_us;           /* duration of the last frame send          */
    uint32_t vcount;            /* vblank counter                           */
    uint32_t video_torn;        /* grabs thrown away because the picture
                                   changed while it was being copied        */
} ppj_stats;

#define PPJ_STATS_SIZE         32

/*
 * Since plugin 1.1 the statistics packet goes on with these (it is then
 * PPJ_STATS_SIZE + PPJ_STATS_MORE_SIZE bytes; a reader of the first 32 bytes
 * is none the wiser).
 */
typedef struct {
    uint32_t game_flips;        /* times the game put another picture on
                                   the screen since START: its own frame
                                   rate, which tells whether the stream
                                   costs it speed                           */
    uint32_t video_same;        /* vblanks at which nothing was grabbed
                                   because the picture on the screen was
                                   one already sent                         */
    uint8_t  busy_prio[2];      /* priorities of the two threads of the game
                                   that used the most processor time since
                                   the last statistics (a smaller number
                                   runs first)                              */
    uint8_t  busy_share[2];     /* and how much of that time, in percent    */
    uint8_t  capture_share;     /* the capture thread's part, in percent    */
    uint8_t  game_threads;      /* threads of the game looked at            */
    uint8_t  reserved[2];
} ppj_stats_more;

#define PPJ_STATS_MORE_SIZE    16

/* Pixel formats. The 16-bit ones use the PSP layout: red in the low bits. */
enum {
    PPJ_FMT_565  = 0,          /* RRRRR GGGGGG BBBBB (bit 0 upward)        */
    PPJ_FMT_5551 = 1,          /* RRRRR GGGGG BBBBB A                      */
    PPJ_FMT_4444 = 2,          /* RRRR GGGG BBBB AAAA                      */
    PPJ_FMT_8888 = 3           /* bytes R, G, B, A                         */
};

#define PPJ_VF_FIRST           0x01    /* first strip of a frame           */
#define PPJ_VF_LAST            0x02    /* last strip of a frame            */

typedef struct {
    uint32_t frame;             /* frame number, +1 per captured frame      */
    uint32_t time_us;           /* PSP clock at capture                     */
    uint16_t width;             /* frame width in pixels                    */
    uint16_t height;            /* frame height in pixels                   */
    uint16_t y;                 /* first row carried by this strip          */
    uint16_t rows;              /* rows carried by this strip               */
    uint8_t  format;            /* PPJ_FMT_*                               */
    uint8_t  flags;             /* PPJ_VF_*                                */
    uint16_t vcount;            /* low 16 bits of the vblank counter        */
} ppj_video_hdr;

#define PPJ_VIDEO_HDR_SIZE     20

/*
 * Audio. The plugin forwards what the game hands to the PSP audio driver,
 * one record per chunk, and the PC mixes. Channels 0-7 are the ordinary
 * sceAudio channels (always 44100 Hz); channel 8 is the SRC / Output2
 * channel, whose sample rate is chosen by the game.
 */
#define PPJ_AUDIO_CHANNELS     9
#define PPJ_AUDIO_CH_SRC       8
#define PPJ_AUDIO_VOL_UNITY    0x8000
#define PPJ_AUDIO_MAX_SAMPLES  1024    /* sample frames per record         */

#define PPJ_AF_MONO            0x01    /* one s16 per frame instead of two */
#define PPJ_AF_CONT            0x02    /* continues the previous record of
                                           the same output call             */

typedef struct {
    uint8_t  channel;           /* 0..8                                     */
    uint8_t  flags;             /* PPJ_AF_*                                */
    uint16_t samples;           /* sample frames in this record             */
    uint16_t vol_left;          /* 0x8000 = unity                           */
    uint16_t vol_right;
    uint32_t time_us;           /* PSP clock when the driver accepted the
                                   buffer; equal for all chunks of a call   */
    uint16_t freq;              /* sample rate in Hz                        */
    uint16_t call;              /* +1 per output call, per channel          */
} ppj_audio_rec;

#define PPJ_AUDIO_REC_SIZE     16

enum {
    PPJ_BYE_STOPPED  = 1,      /* STOP command                             */
    PPJ_BYE_RESTART  = 2       /* a new START replaced the stream          */
};

typedef struct {
    uint32_t reason;            /* PPJ_BYE_*                               */
} ppj_bye;

/* ---- PC -> PSP ---------------------------------------------------------- */

enum {
    PPJ_CMD_HELLO = 1,         /* reply: INFO                              */
    PPJ_CMD_START = 2,         /* reply: INFO, then the stream             */
    PPJ_CMD_STOP  = 3          /* reply: BYE                               */
};

/* START flags */
#define PPJ_START_VIDEO        0x01
#define PPJ_START_AUDIO        0x02
#define PPJ_START_NATIVE32     0x04    /* send 32-bit frames unconverted   */
#define PPJ_START_USERMEM      0x08    /* buffers may come out of the game's
                                           own memory if nothing else is
                                           free; off by default because a
                                           game may need that memory later  */
#define PPJ_START_CACHEDFB     0x10    /* read the frame buffer through the
                                           CPU cache (and flush it after)
                                           instead of around the cache: whole
                                           cache lines at a time instead of
                                           single words                     */

/* START arg0 */
#define PPJ_START_ARG0(fps_div, prio)  (((uint32_t)(fps_div) & 0xFF) | \
                                         (((uint32_t)(prio) & 0xFF) << 8))
#define PPJ_PRIO_DEFAULT       0       /* capture below the game's threads */
#define PPJ_PRIO_MIN           16      /* highest allowed (smallest number)*/
#define PPJ_PRIO_MAX           64

typedef struct {
    uint32_t magic;             /* PPJ_CMD_MAGIC                           */
    uint8_t  cmd;               /* PPJ_CMD_*                               */
    uint8_t  flags;             /* PPJ_START_*                             */
    uint16_t version;           /* PPJ_PROTO_VERSION of the sender         */
    uint32_t arg0;              /* START: bits 0-7 fps divisor (1..6),
                                   bits 8-15 capture thread priority
                                   (PPJ_PRIO_*; PSP priorities, a smaller
                                   number runs first)                       */
    uint32_t arg1;              /* reserved, 0                              */
} ppj_cmd;

#define PPJ_CMD_SIZE           16

#endif /* PSPPROJECTOR_PROTO_H */
