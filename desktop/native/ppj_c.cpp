/*
 * The core and the protocol as plain C (ppj_c.h). Every function only hands
 * on to pc/src/core.
 */
#include "ppj_c.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pspprojector_proto.h"
#include "core/entitlement.h"
#include "core/mixer.h"
#include "core/pacing.h"
#include "core/parser.h"
#include "core/pixels.h"
#include "core/smooth.h"
#include "core/util.h"

using namespace ppj;

struct ppj_c_parser { StreamParser v; };
struct ppj_c_assembler { FrameAssembler v; };
struct ppj_c_smooth { AutoSmooth v; };
struct ppj_c_pacer { FramePacer v; };
struct ppj_c_mixer { AudioMixer v; };

namespace {

/* The parser's packets, handed on as ppj_c_sink takes them. */
struct Sink : PacketSink {
    const ppj_c_sink* to;

    explicit Sink(const ppj_c_sink* s) : to(s) {}

    void on_info(const ppj_info& i) override
    {
        ppj_c_info o;
        o.proto_version = i.proto_version;
        o.plugin_version = i.plugin_version;
        o.devkit = i.devkit;
        o.model = i.model;
        o.usb_speed = i.usb_speed;
        o.video_state = i.video_state;
        o.audio_state = i.audio_state;
        o.video_partition = i.video_partition;
        o.audio_partition = i.audio_partition;
        o.stream_flags = i.stream_flags;
        o.fps_div = i.fps_div;
        o.free_kernel = i.free_kernel;
        o.free_user = i.free_user;
        o.free_ext = i.free_ext;
        to->on_info(to->user, &o);
    }
    void on_video(const ppj_video_hdr& hdr, const uint8_t* pixels) override
    {
        to->on_video(to->user, &hdr, pixels, hdr.time_us);
    }
    void on_audio(const ppj_audio_rec& rec, const uint8_t* samples) override
    {
        to->on_audio(to->user, &rec, samples);
    }
    void on_stats(const ppj_stats& s, const ppj_stats_more* more) override
    {
        ppj_c_stats o;
        std::memset(&o, 0, sizeof(o));
        o.time_us = s.time_us;
        o.frames = s.frames;
        o.audio_records = s.audio_records;
        o.audio_dropped = s.audio_dropped;
        o.capture_us = s.capture_us;
        o.send_us = s.send_us;
        o.vcount = s.vcount;
        o.video_torn = s.video_torn;
        if (more != nullptr) {
            o.have_more = 1;
            o.game_flips = more->game_flips;
            o.video_same = more->video_same;
            o.busy_prio[0] = more->busy_prio[0];
            o.busy_prio[1] = more->busy_prio[1];
            o.busy_share[0] = more->busy_share[0];
            o.busy_share[1] = more->busy_share[1];
            o.capture_share = more->capture_share;
            o.game_threads = more->game_threads;
        }
        to->on_stats(to->user, &o);
    }
    void on_bye(uint32_t reason) override { to->on_bye(to->user, reason); }
};

void command(uint8_t* out, int cmd, uint8_t flags, uint32_t arg0)
{
    ppj_cmd c;
    std::memset(&c, 0, sizeof(c));
    c.magic = PPJ_CMD_MAGIC;
    c.cmd = (uint8_t)cmd;
    c.flags = flags;
    c.version = PPJ_PROTO_VERSION;
    c.arg0 = arg0;
    std::memcpy(out, &c, sizeof(c));
}

template <typename T>
T* copy_out(const T* data, size_t count, size_t* len)
{
    T* out = (T*)std::malloc(count * sizeof(T) + 1);
    if (out == nullptr) {
        *len = 0;
        return nullptr;
    }
    if (count != 0)
        std::memcpy(out, data, count * sizeof(T));
    *len = count;
    return out;
}

}  // namespace

