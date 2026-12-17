/*
 * A stand-in for the PSP: produces the same packets the plugin would, with a
 * moving test picture and a steady tone. Started with "PSP-Projector.exe --demo".
 *
 * It exercises the whole receive path (parser, frame assembly, mixer, sound
 * output, drawing) without hardware, and lets a Discord share be set up and
 * checked before the PSP is involved.
 */
#include "usb_link.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

#include "pspprojector_proto.h"

namespace ppj {

namespace {

const int kW = 480, kH = 272, kRowsPerStrip = 34;
const int kAudioFrames = 512;
const double kPi = 3.14159265358979323846;

class DemoLink : public UsbLink {
public:
    DemoLink()
    {
        QueryPerformanceFrequency(&freq_);
        QueryPerformanceCounter(&t0_);
    }

    bool write(const void* data, int len, int) override
    {
        ppj_cmd c;
        if (len < (int)sizeof(c))
            return false;
        std::memcpy(&c, data, sizeof(c));
        if (c.magic != PPJ_CMD_MAGIC)
            return true;
        if (c.cmd == PPJ_CMD_START) {
            flags_ = c.flags;
            fps_div_ = (int)(c.arg0 & 0xFF);
            if (fps_div_ < 1) fps_div_ = 2;
            if (fps_div_ > 6) fps_div_ = 6;
            seq_ = 0;
            frames_ = 0;
            streaming_ = true;
            double now = seconds();
            next_frame_ = now;
            next_audio_ = now;
            next_stats_ = now + 1.0;
            audio_n_ = 0;
            queue_.clear();
            put_info();
        } else if (c.cmd == PPJ_CMD_STOP) {
            streaming_ = false;
            flags_ = 0;
            ppj_bye bye = { PPJ_BYE_STOPPED };
            put(PPJ_PKT_BYE, &bye, sizeof(bye));
        } else if (c.cmd == PPJ_CMD_HELLO) {
            put_info();
        }
        return true;
    }

    int read(const uint8_t** data, int timeout_ms) override
    {
        DWORD deadline = GetTickCount() + (DWORD)timeout_ms;
        for (;;) {
            produce();
            if (!queue_.empty()) {
                current_.swap(queue_.front());
                queue_.pop_front();
                *data = current_.data();
                return (int)current_.size();
            }
            if ((int)(deadline - GetTickCount()) <= 0)
                return 0;
            Sleep(1);
        }
    }

    const char* backend() const override { return "demo"; }

private:
    double seconds() const
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return (double)(t.QuadPart - t0_.QuadPart) / (double)freq_.QuadPart;
    }
    static uint32_t us(double s) { return (uint32_t)(uint64_t)(s * 1e6); }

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
        h.seq = seq_++;
        std::memcpy(p.data(), &h, sizeof(h));
        std::memcpy(p.data() + PPJ_PKT_HDR_SIZE, payload, len);
        p.resize(p.size() + h.pad, 0);
        queue_.push_back(std::move(p));
    }

    void put_info()
    {
        ppj_info i;
        std::memset(&i, 0, sizeof(i));
        i.proto_version = PPJ_PROTO_VERSION;
        i.plugin_version = PPJ_PLUGIN_VERSION;
        i.devkit = 0x06060110;
        i.model = 2;
        i.usb_speed = 2;
        i.video_state = (flags_ & PPJ_START_VIDEO) ? PPJ_VIDEO_FULL : PPJ_VIDEO_OFF;
        i.audio_state = (flags_ & PPJ_START_AUDIO) ? PPJ_AUDIO_ON : PPJ_AUDIO_OFF;
        i.video_partition = 9;
        i.audio_partition = 9;
        i.stream_flags = flags_;
        i.fps_div = (uint8_t)fps_div_;
        i.free_kernel = 1500 * 1024;
        i.free_user = 6000 * 1024;
        i.free_ext = 15000 * 1024;
        i.time_us = us(seconds());
        put(PPJ_PKT_INFO, &i, sizeof(i));
    }

