/*
 * The app's core (pc/src/core) and the protocol (protocol/pspprojector_proto.h)
 * as plain C, for the Linux and macOS app (desktop/src), which is written in
 * Rust.
 *
 * Nothing is worked out here: every function hands on to the same code the
 * Windows app is built from, so the two cannot come to behave differently.
 * The numbers and layouts of the protocol stay in the protocol's header; what
 * the Rust side needs of a packet is copied into the small structures below.
 */
#ifndef PPJ_C_H
#define PPJ_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the protocol's numbers -------------------------------------------------- */

typedef struct {
    uint32_t usb_vid, usb_pid;          /* the PSP while the plugin streams  */
    uint32_t ep_in, ep_out;             /* its endpoints when it is alone    */
    uint32_t proto_version;
    uint32_t plugin_version;            /* of the plugin this app carries    */
    uint32_t cmd_size;                  /* bytes of a command                */
    uint32_t video_half, video_nomem;   /* ppj_c_info.video_state            */
    uint32_t audio_on;                  /* ppj_c_info.audio_state            */
    uint32_t start_cachedfb;            /* in ppj_c_info.stream_flags        */
} ppj_c_protocol;

void ppj_c_protocol_get(ppj_c_protocol* out);

/* ---- packets ------------------------------------------------------------------- */

typedef struct {
    uint32_t proto_version, plugin_version, devkit;
    uint32_t model, usb_speed, video_state, audio_state;
    uint32_t video_partition, audio_partition, stream_flags, fps_div;
    uint32_t free_kernel, free_user, free_ext;
} ppj_c_info;

typedef struct {
    uint32_t time_us, frames, audio_records, audio_dropped;
    uint32_t capture_us, send_us, vcount, video_torn;
    /* The rest only if `have_more` (plugin 1.1). */
    uint32_t have_more;
    uint32_t game_flips, video_same;
    uint32_t busy_prio[2], busy_share[2];
    uint32_t capture_share, game_threads;
} ppj_c_stats;

/*
 * Receives the packets of ppj_c_parser_feed. `hdr` and `rec` are the
 * protocol's own structures, to be handed on to ppj_c_assembler_add_strip and
 * ppj_c_mixer_push as they are.
 */
typedef struct {
    void* user;
    void (*on_info)(void* user, const ppj_c_info* info);
    void (*on_video)(void* user, const void* hdr, const uint8_t* pixels, uint32_t time_us);
    void (*on_audio)(void* user, const void* rec, const uint8_t* samples);
    void (*on_stats)(void* user, const ppj_c_stats* stats);
    void (*on_bye)(void* user, uint32_t reason);
} ppj_c_sink;

typedef struct ppj_c_parser ppj_c_parser;
ppj_c_parser* ppj_c_parser_new(void);
void ppj_c_parser_free(ppj_c_parser* p);
void ppj_c_parser_reset(ppj_c_parser* p);
void ppj_c_parser_feed(ppj_c_parser* p, const uint8_t* data, size_t len, const ppj_c_sink* sink);
void ppj_c_parser_end_of_transfer(ppj_c_parser* p);
uint64_t ppj_c_parser_skipped_bytes(const ppj_c_parser* p);
uint64_t ppj_c_parser_lost_packets(const ppj_c_parser* p);

/* ---- commands ------------------------------------------------------------------ */

/* Each writes one command of ppj_c_protocol.cmd_size bytes to `out`. */
void ppj_c_cmd_hello(uint8_t* out);
void ppj_c_cmd_stop(uint8_t* out);
/* Also gives the flags and arg0 it put in, for the log. */
void ppj_c_cmd_start(uint8_t* out, int full_color, int use_game_memory, int cached_read, int fps_div,
                     int priority, uint32_t* flags, uint32_t* arg0);

/* ---- frames -------------------------------------------------------------------- */

typedef struct ppj_c_assembler ppj_c_assembler;
ppj_c_assembler* ppj_c_assembler_new(void);
void ppj_c_assembler_free(ppj_c_assembler* a);
void ppj_c_assembler_reset(ppj_c_assembler* a);
/* 1 when the strip completed a frame: then the three below give it. */
int ppj_c_assembler_add_strip(ppj_c_assembler* a, const void* hdr, const uint8_t* pixels);
const uint32_t* ppj_c_assembler_pixels(const ppj_c_assembler* a);
int ppj_c_assembler_width(const ppj_c_assembler* a);
int ppj_c_assembler_height(const ppj_c_assembler* a);
uint64_t ppj_c_assembler_incomplete_frames(const ppj_c_assembler* a);

/* ---- automatic smoothness ------------------------------------------------------ */

