/*
 * A stand-in for the PSP ("--demo"): produces the same packets the plugin
 * would, with a moving test picture and a steady tone.
 *
 * This is pc/src/demo_link.cpp without Windows: the picture, the tone and the
 * packets are the same, and the time comes from the caller instead of from
 * Windows' clock.
 */
#include "ppj_c.h"

#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

#include "pspprojector_proto.h"

namespace {

const int kW = 480, kH = 272, kRowsPerStrip = 34;
const int kAudioFrames = 512;
const double kPi = 3.14159265358979323846;

uint32_t us(double s) { return (uint32_t)(uint64_t)(s * 1e6); }

}  // namespace

struct ppj_c_demo {
    std::deque<std::vector<uint8_t>> queue;
    std::vector<uint8_t> current;
    bool streaming = false;
    uint8_t flags = 0;
    int fps_div = 2;
    uint32_t seq = 0;
    uint32_t frames = 0;
    uint64_t audio_n = 0;
    double next_frame = 0, next_audio = 0, next_stats = 0;

    void put(int type, const void* payload, size_t len)
    {
        if (len > PPJ_MAX_PAYLOAD)
            return;
        std::vector<uint8_t> p(PPJ_PKT_HDR_SIZE + len);
        ppj_pkt_hdr h;
        h.magic = PPJ_PKT_MAGIC;
        h.type = (uint8_t)type;
        h.flags = 0;
        h.pad = ((PPJ_PKT_HDR_SIZE + len) & 63) ? 0 : 4;
        h.length = (uint32_t)len;
        h.seq = seq++;
        std::memcpy(p.data(), &h, sizeof(h));
        std::memcpy(p.data() + PPJ_PKT_HDR_SIZE, payload, len);
        p.resize(p.size() + h.pad, 0);
        queue.push_back(std::move(p));
    }

    void put_info(double now)
    {
        ppj_info i;
        std::memset(&i, 0, sizeof(i));
        i.proto_version = PPJ_PROTO_VERSION;
        i.plugin_version = PPJ_PLUGIN_VERSION;
        i.devkit = 0x06060110;
        i.model = 2;
        i.usb_speed = 2;
        i.video_state = (flags & PPJ_START_VIDEO) ? PPJ_VIDEO_FULL : PPJ_VIDEO_OFF;
        i.audio_state = (flags & PPJ_START_AUDIO) ? PPJ_AUDIO_ON : PPJ_AUDIO_OFF;
        i.video_partition = 9;
        i.audio_partition = 9;
        i.stream_flags = flags;
        i.fps_div = (uint8_t)fps_div;
        i.free_kernel = 1500 * 1024;
        i.free_user = 6000 * 1024;
        i.free_ext = 15000 * 1024;
        i.time_us = us(now);
        put(PPJ_PKT_INFO, &i, sizeof(i));
    }

    /* Test picture: colour ramps, a grid, and a box bouncing around. */
    static uint16_t pixel(int x, int y, int frame)
    {
        int bx = 40 + (int)(180.0 * (1.0 + std::sin(frame * 0.045)));
        int by = 30 + (int)(85.0 * (1.0 + std::sin(frame * 0.071 + 1.0)));
        if (x >= bx && x < bx + 48 && y >= by && y < by + 48)
            return 0xFFFF;
        if (y >= 240) {                         /* pure primaries along the bottom */
            int band = x / 96;
            static const uint16_t bars[5] = { 0x001F, 0x07E0, 0xF800, 0xFFFF, 0x0000 };
            return bars[band];
        }
        if (x % 60 == 0 || y % 60 == 0)
            return 0x4208;
        unsigned r = (unsigned)x * 31 / (kW - 1);
        unsigned g = (unsigned)y * 63 / 239;
        unsigned b = (unsigned)(15.5 + 15.5 * std::sin(frame * 0.03));
        return (uint16_t)(r | (g << 5) | (b << 11));
    }

    void put_frame(double now)
    {
        frames++;
        std::vector<uint8_t> p(PPJ_VIDEO_HDR_SIZE + (size_t)kRowsPerStrip * kW * 2);
        for (int y0 = 0; y0 < kH; y0 += kRowsPerStrip) {
            ppj_video_hdr vh;
            std::memset(&vh, 0, sizeof(vh));
            vh.frame = frames;
            vh.time_us = us(now);
            vh.width = kW;
            vh.height = kH;
            vh.y = (uint16_t)y0;
            vh.rows = kRowsPerStrip;
            vh.format = PPJ_FMT_565;
            vh.flags = (uint8_t)((y0 == 0 ? PPJ_VF_FIRST : 0) |
                                 (y0 + kRowsPerStrip >= kH ? PPJ_VF_LAST : 0));
            std::memcpy(p.data(), &vh, sizeof(vh));
            uint8_t* d = p.data() + PPJ_VIDEO_HDR_SIZE;
            for (int y = y0; y < y0 + kRowsPerStrip; y++) {
                for (int x = 0; x < kW; x++) {
                    uint16_t v = pixel(x, y, (int)frames);
                    *d++ = (uint8_t)v;
                    *d++ = (uint8_t)(v >> 8);
                }
            }
            put(PPJ_PKT_VIDEO, p.data(), p.size());
        }
    }

