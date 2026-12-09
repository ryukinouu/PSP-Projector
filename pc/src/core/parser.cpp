#include "parser.h"

#include <cstring>

namespace ppj {

namespace {

const uint8_t kMagic[4] = { 'S', 'P', 'S', 'P' };

/* Largest transfer the plugin can produce, with room to spare. */
const size_t kMaxPacket = PPJ_PKT_HDR_SIZE + PPJ_MAX_PAYLOAD + 64;

bool video_ok(const uint8_t* payload, uint32_t length)
{
    ppj_video_hdr h;
    if (length < PPJ_VIDEO_HDR_SIZE)
        return false;
    std::memcpy(&h, payload, sizeof(h));
    if (h.format > PPJ_FMT_8888)
        return false;
    if (h.width == 0 || h.width > 1024 || h.height == 0 || h.height > 1024)
        return false;
    if (h.rows == 0 || (uint32_t)h.y + h.rows > h.height)
        return false;
    return length == PPJ_VIDEO_HDR_SIZE + (uint32_t)h.rows * h.width * bytes_per_pixel(h.format);
}

bool audio_ok(const uint8_t* payload, uint32_t length)
{
    uint32_t off = 0;
    if (length == 0)
        return false;
    while (off < length) {
        ppj_audio_rec r;
        if (length - off < PPJ_AUDIO_REC_SIZE)
            return false;
        std::memcpy(&r, payload + off, sizeof(r));
        if (r.channel >= PPJ_AUDIO_CHANNELS || r.samples == 0 || r.samples > PPJ_AUDIO_MAX_SAMPLES)
            return false;
        uint32_t bytes = (uint32_t)r.samples * ((r.flags & PPJ_AF_MONO) ? 2 : 4);
        if (length - off - PPJ_AUDIO_REC_SIZE < bytes)
            return false;
        off += PPJ_AUDIO_REC_SIZE + bytes;
    }
    return true;
}

}  // namespace

void StreamParser::reset()
{
    buf_.clear();
    packets_ = skipped_ = lost_ = 0;
    next_seq_ = 0;
    have_seq_ = false;
}

StreamParser::Check StreamParser::check(const uint8_t* p, size_t avail, size_t* total) const
{
    ppj_pkt_hdr h;

    if (avail < PPJ_PKT_HDR_SIZE)
        return Check::NeedMore;
    std::memcpy(&h, p, sizeof(h));
    if (h.magic != PPJ_PKT_MAGIC)
        return Check::Bad;
    if (h.type < PPJ_PKT_INFO || h.type > PPJ_PKT_BYE || h.pad > 63 || h.length > PPJ_MAX_PAYLOAD)
        return Check::Bad;

    /* Sizes that can be judged from the header alone. */
    switch (h.type) {
    case PPJ_PKT_INFO:
        if (h.length < PPJ_INFO_SIZE || h.length > 256) return Check::Bad;
        break;
    case PPJ_PKT_STATS:
        if (h.length < PPJ_STATS_SIZE || h.length > 256) return Check::Bad;
        break;
    case PPJ_PKT_BYE:
        if (h.length < sizeof(ppj_bye) || h.length > 64) return Check::Bad;
        break;
    case PPJ_PKT_VIDEO:
        if (h.length < PPJ_VIDEO_HDR_SIZE) return Check::Bad;
        break;
    default:
        break;
    }

    *total = PPJ_PKT_HDR_SIZE + (size_t)h.length + h.pad;

    const uint8_t* payload = p + PPJ_PKT_HDR_SIZE;
    if (h.type == PPJ_PKT_VIDEO) {
        /* The video header says how long the packet must be; check it early
           so a false magic inside pixel data is rejected without waiting. */
        if (avail < PPJ_PKT_HDR_SIZE + PPJ_VIDEO_HDR_SIZE)
            return Check::NeedMore;
        if (!video_ok(payload, h.length))
            return Check::Bad;
    }
    if (avail < *total)
        return Check::NeedMore;
    if (h.type == PPJ_PKT_AUDIO && !audio_ok(payload, h.length))
        return Check::Bad;
    return Check::Ok;
}

void StreamParser::deliver(const uint8_t* p, PacketSink& sink)
{
    ppj_pkt_hdr h;
    std::memcpy(&h, p, sizeof(h));
    const uint8_t* payload = p + PPJ_PKT_HDR_SIZE;

    packets_++;
    /* Numbering restarts with the INFO that answers a START. */
    if (h.type == PPJ_PKT_INFO && h.seq == 0) {
        have_seq_ = false;
    }
    if (have_seq_ && h.seq != next_seq_)
        lost_ += (uint32_t)(h.seq - next_seq_) < 0x10000u ? (uint32_t)(h.seq - next_seq_) : 1;
    next_seq_ = h.seq + 1;
    have_seq_ = true;

    switch (h.type) {
    case PPJ_PKT_INFO: {
        ppj_info info;
        std::memcpy(&info, payload, sizeof(info));
        sink.on_info(info);
        break;
    }
    case PPJ_PKT_VIDEO: {
        ppj_video_hdr vh;
        std::memcpy(&vh, payload, sizeof(vh));
        sink.on_video(vh, payload + PPJ_VIDEO_HDR_SIZE);
        break;
    }
    case PPJ_PKT_AUDIO: {
        uint32_t off = 0;
        while (off < h.length) {
            ppj_audio_rec r;
            std::memcpy(&r, payload + off, sizeof(r));
            sink.on_audio(r, payload + off + PPJ_AUDIO_REC_SIZE);
            off += PPJ_AUDIO_REC_SIZE + (uint32_t)r.samples * ((r.flags & PPJ_AF_MONO) ? 2 : 4);
        }
        break;
    }
    case PPJ_PKT_STATS: {
        ppj_stats st;
        ppj_stats_more more;
        const bool has_more = h.length >= PPJ_STATS_SIZE + PPJ_STATS_MORE_SIZE;
        std::memcpy(&st, payload, sizeof(st));
        if (has_more)
            std::memcpy(&more, payload + PPJ_STATS_SIZE, sizeof(more));
        sink.on_stats(st, has_more ? &more : nullptr);
        break;
    }
    case PPJ_PKT_BYE: {
        ppj_bye bye;
        std::memcpy(&bye, payload, sizeof(bye));
        sink.on_bye(bye.reason);
        break;
    }
    default:
        break;
    }
}

void StreamParser::end_of_transfer()
{
    skipped_ += buf_.size();
    buf_.clear();
}

void StreamParser::feed(const uint8_t* data, size_t len, PacketSink& sink)
{
    buf_.insert(buf_.end(), data, data + len);

    size_t pos = 0;
    const size_t n = buf_.size();

    while (pos < n) {
        /* Find the next possible packet start. */
        const uint8_t* hit = static_cast<const uint8_t*>(std::memchr(buf_.data() + pos, kMagic[0], n - pos));
        if (hit == nullptr) {
            skipped_ += n - pos;
            pos = n;
            break;
        }
        size_t at = (size_t)(hit - buf_.data());
        skipped_ += at - pos;
        pos = at;
        if (n - pos < 4) {
            /* Too few bytes to compare the magic; keep them if they could match. */
            if (std::memcmp(buf_.data() + pos, kMagic, n - pos) == 0)
                break;
            skipped_++;
            pos++;
            continue;
        }

        size_t total = 0;
        Check c = check(buf_.data() + pos, n - pos, &total);
        if (c == Check::NeedMore)
            break;
        if (c == Check::Bad) {
            skipped_++;
            pos++;
            continue;
        }
        deliver(buf_.data() + pos, sink);
        pos += total;
    }

    buf_.erase(buf_.begin(), buf_.begin() + (std::ptrdiff_t)pos);
    /* A header that promises more than any real packet is never trusted
       (check() bounds it), so this only guards against logic errors. */
    if (buf_.size() > kMaxPacket) {
        skipped_ += buf_.size();
        buf_.clear();
    }
}

}  // namespace ppj