typedef struct ppj_c_smooth ppj_c_smooth;
ppj_c_smooth* ppj_c_smooth_new(void);
void ppj_c_smooth_free(ppj_c_smooth* s);
void ppj_c_smooth_reset(ppj_c_smooth* s);
int ppj_c_smooth_on_sample(ppj_c_smooth* s, double seconds, uint32_t frames, int game_known,
                           uint32_t game_pictures, double asked_fps, int usb_keeps_up);
int ppj_c_smooth_level(const ppj_c_smooth* s);
int ppj_c_smooth_held_back(const ppj_c_smooth* s);

/* ---- frame generation's timing ------------------------------------------------- */

typedef struct ppj_c_pacer ppj_c_pacer;
ppj_c_pacer* ppj_c_pacer_new(void);
void ppj_c_pacer_free(ppj_c_pacer* p);
void ppj_c_pacer_reset(ppj_c_pacer* p);
void ppj_c_pacer_on_frame(ppj_c_pacer* p, uint32_t psp_us, int between);
int ppj_c_pacer_tick(ppj_c_pacer* p);
float ppj_c_pacer_t(const ppj_c_pacer* p);
int ppj_c_pacer_steps(const ppj_c_pacer* p);
uint64_t ppj_c_pacer_made(const ppj_c_pacer* p);
uint64_t ppj_c_pacer_skipped(const ppj_c_pacer* p);
/* One refresh of the PSP's screen, in microseconds. */
int64_t ppj_c_psp_vblank_us(void);

/* What a frame looks like (FrameLook): ppj_c_look_size() bytes. */
size_t ppj_c_look_size(void);
void ppj_c_frame_look(const uint32_t* bgra, int width, int height, void* look);
int ppj_c_frames_follow(const void* look_a, const void* look_b);
int ppj_c_frames_apart(const void* look_a, const void* look_b);

/* ---- sound --------------------------------------------------------------------- */

typedef struct ppj_c_mixer ppj_c_mixer;
typedef struct {
    uint64_t records, late_frames, resyncs;
    double slack_ms, ratio;
    float peak;
} ppj_c_mixer_stats;

ppj_c_mixer* ppj_c_mixer_new(void);
void ppj_c_mixer_free(ppj_c_mixer* m);
int ppj_c_mixer_rate(void);
void ppj_c_mixer_reset(ppj_c_mixer* m);
void ppj_c_mixer_set_target_ms(ppj_c_mixer* m, int ms);
void ppj_c_mixer_push(ppj_c_mixer* m, const void* rec, const uint8_t* samples);
void ppj_c_mixer_render(ppj_c_mixer* m, float* out, size_t frames, float volume);
void ppj_c_mixer_stats_get(ppj_c_mixer* m, ppj_c_mixer_stats* out);

/* ---- Raven Suite Pro ----------------------------------------------------------- */

/*
 * Checks the text of entitlement.json for the computer with `machine_id`.
 * Returns Entitlement::Why as a number (0: good), and sets has[i] to 1 for
 * each of the `count` features it unlocks.
 */
int ppj_c_entitlement_check(const char* text, size_t len, const char* machine_id, int64_t now,
                            const uint8_t public_key[32], const char* const* features, int count,
                            uint8_t* has);
int ppj_c_entitlement_expired(void);    /* the number that means "expired"   */
/* The device ID for a machine ID: 32 hex characters and a 0. */
void ppj_c_device_id(const char* machine_id, char out[33]);

/* ---- screenshots and the plugin list ------------------------------------------- */

/* Each returns memory to give back with ppj_c_free, and its length in *len. */
uint8_t* ppj_c_png_encode(const uint32_t* pixels, int width, int height, size_t* len);
char* ppj_c_plugins_txt_enable(const char* text, size_t text_len, size_t* len);
void ppj_c_free(void* p);
int ppj_c_plugins_txt_is_enabled(const char* text, size_t text_len);
/* The plugin's file name on the memory stick. */
const char* ppj_c_plugin_file(void);

/* ---- demo mode (demo.cpp) ------------------------------------------------------ */

typedef struct ppj_c_demo ppj_c_demo;
ppj_c_demo* ppj_c_demo_new(void);
void ppj_c_demo_free(ppj_c_demo* d);
/* A command for the PSP; `now` is seconds since the demo was made. */
void ppj_c_demo_write(ppj_c_demo* d, const uint8_t* data, size_t len, double now);
/* The next transfer, valid until the next call; 0 if none is due yet. */
size_t ppj_c_demo_read(ppj_c_demo* d, double now, const uint8_t** data);

#ifdef __cplusplus
}
#endif

#endif