extern "C" {

void ppj_c_protocol_get(ppj_c_protocol* out)
{
    out->usb_vid = PPJ_USB_VID;
    out->usb_pid = PPJ_USB_PID;
    out->ep_in = PPJ_EP_IN;
    out->ep_out = PPJ_EP_OUT;
    out->proto_version = PPJ_PROTO_VERSION;
    out->plugin_version = PPJ_PLUGIN_VERSION;
    out->cmd_size = PPJ_CMD_SIZE;
    out->video_half = PPJ_VIDEO_HALF;
    out->video_nomem = PPJ_VIDEO_NOMEM;
    out->audio_on = PPJ_AUDIO_ON;
    out->start_cachedfb = PPJ_START_CACHEDFB;
}

/* ---- packets ---- */

ppj_c_parser* ppj_c_parser_new(void) { return new ppj_c_parser; }
void ppj_c_parser_free(ppj_c_parser* p) { delete p; }
void ppj_c_parser_reset(ppj_c_parser* p) { p->v.reset(); }
void ppj_c_parser_feed(ppj_c_parser* p, const uint8_t* data, size_t len, const ppj_c_sink* sink)
{
    Sink s(sink);
    p->v.feed(data, len, s);
}
void ppj_c_parser_end_of_transfer(ppj_c_parser* p) { p->v.end_of_transfer(); }
uint64_t ppj_c_parser_skipped_bytes(const ppj_c_parser* p) { return p->v.skipped_bytes(); }
uint64_t ppj_c_parser_lost_packets(const ppj_c_parser* p) { return p->v.lost_packets(); }

/* ---- commands ---- */

void ppj_c_cmd_hello(uint8_t* out) { command(out, PPJ_CMD_HELLO, 0, 0); }
void ppj_c_cmd_stop(uint8_t* out) { command(out, PPJ_CMD_STOP, 0, 0); }
void ppj_c_cmd_start(uint8_t* out, int full_color, int use_game_memory, int cached_read, int fps_div,
                     int priority, uint32_t* flags, uint32_t* arg0)
{
    uint8_t f = PPJ_START_VIDEO | PPJ_START_AUDIO;
    if (full_color)
        f |= PPJ_START_NATIVE32;
    if (use_game_memory)
        f |= PPJ_START_USERMEM;
    if (cached_read)
        f |= PPJ_START_CACHEDFB;
    int div = fps_div < 1 ? 1 : (fps_div > 6 ? 6 : fps_div);
    uint32_t a = PPJ_START_ARG0(div, priority);
    command(out, PPJ_CMD_START, f, a);
    *flags = f;
    *arg0 = a;
}

/* ---- frames ---- */

ppj_c_assembler* ppj_c_assembler_new(void) { return new ppj_c_assembler; }
void ppj_c_assembler_free(ppj_c_assembler* a) { delete a; }
void ppj_c_assembler_reset(ppj_c_assembler* a) { a->v.reset(); }
int ppj_c_assembler_add_strip(ppj_c_assembler* a, const void* hdr, const uint8_t* pixels)
{
    return a->v.add_strip(*(const ppj_video_hdr*)hdr, pixels) ? 1 : 0;
}
const uint32_t* ppj_c_assembler_pixels(const ppj_c_assembler* a) { return a->v.pixels().data(); }
int ppj_c_assembler_width(const ppj_c_assembler* a) { return a->v.width(); }
int ppj_c_assembler_height(const ppj_c_assembler* a) { return a->v.height(); }
uint64_t ppj_c_assembler_incomplete_frames(const ppj_c_assembler* a) { return a->v.incomplete_frames(); }

/* ---- automatic smoothness ---- */

ppj_c_smooth* ppj_c_smooth_new(void) { return new ppj_c_smooth; }
void ppj_c_smooth_free(ppj_c_smooth* s) { delete s; }
void ppj_c_smooth_reset(ppj_c_smooth* s) { s->v.reset(); }
int ppj_c_smooth_on_sample(ppj_c_smooth* s, double seconds, uint32_t frames, int game_known,
                           uint32_t game_pictures, double asked_fps, int usb_keeps_up)
{
    AutoSmooth::Sample v;
    v.seconds = seconds;
    v.frames = frames;
    v.game_known = game_known != 0;
    v.game_pictures = game_pictures;
    v.asked_fps = asked_fps;
    v.usb_keeps_up = usb_keeps_up != 0;
    return s->v.on_sample(v) ? 1 : 0;
}
int ppj_c_smooth_level(const ppj_c_smooth* s) { return s->v.level(); }
int ppj_c_smooth_held_back(const ppj_c_smooth* s) { return s->v.held_back() ? 1 : 0; }

/* ---- frame generation's timing ---- */

ppj_c_pacer* ppj_c_pacer_new(void) { return new ppj_c_pacer; }
void ppj_c_pacer_free(ppj_c_pacer* p) { delete p; }
void ppj_c_pacer_reset(ppj_c_pacer* p) { p->v.reset(); }
void ppj_c_pacer_on_frame(ppj_c_pacer* p, uint32_t psp_us, int between) { p->v.on_frame(psp_us, between != 0); }
int ppj_c_pacer_tick(ppj_c_pacer* p) { return p->v.tick() ? 1 : 0; }
float ppj_c_pacer_t(const ppj_c_pacer* p) { return p->v.t(); }
int ppj_c_pacer_steps(const ppj_c_pacer* p) { return p->v.steps(); }
uint64_t ppj_c_pacer_made(const ppj_c_pacer* p) { return p->v.made(); }
uint64_t ppj_c_pacer_skipped(const ppj_c_pacer* p) { return p->v.skipped(); }
int64_t ppj_c_psp_vblank_us(void) { return kPspVblankUs; }

size_t ppj_c_look_size(void) { return sizeof(FrameLook); }
void ppj_c_frame_look(const uint32_t* bgra, int width, int height, void* look)
{
    FrameLook l = frame_look(bgra, width, height);
    std::memcpy(look, &l, sizeof(l));
}
int ppj_c_frames_follow(const void* look_a, const void* look_b)
{
    FrameLook a, b;
    std::memcpy(&a, look_a, sizeof(a));
    std::memcpy(&b, look_b, sizeof(b));
    return frames_follow(a, b) ? 1 : 0;
}
int ppj_c_frames_apart(const void* look_a, const void* look_b)
{
    FrameLook a, b;
    std::memcpy(&a, look_a, sizeof(a));
    std::memcpy(&b, look_b, sizeof(b));
    return frames_apart(a, b);
}

/* ---- sound ---- */

ppj_c_mixer* ppj_c_mixer_new(void) { return new ppj_c_mixer; }
void ppj_c_mixer_free(ppj_c_mixer* m) { delete m; }
int ppj_c_mixer_rate(void) { return AudioMixer::kRate; }
void ppj_c_mixer_reset(ppj_c_mixer* m) { m->v.reset(); }
void ppj_c_mixer_set_target_ms(ppj_c_mixer* m, int ms) { m->v.set_target_ms(ms); }
void ppj_c_mixer_push(ppj_c_mixer* m, const void* rec, const uint8_t* samples)
{
    m->v.push(*(const ppj_audio_rec*)rec, samples);
}
void ppj_c_mixer_render(ppj_c_mixer* m, float* out, size_t frames, float volume) { m->v.render(out, frames, volume); }
void ppj_c_mixer_stats_get(ppj_c_mixer* m, ppj_c_mixer_stats* out)
{
    AudioMixer::Stats s = m->v.stats();
    out->records = s.records;
    out->late_frames = s.late_frames;
    out->resyncs = s.resyncs;
    out->slack_ms = s.slack_ms;
    out->ratio = s.ratio;
    out->peak = s.peak;
}

/* ---- Raven Suite Pro ---- */

int ppj_c_entitlement_check(const char* text, size_t len, const char* machine_id, int64_t now,
                            const uint8_t public_key[32], const char* const* features, int count,
                            uint8_t* has)
{
    Entitlement e = check_entitlement(std::string(text, len), device_id(machine_id), now, public_key);
    for (int i = 0; i < count; i++)
        has[i] = e.has(features[i]) ? 1 : 0;
    return (int)e.why;
}
int ppj_c_entitlement_expired(void) { return (int)Entitlement::Why::Expired; }
void ppj_c_device_id(const char* machine_id, char out[33])
{
    std::string id = device_id(machine_id);
    std::memset(out, 0, 33);
    std::memcpy(out, id.data(), id.size() < 32 ? id.size() : 32);
}

/* ---- screenshots and the plugin list ---- */

uint8_t* ppj_c_png_encode(const uint32_t* pixels, int width, int height, size_t* len)
{
    std::vector<uint8_t> png = png_encode(pixels, width, height);
    return copy_out(png.data(), png.size(), len);
}
char* ppj_c_plugins_txt_enable(const char* text, size_t text_len, size_t* len)
{
    std::string out = plugins_txt_enable(std::string(text, text_len));
    return copy_out(out.data(), out.size(), len);
}
void ppj_c_free(void* p) { std::free(p); }
int ppj_c_plugins_txt_is_enabled(const char* text, size_t text_len)
{
    return plugins_txt_is_enabled(std::string(text, text_len)) ? 1 : 0;
}
const char* ppj_c_plugin_file(void) { return kPluginFile; }

}  // extern "C"
