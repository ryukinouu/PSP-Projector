/*
 * Turns the byte stream coming from the PSP into validated packets.
 *
 * No Windows dependencies: this file is also built for the unit tests.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "pspprojector_proto.h"

namespace ppj {

/* Receives packets whose headers and sizes have already been checked. */
struct PacketSink {
    virtual ~PacketSink() = default;
    virtual void on_info(const ppj_info& info) = 0;
    /* `pixels` holds hdr.rows * hdr.width pixels in hdr.format. */
    virtual void on_video(const ppj_video_hdr& hdr, const uint8_t* pixels) = 0;
    /* `samples` holds rec.samples frames of signed 16-bit audio. */
    virtual void on_audio(const ppj_audio_rec& rec, const uint8_t* samples) = 0;
    /* `more` is null if the plugin is older than 1.1. */
    virtual void on_stats(const ppj_stats& stats, const ppj_stats_more* more) = 0;
    virtual void on_bye(uint32_t reason) = 0;
};

class StreamParser {
public:
    /* Forget buffered bytes and counters (new connection). */
    void reset();

    /* Hand over received bytes; complete packets are delivered to `sink`. */
    void feed(const uint8_t* data, size_t len, PacketSink& sink);

    /*
     * Tell the parser that a USB transfer ended here. The plugin sends each
     * packet as one transfer, so a packet still incomplete at this point was
     * cut off and is dropped instead of being completed with whatever
     * arrives next.
     */
    void end_of_transfer();

    uint64_t packets() const { return packets_; }
    uint64_t skipped_bytes() const { return skipped_; }     /* garbage discarded */
    uint64_t lost_packets() const { return lost_; }         /* sequence gaps     */

private:
    enum class Check { Ok, NeedMore, Bad };
    Check check(const uint8_t* p, size_t avail, size_t* total) const;
    void deliver(const uint8_t* p, PacketSink& sink);

    std::vector<uint8_t> buf_;
    uint64_t packets_ = 0;
    uint64_t skipped_ = 0;
    uint64_t lost_ = 0;
    uint32_t next_seq_ = 0;
    bool have_seq_ = false;
};

/* Bytes per pixel of an PPJ_FMT_* value. */
inline unsigned bytes_per_pixel(unsigned fmt) { return fmt == PPJ_FMT_8888 ? 4u : 2u; }

}  // namespace ppj