    /* Test picture: colour ramps, a grid, and a box bouncing around. */
    uint16_t pixel(int x, int y, int frame) const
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
        frames_++;
        std::vector<uint8_t> p(PPJ_VIDEO_HDR_SIZE + (size_t)kRowsPerStrip * kW * 2);
        for (int y0 = 0; y0 < kH; y0 += kRowsPerStrip) {
            ppj_video_hdr vh;
            std::memset(&vh, 0, sizeof(vh));
            vh.frame = frames_;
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
                    uint16_t v = pixel(x, y, (int)frames_);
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
        r.call = (uint16_t)(audio_n_ / kAudioFrames + 1);
        std::memcpy(p.data(), &r, sizeof(r));
        for (int i = 0; i < kAudioFrames; i++) {
            /* A soft two-note chord that swells once a second. */
            double t = (double)(audio_n_ + (uint64_t)i) / 44100.0;
            double env = 0.35 + 0.25 * std::sin(2.0 * kPi * 1.0 * t);
            double v = env * (std::sin(2.0 * kPi * 220.0 * t) + 0.6 * std::sin(2.0 * kPi * 329.63 * t));
            int16_t s = (int16_t)std::lround(v * 5000.0);
            std::memcpy(p.data() + PPJ_AUDIO_REC_SIZE + (size_t)i * 4, &s, 2);
            std::memcpy(p.data() + PPJ_AUDIO_REC_SIZE + (size_t)i * 4 + 2, &s, 2);
        }
        audio_n_ += kAudioFrames;
        put(PPJ_PKT_AUDIO, p.data(), p.size());
    }

    void produce()
    {
        if (!streaming_)
            return;
        double now = seconds();
        /* Never build up a backlog if the reader stalls. */
        if (queue_.size() > 64)
            return;
        while ((flags_ & PPJ_START_AUDIO) && next_audio_ <= now) {
            put_audio(next_audio_);
            next_audio_ += (double)kAudioFrames / 44100.0;
        }
        if ((flags_ & PPJ_START_VIDEO) && next_frame_ <= now) {
            /* Stamped with the moment it was due, as the PSP stamps a frame
               with the moment it copied it; like there, it reaches the PC a
               little later. */
            put_frame(next_frame_);
            next_frame_ += fps_div_ / 60.0;
            if (next_frame_ < now)
                next_frame_ = now;
        }
        if (next_stats_ <= now) {
            ppj_stats st;
            std::memset(&st, 0, sizeof(st));
            st.time_us = us(now);
            st.frames = frames_;
            st.audio_records = (uint32_t)(audio_n_ / kAudioFrames);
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
            more.game_flips = frames_;
            more.video_same = st.vcount > frames_ ? st.vcount - frames_ : 0;
            uint8_t both[PPJ_STATS_SIZE + PPJ_STATS_MORE_SIZE];
            std::memcpy(both, &st, PPJ_STATS_SIZE);
            std::memcpy(both + PPJ_STATS_SIZE, &more, PPJ_STATS_MORE_SIZE);
            put(PPJ_PKT_STATS, both, sizeof(both));
            next_stats_ += 1.0;
        }
    }

    LARGE_INTEGER freq_, t0_;
    std::deque<std::vector<uint8_t>> queue_;
    std::vector<uint8_t> current_;
    bool streaming_ = false;
    uint8_t flags_ = 0;
    int fps_div_ = 2;
    uint32_t seq_ = 0;
    uint32_t frames_ = 0;
    uint64_t audio_n_ = 0;
    double next_frame_ = 0, next_audio_ = 0, next_stats_ = 0;
};

bool g_demo = false;

}  // namespace

void usb_set_demo(bool on) { g_demo = on; }
bool usb_demo() { return g_demo; }
std::unique_ptr<UsbLink> usb_open_demo() { return std::unique_ptr<UsbLink>(new DemoLink()); }

}  // namespace ppj
