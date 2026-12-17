/*
 * Pixel conversion and frame assembly.
 *
 * Frames arrive as horizontal strips. The assembler converts each strip to
 * 32-bit BGRA (the layout Windows wants: 0xFFRRGGBB as a little-endian word)
 * and reports when a whole frame has been received.
 *
 * No Windows dependencies: this file is also built for the unit tests.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "pspprojector_proto.h"

namespace ppj {

/* Convert `count` pixels of an PPJ_FMT_* format to 0xFFRRGGBB words. */
void convert_pixels(unsigned fmt, const uint8_t* src, uint32_t* dst, size_t count);

class FrameAssembler {
public:
    /* Forget any partial frame. */
    void reset();

    /*
     * Add one strip. Returns true when it completed a frame; the frame can
     * then be read with pixels()/width()/height() until the next call.
     */
    bool add_strip(const ppj_video_hdr& hdr, const uint8_t* pixels);

    const std::vector<uint32_t>& pixels() const { return done_; }
    int width() const { return done_w_; }
    int height() const { return done_h_; }
    uint32_t time_us() const { return done_time_; }
    uint32_t frame_number() const { return done_frame_; }

    uint64_t incomplete_frames() const { return incomplete_; }

private:
    std::vector<uint32_t> work_, done_;
    int w_ = 0, h_ = 0;
    int next_y_ = 0;
    uint32_t frame_ = 0;
    bool open_ = false;
    int done_w_ = 0, done_h_ = 0;
    uint32_t done_time_ = 0, done_frame_ = 0;
    uint64_t incomplete_ = 0;
};

}  // namespace ppj