    void put_audio(double start)
    {
        std::vector<uint8_t> p(PPJ_AUDIO_REC_SIZE + (size_t)kAudioFrames * 4);
        ppj_audio_rec r;
        std::memset(&r, 0, sizeof(r));
        r.channel = 0;
        r.samples = kAudioFrames;
        r.vol_left = r.vol_right = PPJ_AUDIO_VOL_UNITY;
        r.time_us = us(start);
        r.freq = 44100;
        r.call = (uint16_t)(audio_n / kAudioFrames + 1);
        std::memcpy(p.data(), &r, sizeof(r));
        for (int i = 0; i < kAudioFrames; i++) {
            /* A soft two-note chord that swells once a second. */
            double t = (double)(audio_n + (uint64_t)i) / 44100.0;
            double env = 0.35 + 0.25 * std::sin(2.0 * kPi * 1.0 * t);
            double v = env * (std::sin(2.0 * kPi * 220.0 * t) + 0.6 * std::sin(2.0 * kPi * 329.63 * t));
            int16_t s = (int16_t)std::lround(v * 5000.0);
            std::memcpy(p.data() + PPJ_AUDIO_REC_SIZE + (size_t)i * 4, &s, 2);
            std::memcpy(p.data() + PPJ_AUDIO_REC_SIZE + (size_t)i * 4 + 2, &s, 2);
        }
        audio_n += kAudioFrames;
        put(PPJ_PKT_AUDIO, p.data(), p.size());
    }

    void produce(double now)
    {
        if (!streaming)
            return;
        /* Never build up a backlog if the reader stalls. */
        if (queue.size() > 64)
            return;
        while ((flags & PPJ_START_AUDIO) && next_audio <= now) {
            put_audio(next_audio);
            next_audio += (double)kAudioFrames / 44100.0;
        }
        if ((flags & PPJ_START_VIDEO) && next_frame <= now) {
            /* Stamped with the moment it was due, as the PSP stamps a frame
               with the moment it copied it; like there, it reaches the PC a
               little later. */
            put_frame(next_frame);
            next_frame += fps_div / 60.0;
            if (next_frame < now)
                next_frame = now;
        }
        if (next_stats <= now) {
            ppj_stats st;
            std::memset(&st, 0, sizeof(st));
            st.time_us = us(now);
            st.frames = frames;
            st.audio_records = (uint32_t)(audio_n / kAudioFrames);
            st.capture_us = 2100;
            st.send_us = 18000;
            st.vcount = (uint32_t)(now * 60.0);
            /* (a game that shows as many pictures as the stream has frames) */
            ppj_stats_more more;
            std::memset(&more, 0, sizeof(more));
            more.busy_prio[0] = 32;
            more.busy_share[0] = 55;
            more.capture_share = 12;
            more.game_threads = 1;
            more.game_flips = frames;
            more.video_same = st.vcount > frames ? st.vcount - frames : 0;
            uint8_t both[PPJ_STATS_SIZE + PPJ_STATS_MORE_SIZE];
            std::memcpy(both, &st, PPJ_STATS_SIZE);
            std::memcpy(both + PPJ_STATS_SIZE, &more, PPJ_STATS_MORE_SIZE);
            put(PPJ_PKT_STATS, both, sizeof(both));
            next_stats += 1.0;
        }
    }
};

extern "C" {

ppj_c_demo* ppj_c_demo_new(void) { return new ppj_c_demo; }
void ppj_c_demo_free(ppj_c_demo* d) { delete d; }

void ppj_c_demo_write(ppj_c_demo* d, const uint8_t* data, size_t len, double now)
{
    ppj_cmd c;
    if (len < sizeof(c))
        return;
    std::memcpy(&c, data, sizeof(c));
    if (c.magic != PPJ_CMD_MAGIC)
        return;
    if (c.cmd == PPJ_CMD_START) {
        d->flags = c.flags;
        d->fps_div = (int)(c.arg0 & 0xFF);
        if (d->fps_div < 1) d->fps_div = 2;
        if (d->fps_div > 6) d->fps_div = 6;
        d->seq = 0;
        d->frames = 0;
        d->streaming = true;
        d->next_frame = now;
        d->next_audio = now;
        d->next_stats = now + 1.0;
        d->audio_n = 0;
        d->queue.clear();
        d->put_info(now);
    } else if (c.cmd == PPJ_CMD_STOP) {
        d->streaming = false;
        d->flags = 0;
        ppj_bye bye = { PPJ_BYE_STOPPED };
        d->put(PPJ_PKT_BYE, &bye, sizeof(bye));
    } else if (c.cmd == PPJ_CMD_HELLO) {
        d->put_info(now);
    }
}

size_t ppj_c_demo_read(ppj_c_demo* d, double now, const uint8_t** data)
{
    d->produce(now);
    if (d->queue.empty())
        return 0;
    d->current.swap(d->queue.front());
    d->queue.pop_front();
    *data = d->current.data();
    return d->current.size();
}

}  // extern "C"
