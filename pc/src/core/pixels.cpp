#include "pixels.h"

#include <cstring>
#include <mutex>

namespace ppj {

namespace {

uint32_t g_lut[3][65536];
std::once_flag g_lut_once;

inline uint32_t expand5(uint32_t v) { return (v << 3) | (v >> 2); }
inline uint32_t expand6(uint32_t v) { return (v << 2) | (v >> 4); }
inline uint32_t expand4(uint32_t v) { return (v << 4) | v; }

void build_luts()
{
    for (uint32_t p = 0; p < 65536; p++) {
        uint32_t r, g, b;

        r = expand5(p & 0x1F); g = expand6((p >> 5) & 0x3F); b = expand5((p >> 11) & 0x1F);
        g_lut[PPJ_FMT_565][p] = 0xFF000000u | (r << 16) | (g << 8) | b;

        r = expand5(p & 0x1F); g = expand5((p >> 5) & 0x1F); b = expand5((p >> 10) & 0x1F);
        g_lut[PPJ_FMT_5551][p] = 0xFF000000u | (r << 16) | (g << 8) | b;

        r = expand4(p & 0xF); g = expand4((p >> 4) & 0xF); b = expand4((p >> 8) & 0xF);
        g_lut[PPJ_FMT_4444][p] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }
}

}  // namespace

void convert_pixels(unsigned fmt, const uint8_t* src, uint32_t* dst, size_t count)
{
    if (fmt == PPJ_FMT_8888) {
        for (size_t i = 0; i < count; i++) {
            /* Source bytes are R, G, B, A. */
            dst[i] = 0xFF000000u | ((uint32_t)src[0] << 16) | ((uint32_t)src[1] << 8) | src[2];
            src += 4;
        }
        return;
    }
    if (fmt > PPJ_FMT_4444)
        return;
    std::call_once(g_lut_once, build_luts);
    const uint32_t* lut = g_lut[fmt];
    for (size_t i = 0; i < count; i++) {
        dst[i] = lut[(uint32_t)src[0] | ((uint32_t)src[1] << 8)];
        src += 2;
    }
}

void FrameAssembler::reset()
{
    open_ = false;
    next_y_ = 0;
}

bool FrameAssembler::add_strip(const ppj_video_hdr& hdr, const uint8_t* pixels)
{
    /* The parser guarantees: format valid, 1 <= width,height <= 1024,
       rows >= 1 and y + rows <= height. */
    const bool first = (hdr.flags & PPJ_VF_FIRST) != 0;

    if (first || !open_ || hdr.frame != frame_ || hdr.width != w_ || hdr.height != h_) {
        if (open_)
            incomplete_++;          /* the previous frame never finished    */
        open_ = false;
        if (!first || hdr.y != 0)
            return false;           /* joined mid-frame: wait for the next  */
        w_ = hdr.width;
        h_ = hdr.height;
        frame_ = hdr.frame;
        next_y_ = 0;
        work_.resize((size_t)w_ * h_);
        open_ = true;
    }

    if (hdr.y != next_y_) {
        /* A strip is missing or repeated: this frame cannot be completed. */
        open_ = false;
        incomplete_++;
        return false;
    }

    convert_pixels(hdr.format, pixels, work_.data() + (size_t)hdr.y * w_, (size_t)hdr.rows * w_);
    next_y_ += hdr.rows;

    if (hdr.flags & PPJ_VF_LAST) {
        open_ = false;
        if (next_y_ != h_) {
            incomplete_++;
            return false;
        }
        done_.swap(work_);
        done_w_ = w_;
        done_h_ = h_;
        done_time_ = hdr.time_us;
        done_frame_ = hdr.frame;
        return true;
    }
    if (next_y_ >= h_) {
        /* All rows arrived but the last one was not marked: treat as broken. */
        open_ = false;
        incomplete_++;
    }
    return false;
}

}  // namespace ppj
