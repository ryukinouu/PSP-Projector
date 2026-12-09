/*
 * Host-side tests for the PC app's core logic: the stream parser, the frame
 * assembler / pixel conversion, the audio mixer, automatic smoothness and the
 * Raven Suite Pro entitlement.
 *
 * Built with -fsanitize=address,undefined so memory errors fail the run.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pspprojector_proto.h"
#include "core/ed25519.h"
#include "core/entitlement.h"
#include "core/mixer.h"
#include "core/pacing.h"
#include "core/parser.h"
#include "core/pixels.h"
#include "core/smooth.h"
#include "core/util.h"

using namespace ppj;

static int g_fail;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

static uint32_t g_seed = 987654321u;
static uint32_t rnd()
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed >> 8;
}
static double rnd01() { return (rnd() & 0xFFFFFF) / 16777216.0; }

/* ---- packet building ------------------------------------------------------ */

static void put_packet(std::vector<uint8_t>& out, int type, uint32_t seq,
                       const std::vector<uint8_t>& payload)
{
    ppj_pkt_hdr h;
    h.magic = PPJ_PKT_MAGIC;
    h.type = (uint8_t)type;
    h.flags = 0;
    h.pad = ((PPJ_PKT_HDR_SIZE + payload.size()) & 63) ? 0 : 4;
    h.length = (uint32_t)payload.size();
    h.seq = seq;
    const uint8_t* p = (const uint8_t*)&h;
    out.insert(out.end(), p, p + sizeof(h));
    out.insert(out.end(), payload.begin(), payload.end());
    out.insert(out.end(), h.pad, (uint8_t)0xEE);
}

template <typename T>
static std::vector<uint8_t> bytes_of(const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    return std::vector<uint8_t>(p, p + sizeof(T));
}

static std::vector<uint8_t> video_payload(uint32_t frame, int w, int h, int y, int rows,
                                          int fmt, int flags, uint8_t fill)
{
    ppj_video_hdr vh;
    std::memset(&vh, 0, sizeof(vh));
    vh.frame = frame;
    vh.time_us = frame * 1000;
    vh.width = (uint16_t)w;
    vh.height = (uint16_t)h;
    vh.y = (uint16_t)y;
    vh.rows = (uint16_t)rows;
    vh.format = (uint8_t)fmt;
    vh.flags = (uint8_t)flags;
    std::vector<uint8_t> p = bytes_of(vh);
    p.insert(p.end(), (size_t)rows * w * bytes_per_pixel(fmt), fill);
    return p;
}

static void append_audio_rec(std::vector<uint8_t>& p, int ch, int flags, int samples,
                             uint32_t time_us, uint16_t call, uint8_t fill)
{
    ppj_audio_rec r;
    std::memset(&r, 0, sizeof(r));
    r.channel = (uint8_t)ch;
    r.flags = (uint8_t)flags;
    r.samples = (uint16_t)samples;
    r.vol_left = r.vol_right = 0x8000;
    r.time_us = time_us;
    r.freq = 44100;
    r.call = call;
    std::vector<uint8_t> b = bytes_of(r);
    p.insert(p.end(), b.begin(), b.end());
    p.insert(p.end(), (size_t)samples * ((flags & PPJ_AF_MONO) ? 2 : 4), fill);
}

struct CountSink : PacketSink {
    int info = 0, video = 0, audio = 0, stats = 0, stats_more = 0, bye = 0;
    uint32_t game_flips = 0;
    uint64_t video_bytes = 0, audio_frames = 0;
    uint32_t last_frame = 0;
    bool content_ok = true;
    void on_info(const ppj_info& i) override
    {
        info++;
        if (i.proto_version != PPJ_PROTO_VERSION) content_ok = false;
    }
    void on_video(const ppj_video_hdr& h, const uint8_t* px) override
    {
        video++;
        size_t n = (size_t)h.rows * h.width * bytes_per_pixel(h.format);
        video_bytes += n;
        last_frame = h.frame;
        for (size_t i = 0; i < n; i++)
            if (px[i] != (uint8_t)h.frame) { content_ok = false; break; }
    }
    void on_audio(const ppj_audio_rec& r, const uint8_t* s) override
    {
        audio++;
        audio_frames += r.samples;
        size_t n = (size_t)r.samples * ((r.flags & PPJ_AF_MONO) ? 2 : 4);
        for (size_t i = 0; i < n; i++)
            if (s[i] != (uint8_t)r.call) { content_ok = false; break; }
    }
    void on_stats(const ppj_stats&, const ppj_stats_more* more) override
    {
        stats++;
        if (more != nullptr) {
            stats_more++;
            game_flips = more->game_flips;
        }
    }
    void on_bye(uint32_t) override { bye++; }
};

/* ---- parser ---------------------------------------------------------------- */

static std::vector<uint8_t> make_stream(int frames, int* n_video, int* n_audio)
{
    std::vector<uint8_t> s;
    uint32_t seq = 0;
    ppj_info info;
    std::memset(&info, 0, sizeof(info));
    info.proto_version = PPJ_PROTO_VERSION;
    put_packet(s, PPJ_PKT_INFO, seq++, bytes_of(info));
    *n_video = *n_audio = 0;
    uint16_t call = 0;
    for (int f = 1; f <= frames; f++) {
        for (int i = 0; i < 8; i++) {
            int flags = (i == 0 ? PPJ_VF_FIRST : 0) | (i == 7 ? PPJ_VF_LAST : 0);
            put_packet(s, PPJ_PKT_VIDEO, seq++,
                       video_payload((uint32_t)f, 480, 272, i * 34, 34, PPJ_FMT_565, flags, (uint8_t)f));
            (*n_video)++;
            if (i % 3 == 0) {
                std::vector<uint8_t> a;
                call++;
                append_audio_rec(a, 0, 0, 512, (uint32_t)f * 1000, call, (uint8_t)call);
                (*n_audio)++;
                call++;
                append_audio_rec(a, 8, PPJ_AF_MONO, 1024, (uint32_t)f * 1000, call, (uint8_t)call);
                (*n_audio)++;
                put_packet(s, PPJ_PKT_AUDIO, seq++, a);
            }
        }
        /* Statistics as plugin 1.0 sends them, and as 1.1 does: with what
           the game itself shows. */
        ppj_stats st;
        std::memset(&st, 0, sizeof(st));
        std::vector<uint8_t> stats = bytes_of(st);
        if (f % 2 == 0) {
            ppj_stats_more more;
            std::memset(&more, 0, sizeof(more));
            more.game_flips = (uint32_t)f * 30;
            more.video_same = (uint32_t)f;
            std::vector<uint8_t> m = bytes_of(more);
            stats.insert(stats.end(), m.begin(), m.end());
        }
        put_packet(s, PPJ_PKT_STATS, seq++, stats);
    }
    ppj_bye bye;
    bye.reason = PPJ_BYE_STOPPED;
    put_packet(s, PPJ_PKT_BYE, seq++, bytes_of(bye));
    return s;
}

static void test_parser()
{
    int nv, na;
    std::vector<uint8_t> s = make_stream(5, &nv, &na);

    /* Whole stream at once. */
    {
        StreamParser p;
        CountSink k;
        p.feed(s.data(), s.size(), k);
        CHECK(k.info == 1 && k.video == nv && k.audio == na && k.stats == 5 && k.bye == 1);
        CHECK(k.stats_more == 2 && k.game_flips == 120);
        CHECK(k.content_ok);
        CHECK(p.skipped_bytes() == 0 && p.lost_packets() == 0);
    }
    /* Arbitrary chunking must give the same result. */
    for (int round = 0; round < 30; round++) {
        StreamParser p;
        CountSink k;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t n = 1 + rnd() % (round < 10 ? 7 : 70000);
            n = std::min(n, s.size() - pos);
            p.feed(s.data() + pos, n, k);
            pos += n;
        }
        CHECK(k.info == 1 && k.video == nv && k.audio == na && k.stats == 5 && k.bye == 1);
        CHECK(k.content_ok);
        CHECK(p.skipped_bytes() == 0 && p.lost_packets() == 0);
    }
    /* Garbage in front, between and after; every real packet still arrives. */
    {
        std::vector<uint8_t> g;
        const char junk[] = "SPSPSSPSPxxxxSPS";
        g.insert(g.end(), junk, junk + sizeof(junk) - 1);
        for (int i = 0; i < 3000; i++) g.push_back((uint8_t)rnd());
        g.insert(g.end(), s.begin(), s.end());
        for (int i = 0; i < 100; i++) g.push_back('S');
        StreamParser p;
        CountSink k;
        size_t pos = 0;
        while (pos < g.size()) {
            size_t n = std::min<size_t>(1 + rnd() % 5000, g.size() - pos);
            p.feed(g.data() + pos, n, k);
            pos += n;
        }
        CHECK(k.info == 1 && k.video == nv && k.audio == na && k.bye == 1);
        CHECK(k.content_ok);
        CHECK(p.skipped_bytes() >= 3000);
    }
    /* A packet cut short (unplugged mid-transfer) followed by a new stream.
       With the transfer boundary known, nothing of the new stream is lost. */
    {
        StreamParser p;
        CountSink k;
        p.feed(s.data(), 20000, k);
        p.end_of_transfer();
        CHECK(k.info == 1 && k.video == 0);
        p.feed(s.data(), s.size(), k);
        p.end_of_transfer();
        CHECK(k.info == 2 && k.video == nv && k.audio == na && k.bye == 1);
        CHECK(k.content_ok);
    }
    /* Without the boundary the parser still finds its way back. */
    {
        std::vector<uint8_t> g(s.begin(), s.begin() + 20000);
        g.insert(g.end(), s.begin(), s.end());
        StreamParser p;
        CountSink k;
        p.feed(g.data(), g.size(), k);
        CHECK(k.bye == 1 && k.stats == 5);
        CHECK(k.video >= nv - 2);
    }
    /* A dropped packet is counted. */
    {
        std::vector<uint8_t> a, b;
        ppj_stats st;
        std::memset(&st, 0, sizeof(st));
        put_packet(a, PPJ_PKT_STATS, 10, bytes_of(st));
        put_packet(a, PPJ_PKT_STATS, 11, bytes_of(st));
        put_packet(a, PPJ_PKT_STATS, 14, bytes_of(st));
        StreamParser p;
        CountSink k;
        p.feed(a.data(), a.size(), k);
        CHECK(k.stats == 3 && p.lost_packets() == 2);
    }
    /* Headers with impossible contents are rejected, not trusted. */
    {
        std::vector<uint8_t> a;
        put_packet(a, PPJ_PKT_VIDEO, 0, video_payload(1, 480, 272, 0, 34, PPJ_FMT_565, 1, 1));
        std::vector<uint8_t> bad;
        bad = a; bad[4] = 9;                                    /* unknown type        */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.video == 0); }
        bad = a; bad[16 + 8] = 0xFF; bad[16 + 9] = 0xFF;        /* absurd width        */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.video == 0); }
        bad = a; bad[16 + 12] = 250; bad[16 + 13] = 0;          /* y + rows > height   */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.video == 0); }
        bad = a; bad[16 + 16] = 7;                              /* unknown format      */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.video == 0); }
        bad = a; bad[8] ^= 0x10;                                /* length disagrees    */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.video == 0); }

        std::vector<uint8_t> au, pl;
        append_audio_rec(pl, 0, 0, 100, 0, 1, 1);
        put_packet(au, PPJ_PKT_AUDIO, 0, pl);
        bad = au; bad[16] = 9;                                  /* channel out of range */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.audio == 0); }
        bad = au; bad[16 + 2] = 0; bad[16 + 3] = 0;             /* zero samples         */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.audio == 0); }
        bad = au; bad[16 + 2] = 0xFF; bad[16 + 3] = 0x7F;       /* too many samples     */
        { StreamParser p; CountSink k; p.feed(bad.data(), bad.size(), k); CHECK(k.audio == 0); }
        { StreamParser p; CountSink k; p.feed(au.data(), au.size(), k); CHECK(k.audio == 1); }
    }
    /* Random bytes and randomly damaged streams: must not crash or run away. */
    for (int round = 0; round < 200; round++) {
        std::vector<uint8_t> g = s;
        for (int i = 0; i < 40; i++)
            g[rnd() % g.size()] = (uint8_t)rnd();
        if (round & 1)
            for (size_t i = 0; i < g.size(); i++) g[i] = (uint8_t)rnd();
        StreamParser p;
        CountSink k;
        size_t pos = 0;
        while (pos < g.size()) {
            size_t n = std::min<size_t>(1 + rnd() % 40000, g.size() - pos);
            p.feed(g.data() + pos, n, k);
            pos += n;
        }
        CHECK(k.video <= nv + 40 && k.audio <= na + 40);
    }
}

/* ---- pixels and frames ------------------------------------------------------ */

static void test_pixels()
{
    uint32_t out[4];
    const uint8_t p565[] = { 0x1F, 0x00, 0xE0, 0x07, 0x00, 0xF8, 0xFF, 0xFF };
    convert_pixels(PPJ_FMT_565, p565, out, 4);
    CHECK(out[0] == 0xFFFF0000u && out[1] == 0xFF00FF00u && out[2] == 0xFF0000FFu && out[3] == 0xFFFFFFFFu);

    const uint8_t p5551[] = { 0x1F, 0x00, 0xE0, 0x03, 0x00, 0x7C, 0xFF, 0x7F };
    convert_pixels(PPJ_FMT_5551, p5551, out, 4);
    CHECK(out[0] == 0xFFFF0000u && out[1] == 0xFF00FF00u && out[2] == 0xFF0000FFu && out[3] == 0xFFFFFFFFu);

    const uint8_t p4444[] = { 0x0F, 0x00, 0xF0, 0x00, 0x00, 0x0F, 0xFF, 0x0F };
    convert_pixels(PPJ_FMT_4444, p4444, out, 4);
    CHECK(out[0] == 0xFFFF0000u && out[1] == 0xFF00FF00u && out[2] == 0xFF0000FFu && out[3] == 0xFFFFFFFFu);

    const uint8_t p8888[] = { 0x12, 0x34, 0x56, 0x00, 0xFF, 0x00, 0x00, 0x80 };
    convert_pixels(PPJ_FMT_8888, p8888, out, 2);
    CHECK(out[0] == 0xFF123456u && out[1] == 0xFFFF0000u);

    /* Unknown format: leaves the output alone instead of reading wildly. */
    out[0] = 0x12345678u;
    convert_pixels(9, p8888, out, 1);
    CHECK(out[0] == 0x12345678u);
}

static bool strip(FrameAssembler& fa, uint32_t frame, int w, int h, int y, int rows,
                  int fmt, int flags, uint8_t fill)
{
    std::vector<uint8_t> p = video_payload(frame, w, h, y, rows, fmt, flags, fill);
    ppj_video_hdr vh;
    std::memcpy(&vh, p.data(), sizeof(vh));
    return fa.add_strip(vh, p.data() + sizeof(vh));
}

static void test_assembler()
{
    FrameAssembler fa;

    /* A normal 8-strip frame. */
    for (int i = 0; i < 8; i++) {
        bool done = strip(fa, 1, 480, 272, i * 34, 34, PPJ_FMT_565,
                          (i == 0 ? PPJ_VF_FIRST : 0) | (i == 7 ? PPJ_VF_LAST : 0), 0xFF);
        CHECK(done == (i == 7));
    }
    CHECK(fa.width() == 480 && fa.height() == 272 && fa.pixels().size() == 480u * 272u);
    CHECK(fa.pixels()[0] == 0xFFFFFFFFu && fa.pixels()[480 * 272 - 1] == 0xFFFFFFFFu);
    CHECK(fa.frame_number() == 1);

    /* Joining in the middle of a frame gives nothing until the next start. */
    fa.reset();
    CHECK(!strip(fa, 2, 480, 272, 34, 34, PPJ_FMT_565, 0, 0));
    CHECK(!strip(fa, 2, 480, 272, 238, 34, PPJ_FMT_565, PPJ_VF_LAST, 0));

    /* A missing strip spoils the frame; the next frame is fine. */
    CHECK(!strip(fa, 3, 480, 272, 0, 34, PPJ_FMT_565, PPJ_VF_FIRST, 0));
    CHECK(!strip(fa, 3, 480, 272, 68, 34, PPJ_FMT_565, 0, 0));
    CHECK(!strip(fa, 3, 480, 272, 238, 34, PPJ_FMT_565, PPJ_VF_LAST, 0));
    uint64_t inc = fa.incomplete_frames();
    CHECK(inc >= 1);
    for (int i = 0; i < 16; i++) {
        bool done = strip(fa, 4, 480, 272, i * 17, 17, PPJ_FMT_8888,
                          (i == 0 ? PPJ_VF_FIRST : 0) | (i == 15 ? PPJ_VF_LAST : 0), 0x40);
        CHECK(done == (i == 15));
    }
    CHECK(fa.pixels()[1000] == 0xFF404040u);

    /* A frame cut off by the next one. */
    CHECK(!strip(fa, 5, 480, 272, 0, 34, PPJ_FMT_565, PPJ_VF_FIRST, 0));
    CHECK(!strip(fa, 6, 240, 136, 0, 68, PPJ_FMT_565, PPJ_VF_FIRST, 0x00));
    CHECK(strip(fa, 6, 240, 136, 68, 68, PPJ_FMT_565, PPJ_VF_LAST, 0x00));
    CHECK(fa.width() == 240 && fa.height() == 136 && fa.pixels().size() == 240u * 136u);
    CHECK(fa.pixels()[0] == 0xFF000000u);

    /* LAST arriving before all rows. */
    CHECK(!strip(fa, 7, 480, 272, 0, 34, PPJ_FMT_565, PPJ_VF_FIRST | PPJ_VF_LAST, 0));
    /* A one-strip frame. */
    CHECK(strip(fa, 8, 16, 8, 0, 8, PPJ_FMT_5551, PPJ_VF_FIRST | PPJ_VF_LAST, 0));
    CHECK(fa.width() == 16 && fa.height() == 8);
}

/* ---- PNG and PLUGINS.TXT ---------------------------------------------------- */

static uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t ref_crc(const uint8_t* p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static void test_png()
{
    /* Decode the PNG by hand (stored deflate blocks) and compare pixels. */
    const int sizes[][2] = { { 480, 272 }, { 240, 136 }, { 1, 1 }, { 3, 5 }, { 700, 40 } };
    for (const auto& sz : sizes) {
        int w = sz[0], h = sz[1];
        std::vector<uint32_t> px((size_t)w * h);
        for (auto& p : px) p = 0xFF000000u | (rnd() & 0xFFFFFF);
        std::vector<uint8_t> png = png_encode(px.data(), w, h);
        CHECK(png.size() > 57);
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        CHECK(std::memcmp(png.data(), sig, 8) == 0);

        size_t pos = 8;
        std::vector<uint8_t> idat;
        bool end = false, ihdr = false;
        while (pos + 12 <= png.size()) {
            uint32_t len = be32(&png[pos]);
            CHECK(pos + 12 + len <= png.size());
            if (pos + 12 + len > png.size()) return;
            CHECK(be32(&png[pos + 8 + len]) == ref_crc(&png[pos + 4], len + 4));
            if (std::memcmp(&png[pos + 4], "IHDR", 4) == 0) {
                ihdr = true;
                CHECK(len == 13 && be32(&png[pos + 8]) == (uint32_t)w && be32(&png[pos + 12]) == (uint32_t)h);
                CHECK(png[pos + 16] == 8 && png[pos + 17] == 2);
            } else if (std::memcmp(&png[pos + 4], "IDAT", 4) == 0) {
                idat.insert(idat.end(), png.begin() + (std::ptrdiff_t)pos + 8,
                            png.begin() + (std::ptrdiff_t)(pos + 8 + len));
            } else if (std::memcmp(&png[pos + 4], "IEND", 4) == 0) {
                end = true;
            }
            pos += 12 + len;
        }
        CHECK(ihdr && end && pos == png.size());

        /* zlib: 2-byte header, stored blocks, Adler-32. */
        CHECK(idat.size() > 6 && idat[0] == 0x78 && ((idat[0] << 8) | idat[1]) % 31 == 0);
        std::vector<uint8_t> raw;
        size_t z = 2;
        bool last = false;
        while (!last && z + 5 <= idat.size()) {
            last = idat[z] & 1;
            CHECK((idat[z] & 6) == 0);
            unsigned n = idat[z + 1] | (idat[z + 2] << 8), nn = idat[z + 3] | (idat[z + 4] << 8);
            CHECK((n ^ nn) == 0xFFFF);
            CHECK(z + 5 + n <= idat.size());
            if (z + 5 + n > idat.size()) return;
            raw.insert(raw.end(), idat.begin() + (std::ptrdiff_t)z + 5, idat.begin() + (std::ptrdiff_t)(z + 5 + n));
            z += 5 + n;
        }
        CHECK(last && z + 4 == idat.size());
        uint32_t a = 1, b = 0;
        for (uint8_t v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
        CHECK(z + 4 <= idat.size() && be32(&idat[z]) == ((b << 16) | a));
        CHECK(raw.size() == (size_t)h * (1 + (size_t)w * 3));
        if (raw.size() != (size_t)h * (1 + (size_t)w * 3)) return;
        bool same = true;
        for (int y = 0; y < h && same; y++) {
            const uint8_t* row = &raw[(size_t)y * (1 + (size_t)w * 3)];
            if (row[0] != 0) same = false;
            for (int x = 0; x < w && same; x++) {
                uint32_t p = px[(size_t)y * w + x];
                same = row[1 + x * 3] == ((p >> 16) & 0xFF) && row[2 + x * 3] == ((p >> 8) & 0xFF) &&
                       row[3 + x * 3] == (p & 0xFF);
            }
        }
        CHECK(same);
    }
    CHECK(png_encode(nullptr, 4, 4).empty());
    uint32_t one = 0;
    CHECK(png_encode(&one, 0, 4).empty());
    CHECK(png_encode(&one, 4, -1).empty());
}

static void test_plugins_txt()
{
    const std::string line = kPluginLine;
    const std::string hb = kPluginLineHomebrew;

    /* Empty or missing file. */
    CHECK(plugins_txt_enable("") == line + "\n" + hb + "\n");
    CHECK(!plugins_txt_is_enabled(""));
    CHECK(plugins_txt_is_enabled(plugins_txt_enable("")));

    /* The user's existing file is preserved byte for byte. */
    const std::string theirs =
        "vsh, ms0:/seplugins/RemoteJoyLite.prx, off\r\n"
        "game, ms0:/seplugins/RemoteJoyLite.prx, off\r\n";
    std::string out = plugins_txt_enable(theirs);
    CHECK(out == theirs + line + "\r\n" + hb + "\r\n");
    CHECK(plugins_txt_is_enabled(out));
    CHECK(plugins_txt_enable(out) == out);             /* doing it twice changes nothing */

    /* No newline at the end of the last line. */
    out = plugins_txt_enable("game, ms0:/seplugins/other.prx, on");
    CHECK(out == "game, ms0:/seplugins/other.prx, on\n" + line + "\n" + hb + "\n");

    /* Our line present but off: switched on in place, not duplicated. */
    out = plugins_txt_enable("# my plugins\ngame, ms0:/SEPLUGINS/psp-projector.prx, off\nvsh, x.prx, on\n");
    CHECK(out == "# my plugins\ngame, ms0:/SEPLUGINS/psp-projector.prx, on\nvsh, x.prx, on\n");
    out = plugins_txt_enable("GAME ,  ms0:/seplugins/PSP-Projector.prx ,  0\r\n");
    CHECK(out == "GAME, ms0:/seplugins/PSP-Projector.prx, on\r\n");

    /* The installer writes one line for retail games and one for homebrew
       (two lines, so that either can be switched off on its own). */
    CHECK(line.compare(0, 4, "umd,") == 0);
    CHECK(hb.compare(0, 9, "homebrew,") == 0);
    CHECK(!plugins_txt_is_enabled("umd, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("homebrew, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(plugins_txt_is_enabled("umd, ms0:/seplugins/psp-projector.prx, on\nhomebrew, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(plugins_txt_is_enabled("psp, ms0:/seplugins/psp-projector.prx, on\r\napp, psp-projector.prx, on\r\n"));
    CHECK(plugins_txt_is_enabled("game, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("pops, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("umd, ms0:/seplugins/psp-projector.prx, on\nhomebrew, ms0:/seplugins/psp-projector.prx, off"));

    /* An install from before homebrew support gains the homebrew line only. */
    out = plugins_txt_enable("umd, ms0:/SEPLUGINS/psp-projector.prx, on\n");
    CHECK(out == "umd, ms0:/SEPLUGINS/psp-projector.prx, on\n" + hb + "\n");
    out = plugins_txt_enable("umd, ms0:/SEPLUGINS/psp-projector.prx, on\r\nhomebrew, ms0:/SEPLUGINS/psp-projector.prx, off\r\n");
    CHECK(out == "umd, ms0:/SEPLUGINS/psp-projector.prx, on\r\nhomebrew, ms0:/SEPLUGINS/psp-projector.prx, on\r\n");

    /* Variants the firmware accepts as "on". */
    CHECK(plugins_txt_is_enabled("game, ms0:/seplugins/psp-projector.prx, 1"));
    CHECK(plugins_txt_is_enabled("always, ms0:/seplugins/psp-projector.prx, true\r\n"));
    CHECK(plugins_txt_is_enabled("all, psp-projector.prx, Enabled"));
    /* Not for games, commented out, or malformed: not enabled. */
    CHECK(!plugins_txt_is_enabled("vsh, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("# game, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("// game, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("; game, ms0:/seplugins/psp-projector.prx, on"));
    CHECK(!plugins_txt_is_enabled("game ms0:/seplugins/psp-projector.prx on"));

    /* A line for another runlevel is left alone and a game line is added. */
    out = plugins_txt_enable("vsh, ms0:/seplugins/psp-projector.prx, on\n");
    CHECK(out == "vsh, ms0:/seplugins/psp-projector.prx, on\n" + line + "\n" + hb + "\n");

    /* Arbitrary bytes never break it and nothing is ever removed. */
    for (int i = 0; i < 3000; i++) {
        std::string junk;
        size_t n = rnd() % 200;
        for (size_t k = 0; k < n; k++) {
            static const char alphabet[] = "game,vsh psp-projector.prx on off\r\n#;/:01ms";
            junk += (rnd() % 10) ? alphabet[rnd() % (sizeof(alphabet) - 1)] : (char)rnd();
        }
        std::string res = plugins_txt_enable(junk);
        CHECK(plugins_txt_is_enabled(res));
        CHECK(res.size() >= junk.size());
        CHECK(plugins_txt_enable(res) == res);
    }
}

/* ---- audio mixer ------------------------------------------------------------ */

/*
 * Simulates a PSP feeding the mixer while a sound card drains it. Time is
 * real time in seconds; the PSP's two clocks and the arrival delay can be
 * made imperfect.
 */
struct Source {
    int channel = 0;
    int buf = 512;              /* frames per output call                   */
    int freq = 44100;
    bool mono = false;
    double tone = 441.0;        /* Hz                                       */
    double amp = 10000.0;
    double start = 0.0;         /* first buffer, real seconds               */
    double stop = 1e9;
    double gap = 0.0;           /* silence between buffers, seconds         */
    uint16_t lvol = 0x8000, rvol = 0x8000;
    /* state */
    double next = 0.0;
    uint64_t n = 0;
    uint16_t call = 0;
};

struct Pending {
    double arrive;
    ppj_audio_rec rec;
    std::vector<uint8_t> data;
};

struct Sim {
    AudioMixer mx;
    std::vector<Source> src;
    std::vector<Pending> queue;
    std::vector<float> out;         /* everything rendered, interleaved     */
    double clock_skew = 0.0;        /* PSP system clock vs real time        */
    double audio_skew = 0.0;        /* PSP audio rate vs nominal            */
    double delay_min = 0.002, delay_max = 0.006;
    double time_base_us = 1000000.0;
    int block = 441;                /* frames per sound card request        */
    bool render_enabled = true;

    void emit(Source& s)
    {
        int left = s.buf, off = 0;
        uint32_t t_us = (uint32_t)(uint64_t)(time_base_us + s.next * (1.0 + clock_skew) * 1e6);
        double arrive = s.next + delay_min + (delay_max - delay_min) * rnd01();
        s.call++;
        while (left > 0) {
            int n = std::min(left, (int)PPJ_AUDIO_MAX_SAMPLES);
            Pending p;
            std::memset(&p.rec, 0, sizeof(p.rec));
            p.arrive = arrive;
            p.rec.channel = (uint8_t)s.channel;
            p.rec.flags = (uint8_t)((s.mono ? PPJ_AF_MONO : 0) | (off ? PPJ_AF_CONT : 0));
            p.rec.samples = (uint16_t)n;
            p.rec.vol_left = s.lvol;
            p.rec.vol_right = s.rvol;
            p.rec.time_us = t_us;
            p.rec.freq = (uint16_t)s.freq;
            p.rec.call = s.call;
            p.data.resize((size_t)n * (s.mono ? 2 : 4));
            for (int i = 0; i < n; i++) {
                double ph = 2.0 * M_PI * s.tone * (double)(s.n + (uint64_t)i) / s.freq;
                int16_t v = (int16_t)std::lround(s.amp * std::sin(ph));
                if (s.mono) {
                    std::memcpy(&p.data[(size_t)i * 2], &v, 2);
                } else {
                    std::memcpy(&p.data[(size_t)i * 4], &v, 2);
                    std::memcpy(&p.data[(size_t)i * 4 + 2], &v, 2);
                }
            }
            s.n += (uint64_t)n;
            queue.push_back(std::move(p));
            left -= n;
            off += n;
        }
        /* The next buffer is accepted when this one has been played. */
        s.next += s.buf / (s.freq * (1.0 + audio_skew)) + s.gap;
    }

    void run(double seconds)
    {
        for (Source& s : src)
            s.next = s.start;
        double t = 0;
        const double dt = (double)block / AudioMixer::kRate;
        std::vector<float> buf((size_t)block * 2);
        while (t < seconds) {
            for (Source& s : src)
                while (s.next <= t && s.next < s.stop)
                    emit(s);
            std::stable_sort(queue.begin(), queue.end(),
                             [](const Pending& a, const Pending& b) { return a.arrive < b.arrive; });
            size_t k = 0;
            while (k < queue.size() && queue[k].arrive <= t) {
                mx.push(queue[k].rec, queue[k].data.data());
                k++;
            }
            queue.erase(queue.begin(), queue.begin() + (std::ptrdiff_t)k);
            if (render_enabled) {
                mx.render(buf.data(), (size_t)block, 1.0f);
                out.insert(out.end(), buf.begin(), buf.end());
            }
            t += dt;
        }
    }

    /* Largest jump between neighbouring output samples in [t0, t1). */
    double max_step(double t0, double t1, int chan = 0) const
    {
        size_t a = (size_t)(t0 * AudioMixer::kRate), b = (size_t)(t1 * AudioMixer::kRate);
        b = std::min(b, out.size() / 2);
        double m = 0;
        for (size_t i = a + 1; i < b; i++)
            m = std::max(m, (double)std::fabs(out[i * 2 + chan] - out[(i - 1) * 2 + chan]));
        return m;
    }
    double rms(double t0, double t1, int chan = 0) const
    {
        size_t a = (size_t)(t0 * AudioMixer::kRate), b = (size_t)(t1 * AudioMixer::kRate);
        b = std::min(b, out.size() / 2);
        double s = 0;
        for (size_t i = a; i < b; i++)
            s += (double)out[i * 2 + chan] * out[i * 2 + chan];
        return std::sqrt(s / (double)std::max<size_t>(1, b - a));
    }
    /* Upward zero crossings per second in [t0, t1). */
    double pitch(double t0, double t1) const
    {
        size_t a = (size_t)(t0 * AudioMixer::kRate), b = (size_t)(t1 * AudioMixer::kRate);
        b = std::min(b, out.size() / 2);
        int n = 0;
        for (size_t i = a + 1; i < b; i++)
            if (out[(i - 1) * 2] < 0 && out[i * 2] >= 0) n++;
        return n / (t1 - t0);
    }
    /* Time of the first output sample louder than `thr` at or after t0. */
    double onset(double t0, double thr) const
    {
        for (size_t i = (size_t)(t0 * AudioMixer::kRate); i < out.size() / 2; i++)
            if (std::fabs(out[i * 2]) > thr) return (double)i / AudioMixer::kRate;
        return -1;
    }
};

/* Expected output of a full-scale-volume sine of amplitude 10000. */
static const double kAmp = 10000.0 / 32768.0;
static const double kRms = kAmp / std::sqrt(2.0);
/* Largest sample-to-sample step of a clean 441 Hz sine of that amplitude. */
static const double kStep441 = kAmp * 2.0 * M_PI * 441.0 / 44100.0;

static void test_mixer_steady()
{
    /* Perfect clocks: a continuous tone must come out clean. */
    Sim s;
    s.src.push_back(Source());
    s.run(10.0);
    AudioMixer::Stats st = s.mx.stats();
    CHECK(st.resyncs == 0);
    CHECK(st.late_frames == 0);
    CHECK(std::fabs(s.rms(1.0, 10.0) - kRms) < kRms * 0.02);
    CHECK(s.max_step(1.0, 10.0) < kStep441 * 1.2);
    CHECK(std::fabs(s.pitch(1.0, 10.0) - 441.0) < 2.0);
    CHECK(st.slack_ms > 15 && st.slack_ms < 70);
}

static void test_mixer_drift()
{
    /* The PSP's audio rate and clock are both off; big buffers are split
       into continuation records. Must stay clean for a long run. */
    Sim s;
    Source a;
    a.buf = 2048;
    s.src.push_back(a);
    s.audio_skew = 0.0005;
    s.clock_skew = -0.0001;
    s.run(120.0);
    AudioMixer::Stats st = s.mx.stats();
    CHECK(st.resyncs == 0);
    CHECK(st.late_frames == 0);
    CHECK(s.max_step(2.0, 120.0) < kStep441 * 1.2);
    CHECK(std::fabs(s.rms(2.0, 120.0) - kRms) < kRms * 0.02);
    CHECK(st.slack_ms > 10 && st.slack_ms < 90);

    /* The other direction. */
    Sim s2;
    s2.src.push_back(Source());
    s2.audio_skew = -0.0005;
    s2.clock_skew = 0.0002;
    s2.run(120.0);
    st = s2.mx.stats();
    CHECK(st.resyncs == 0);
    CHECK(st.late_frames == 0);
    CHECK(s2.max_step(2.0, 120.0) < kStep441 * 1.2);
}

static void test_mixer_jitter()
{
    /* Records arrive up to 25 ms late, in bursts. */
    Sim s;
    s.src.push_back(Source());
    s.delay_min = 0.001;
    s.delay_max = 0.025;
    s.block = 480;
    s.run(30.0);
    AudioMixer::Stats st = s.mx.stats();
    CHECK(st.late_frames == 0);
    CHECK(s.max_step(3.0, 30.0) < kStep441 * 1.2);
    CHECK(std::fabs(s.rms(3.0, 30.0) - kRms) < kRms * 0.02);
}

static void test_mixer_sfx_timing()
{
    /* Two one-shot sounds 100 ms apart on the PSP must be 100 ms apart on
       the PC, with and without background music keeping the timeline busy. */
    for (int with_music = 0; with_music < 2; with_music++) {
        Sim s;
        if (with_music) {
            Source m;
            m.amp = 0;                      /* silent, but present          */
            s.src.push_back(m);
        }
        Source a, b;
        a.channel = 3; a.buf = 2048; a.tone = 2000; a.start = 2.0; a.stop = 2.001;
        b.channel = 5; b.buf = 2048; b.tone = 2000; b.start = 2.1; b.stop = 2.101; b.mono = true;
        s.src.push_back(a);
        s.src.push_back(b);
        s.run(4.0);
        double t1 = s.onset(1.0, 0.05);
        double t2 = s.onset(t1 + 0.06, 0.05);
        CHECK(t1 > 2.0 && t1 < 2.2);
        CHECK(t2 > 0);
        CHECK(std::fabs((t2 - t1) - 0.100) < 0.004);
        /* Each burst lasts 2048 frames (46 ms), then silence. */
        CHECK(s.rms(t1 + 0.060, t1 + 0.090) < 0.001);
        CHECK(s.rms(t2 + 0.060, t2 + 0.200) < 0.001);
        CHECK(s.mx.stats().late_frames == 0);
    }
}

static void test_mixer_volume_and_mono()
{
    Sim s;
    Source a;
    a.mono = true;
    a.lvol = 0x4000;
    a.rvol = 0x8000;
    s.src.push_back(a);
    s.run(3.0);
    CHECK(std::fabs(s.rms(1.0, 3.0, 0) - kRms * 0.5) < kRms * 0.02);
    CHECK(std::fabs(s.rms(1.0, 3.0, 1) - kRms) < kRms * 0.02);

    /* Two channels add up; a loud mix is clipped, never wrapped. */
    Sim s2;
    Source b, c;
    b.amp = 30000; c.amp = 30000; c.channel = 1;
    s2.src.push_back(b);
    s2.src.push_back(c);
    s2.run(2.0);
    float peak = 0;
    for (float v : s2.out) peak = std::max(peak, std::fabs(v));
    CHECK(peak <= 1.0f);
    CHECK(peak > 0.99f);
}

static void test_mixer_wrap()
{
    /* The PSP's microsecond counter wraps to zero mid-stream. */
    Sim s;
    s.src.push_back(Source());
    s.time_base_us = 4294967296.0 - 3.0e6;      /* wraps after 3 s          */
    s.run(8.0);
    AudioMixer::Stats st = s.mx.stats();
    CHECK(st.resyncs == 0);
    CHECK(st.late_frames == 0);
    CHECK(s.max_step(1.0, 8.0) < kStep441 * 1.2);
}

static void test_mixer_pause_and_jump()
{
    /* Sound stops for a while (menu, loading) and comes back. */
    Sim s;
    Source a, b;
    a.stop = 2.0;
    b.start = 5.0;
    s.src.push_back(a);
    s.src.push_back(b);
    s.run(9.0);
    CHECK(s.rms(2.3, 4.9) < 0.0005);
    CHECK(std::fabs(s.rms(6.0, 9.0) - kRms) < kRms * 0.03);
    CHECK(s.max_step(6.0, 9.0) < kStep441 * 1.2);
    CHECK(s.mx.stats().late_frames == 0);

    /* The PSP clock jumps (sleep and resume): sound must come back quickly.
       Records stamped 10 minutes "later" start arriving mid-stream. */
    AudioMixer mx;
    std::vector<uint8_t> data(512 * 4, 0);
    for (int i = 0; i < 512; i++) {
        int16_t v = (int16_t)std::lround(10000.0 * std::sin(2.0 * M_PI * 441.0 * i / 44100.0));
        std::memcpy(&data[(size_t)i * 4], &v, 2);
        std::memcpy(&data[(size_t)i * 4 + 2], &v, 2);
    }
    std::vector<float> buf(441 * 2);
    ppj_audio_rec r;
    std::memset(&r, 0, sizeof(r));
    r.samples = 512; r.vol_left = r.vol_right = 0x8000; r.freq = 44100;
    uint32_t t_us = 5000000;
    double next = 0, now = 0;
    double heard_after_jump = 0;
    for (int step = 0; step < 600; step++) {         /* 6 seconds            */
        if (step == 300)
            t_us += 600u * 1000000u;                 /* the jump             */
        while (next <= now) {
            r.time_us = t_us + (uint32_t)(next * 1e6);
            r.call++;
            mx.push(r, data.data());
            next += 512.0 / 44100.0;
        }
        mx.render(buf.data(), 441, 1.0f);
        if (step >= 320) {
            for (int i = 0; i < 441; i++)
                heard_after_jump += std::fabs(buf[(size_t)i * 2]);
        }
        now += 0.01;
    }
    CHECK(heard_after_jump / (280.0 * 441.0) > kAmp * 0.5);
    CHECK(mx.stats().resyncs >= 1 && mx.stats().resyncs <= 3);
}

static void test_mixer_src_rates()
{
    /* The SRC channel at other sample rates keeps its pitch. */
    const int rates[] = { 48000, 32000, 22050, 11025, 8000 };
    for (int rate : rates) {
        Sim s;
        Source a;
        a.channel = PPJ_AUDIO_CH_SRC;
        a.freq = rate;
        a.buf = 1024;
        s.src.push_back(a);
        s.run(6.0);
        AudioMixer::Stats st = s.mx.stats();
        CHECK(st.late_frames == 0);
        CHECK(st.resyncs == 0);
        CHECK(std::fabs(s.pitch(1.0, 6.0) - 441.0) < 2.0);
        CHECK(std::fabs(s.rms(1.0, 6.0) - kRms) < kRms * 0.03);
        CHECK(s.max_step(1.0, 6.0) < kStep441 * 1.3);
    }
}

static void test_mixer_gaps()
{
    /* A game that leaves 10 ms of silence between buffers: the gaps must be
       kept (not squeezed out), or the mixer would run ahead of the PSP. */
    Sim s;
    Source a;
    a.gap = 0.010;
    s.src.push_back(a);
    s.run(30.0);
    AudioMixer::Stats st = s.mx.stats();
    double duty = (512.0 / 44100.0) / (512.0 / 44100.0 + 0.010);
    CHECK(std::fabs(s.rms(2.0, 30.0) - kRms * std::sqrt(duty)) < kRms * 0.05);
    CHECK(st.late_frames == 0);
    CHECK(st.resyncs <= 1);

    /* Small gaps (1 ms) are below the "seamless" tolerance one at a time,
       but must not accumulate into ever-growing lateness. */
    Sim t;
    Source b;
    b.gap = 0.001;
    t.src.push_back(b);
    t.run(60.0);
    st = t.mx.stats();
    CHECK(st.late_frames == 0);
    CHECK(st.resyncs <= 2);
    CHECK(t.rms(50.0, 60.0) > kRms * 0.8);
}

static void test_mixer_no_output_device()
{
    /* Nobody drains the mixer: it must not grow or misbehave. */
    Sim s;
    s.src.push_back(Source());
    s.render_enabled = false;
    s.run(60.0);
    /* ... and it recovers as soon as a device appears. */
    s.render_enabled = true;
    s.run(4.0);
    CHECK(std::fabs(s.rms(2.0, 4.0) - kRms) < kRms * 0.05);
}

static void test_mixer_fuzz()
{
    AudioMixer mx;
    std::vector<uint8_t> data(PPJ_AUDIO_MAX_SAMPLES * 4);
    std::vector<float> buf(4096 * 2);
    for (int i = 0; i < 200000; i++) {
        ppj_audio_rec r;
        r.channel = (uint8_t)(rnd() % 12);
        r.flags = (uint8_t)rnd();
        r.samples = (uint16_t)((rnd() % 8) ? rnd() % 1100 : rnd());
        r.vol_left = (uint16_t)rnd();
        r.vol_right = (uint16_t)rnd();
        r.time_us = (rnd() % 4) ? (uint32_t)i * 300u + rnd() % 5000u : (rnd() << 8) ^ rnd();
        r.freq = (uint16_t)((rnd() % 4) ? 44100 : rnd());
        r.call = (uint16_t)(rnd() % 6);
        for (size_t k = 0; k < 64; k++)
            data[rnd() % data.size()] = (uint8_t)rnd();
        mx.push(r, data.data());
        if (rnd() % 3 == 0) {
            size_t n = 1 + rnd() % 4096;
            mx.render(buf.data(), n, 1.0f);
            for (size_t k = 0; k < n * 2; k++) {
                if (!(buf[k] >= -1.0f && buf[k] <= 1.0f)) {
                    CHECK(!"output out of range");
                    return;
                }
            }
        }
        if (rnd() % 5000 == 0)
            mx.reset();
        if (rnd() % 3000 == 0)
            mx.set_target_ms((int)(rnd() % 400));
    }
}

/* ---- automatic smoothness -------------------------------------------------- */

/* `seconds` samples of a stream of `fps` frames a second at 30 asked, while the
   game shows `game` pictures a second (< 0: the plugin does not tell). Returns
   how often the level changed. */
static int smooth_feed(AutoSmooth& a, double fps, double game, int seconds, bool usb_keeps_up = true)
{
    int changes = 0;
    for (int i = 0; i < seconds; i++) {
        AutoSmooth::Sample s;
        s.seconds = 1.0;
        s.frames = (uint32_t)fps;
        s.game_known = game >= 0;
        s.game_pictures = game >= 0 ? (uint32_t)game : 0;
        s.asked_fps = 30;
        s.usb_keeps_up = usb_keeps_up;
        if (a.on_sample(s))
            changes++;
    }
    return changes;
}

static void test_smooth()
{
    /* A stream that gets its frames is left alone. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 30, 30, 60) == 0 && a.level() == 0 && !a.held_back());
        CHECK(a.game_fps() == 30);
        CHECK(smooth_feed(a, 22, 30, 60) == 0 && a.level() == 0);
    }
    /* A game that shows 20 pictures a second gives a stream of 20: not starved. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 20, 20, 60) == 0 && a.level() == 0);
        CHECK(smooth_feed(a, 15, 20, 60) == 0 && a.level() == 0);
        CHECK(smooth_feed(a, 13, 20, 4) == 1 && a.level() == 1);
    }
    /* Starved, and moving ahead costs the game nothing: one level at a time, to the top. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 30, 3) == 0 && a.level() == 0);
        CHECK(smooth_feed(a, 8, 30, 1) == 1 && a.level() == 1);
        /* while the move is judged, nothing else happens */
        CHECK(smooth_feed(a, 8, 30, 4) == 0 && a.level() == 1 && !a.held_back());
        CHECK(smooth_feed(a, 8, 30, 3) == 0 && a.level() == 1);
        CHECK(smooth_feed(a, 8, 30, 1) == 1 && a.level() == 2);
        CHECK(smooth_feed(a, 8, 30, 60) == 0 && a.level() == 2 && !a.held_back());
    }
    /* Starved, and the game falls from 30 pictures a second to 20 when the stream
       runs ahead of it: back at once, and for good. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 30, 4) == 1 && a.level() == 1);
        CHECK(smooth_feed(a, 20, 20, 3) == 0 && a.level() == 1);
        CHECK(smooth_feed(a, 20, 20, 1) == 1 && a.level() == 0 && a.held_back());
        CHECK(smooth_feed(a, 8, 30, 120) == 0 && a.level() == 0 && a.held_back());
        /* a new connection, or other options: it may be tried again */
        a.reset();
        CHECK(!a.held_back() && a.level() == 0 && a.game_fps() < 0);
        CHECK(smooth_feed(a, 8, 30, 4) == 1 && a.level() == 1);
    }
    /* The second move is the one that costs the game speed: the first is kept. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 30, 4) == 1 && a.level() == 1);
        CHECK(smooth_feed(a, 12, 30, 4) == 0 && a.level() == 1);
        CHECK(smooth_feed(a, 12, 30, 4) == 1 && a.level() == 2);
        CHECK(smooth_feed(a, 24, 24, 4) == 1 && a.level() == 1 && a.held_back());
        CHECK(smooth_feed(a, 12, 30, 60) == 0 && a.level() == 1);
    }
    /* A little slower is within what a game varies by itself. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 30, 4) == 1);
        CHECK(smooth_feed(a, 28, 28, 4) == 0 && a.level() == 1 && !a.held_back());
    }
    /* A still picture says nothing about the game's speed: the move is made and kept. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 0, 4) == 1 && a.level() == 1);
        CHECK(smooth_feed(a, 30, 0, 4) == 0 && a.level() == 1 && !a.held_back());
    }
    /* An older plugin does not tell what the game shows: nothing is risked. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, -1, 120) == 0 && a.level() == 0);
        CHECK(a.game_fps() < 0);
    }
    /* A slow USB link is not the game's doing. */
    {
        AutoSmooth a;
        CHECK(smooth_feed(a, 8, 30, 120, false) == 0 && a.level() == 0);
    }
    /* Samples that are no second at all are passed over. */
    {
        AutoSmooth a;
        AutoSmooth::Sample s;
        s.game_known = true;
        s.seconds = 0.05;
        for (int i = 0; i < 20; i++)
            CHECK(!a.on_sample(s));
        s.seconds = 30;
        for (int i = 0; i < 20; i++)
            CHECK(!a.on_sample(s));
        CHECK(a.level() == 0);
    }
}

/* ---- Raven Suite Pro: the entitlement --------------------------------------- */

static std::vector<uint8_t> unhex(const char* s)
{
    std::vector<uint8_t> out;
    auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
    for (; s[0] && s[1]; s += 2)
        out.push_back((uint8_t)(nib(s[0]) << 4 | nib(s[1])));
    return out;
}

static std::string hex_of(const uint8_t* p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

static void test_entitlement()
{
    /* A key made for these tests (the secret key of RFC 8032's first test). */
    const std::vector<uint8_t> pub = unhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    const std::string device = "62e10c51b6b992a5c34262b43a2dd77d";
    const int64_t issued = 1800000000, expires = 1802592000;
    uint8_t digest[64];

    /* Hashes. */
    sha256((const uint8_t*)"abc", 3, digest);
    CHECK(hex_of(digest, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    {
        std::string a(119, 'a');        /* the padding spills into a second block */
        sha256((const uint8_t*)a.data(), a.size(), digest);
        CHECK(hex_of(digest, 32) == "31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb");
    }
    sha256(nullptr, 0, digest);
    CHECK(hex_of(digest, 32) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha512((const uint8_t*)"abc", 3, digest);
    CHECK(hex_of(digest, 64) == "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    CHECK(device_id("11111111-2222-3333-4444-555555555555") == device);
    CHECK(device_id("11111111-2222-3333-4444-555555555555") == device_id("11111111-2222-3333-4444-555555555555"));
    CHECK(device_id("AbCdEf00-2222-3333-4444-555555555555") == device_id("abcdef00-2222-3333-4444-555555555555"));

    /* Signatures: RFC 8032's first test (an empty message), and a one-byte message. */
    {
        std::vector<uint8_t> sig = unhex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                                         "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        CHECK(ed25519_verify(sig.data(), nullptr, 0, pub.data()));
        const uint8_t one = 0x72;
        CHECK(!ed25519_verify(sig.data(), &one, 1, pub.data()));
        std::vector<uint8_t> sig2 = unhex("1b79abc415a34efe5915b4c1b53d2435e731b3c92d0ba440de29cab2999fa885"
                                          "bd0eb3c71dfd8df6fbecf8c0ef403e8902dec8e2abd00ab9b04b1df027929609");
        CHECK(ed25519_verify(sig2.data(), &one, 1, pub.data()));
        sig2[40] ^= 1;
        CHECK(!ed25519_verify(sig2.data(), &one, 1, pub.data()));
        std::vector<uint8_t> other = pub;
        other[0] ^= 1;
        CHECK(!ed25519_verify(sig.data(), nullptr, 0, other.data()));
    }

    /* base64url */
    {
        std::vector<uint8_t> b;
        CHECK(base64url_decode("", &b) && b.empty());
        CHECK(base64url_decode("Zg", &b) && b.size() == 1 && b[0] == 'f');
        CHECK(base64url_decode("Zg==", &b) && b.size() == 1);
        CHECK(base64url_decode("Zm9vYmE", &b) && std::string(b.begin(), b.end()) == "fooba");
        CHECK(base64url_decode("-_-_", &b) && b.size() == 3 && b[0] == 0xfb && b[1] == 0xff && b[2] == 0xbf);
        CHECK(!base64url_decode("Zm9v+", &b));
        CHECK(!base64url_decode("Z", &b));
    }

    const std::string valid = R"({"payload":"eyJ2IjoxLCJ0aWVyIjoicHJvIiwiZmVhdHVyZXMiOlsicHJvamVjdC51cHNjYWxpbmciLCJwcm9qZWN0LmZyYW1lLWdlbmVyYXRpb24iLCJyZWFkLmNhdGFsb2dzIl0sImRldmljZSI6IjYyZTEwYzUxYjZiOTkyYTVjMzQyNjJiNDNhMmRkNzdkIiwiaXNzdWVkIjoxODAwMDAwMDAwLCJleHBpcmVzIjoxODAyNTkyMDAwfQ","signature":"oYs8s9yCPriTRsA9auCg9OE5c5J6-P4FRnY3OoJRr51Yk10tWCl8B4DRn3RzAt8sbBIdy6PUjVr_UVeK7OQGAg"})";
    const std::string other_device = R"({"payload":"eyJ2IjoxLCJ0aWVyIjoicHJvIiwiZmVhdHVyZXMiOlsicHJvamVjdC51cHNjYWxpbmciLCJwcm9qZWN0LmZyYW1lLWdlbmVyYXRpb24iLCJyZWFkLmNhdGFsb2dzIl0sImRldmljZSI6IjAwMTEyMjMzNDQ1NTY2Nzc4ODk5YWFiYmNjZGRlZWZmIiwiaXNzdWVkIjoxODAwMDAwMDAwLCJleHBpcmVzIjoxODAyNTkyMDAwfQ","signature":"sPdFwJyEoJ0SX_Wh9QtG12YFLJ4HlRHZG6TQpQohlUiHtjS70Hv2OttvC40PmNbqCKlsjOwTkTYXJQTsAw2cCA"})";
    const std::string one_feature = R"({"payload":"eyJ2IjoxLCJ0aWVyIjoicHJvIiwiZmVhdHVyZXMiOlsicmVhZC5jYXRhbG9ncyJdLCJkZXZpY2UiOiI2MmUxMGM1MWI2Yjk5MmE1YzM0MjYyYjQzYTJkZDc3ZCIsImlzc3VlZCI6MTgwMDAwMDAwMCwiZXhwaXJlcyI6MTgwMjU5MjAwMH0","signature":"4m6Y_nbZLWqVvewezfx5FcdbA8PkdmclVopLQGl_vXXSFAJx9HHjIMrLlQWcuQicHq4g_ers5Xt2S0kp01yDBg"})";
    const std::string version2 = R"({"payload":"eyJ2IjoyLCJ0aWVyIjoicHJvIiwiZmVhdHVyZXMiOlsicHJvamVjdC51cHNjYWxpbmciLCJwcm9qZWN0LmZyYW1lLWdlbmVyYXRpb24iLCJyZWFkLmNhdGFsb2dzIl0sImRldmljZSI6IjYyZTEwYzUxYjZiOTkyYTVjMzQyNjJiNDNhMmRkNzdkIiwiaXNzdWVkIjoxODAwMDAwMDAwLCJleHBpcmVzIjoxODAyNTkyMDAwfQ","signature":"5Xl3bcHdcEF0tPN4G54o2jSdWIPFL03xZpyLE3w2RpngDG1rnG4A1Uzr3_Z0KQkL7zsiWi6aV2ZaSFQCGuS2DA"})";
    /* The payload with its keys in another order, spaces, and things this app does not know. */
    const std::string spaced = R"(
      { "signature" : "Q8Z_RupQYNpvco4p7BtuWOn_HTGQA76BecYdVUgpYXxCc58Eg4l2qmLYA350TG7VME9oTUHZqp--Mp-z5_qGBA",
        "later" : { "x" : [ 1, true, null, "y" ] },
        "payload" : "ewogICJleHBpcmVzIjogMTgwMjU5MjAwMCwgImlzc3VlZCI6IDE4MDAwMDAwMDAsCiAgImV4dHJhIjogeyJhIjogWzEsIDIsIHsiYiI6IG51bGx9XSwgImMiOiAieFwieSJ9LAogICJkZXZpY2UiOiAiNjJlMTBjNTFiNmI5OTJhNWMzNDI2MmI0M2EyZGQ3N2QiLCAiZmVhdHVyZXMiOiBbICJwcm9qZWN0LnVwc2NhbGluZyIgXSwgInRpZXIiOiAicHJvIiwgInYiOiAxIH0" }
    )";

    typedef Entitlement::Why Why;
    Entitlement e = check_entitlement(valid, device, issued + 100, pub.data());
    CHECK(e.valid() && e.why == Why::Ok);
    CHECK(e.issued == issued && e.expires == expires && e.features.size() == 3);
    CHECK(e.has("project.upscaling") && e.has("project.frame-generation") && e.has("read.catalogs"));
    CHECK(!e.has("project.other") && !e.has(""));

    /* Its last second, and the one after. */
    CHECK(check_entitlement(valid, device, expires - 1, pub.data()).valid());
    e = check_entitlement(valid, device, expires, pub.data());
    CHECK(!e.valid() && e.why == Why::Expired && !e.has("project.upscaling"));
    /* A clock a little behind is fine; a clock far behind is not believed. */
    CHECK(check_entitlement(valid, device, issued - 3600, pub.data()).valid());
    CHECK(check_entitlement(valid, device, issued - kEntitlementClockSlack - 1, pub.data()).why == Why::NotYet);

    /* Another computer's, by its own id and by ours. */
    CHECK(check_entitlement(other_device, device, issued + 100, pub.data()).why == Why::OtherDevice);
    CHECK(check_entitlement(valid, "00112233445566778899aabbccddeeff", issued + 100, pub.data()).why == Why::OtherDevice);
    CHECK(!check_entitlement(other_device, device, issued + 100, pub.data()).has("project.upscaling"));

    e = check_entitlement(one_feature, device, issued + 100, pub.data());
    CHECK(e.valid() && e.has("read.catalogs") && !e.has("project.upscaling") && !e.has("project.frame-generation"));
    CHECK(check_entitlement(version2, device, issued + 100, pub.data()).why == Why::Malformed);
    e = check_entitlement(spaced, device, issued + 100, pub.data());
    CHECK(e.valid() && e.has("project.upscaling") && e.features.size() == 1 && e.expires == expires);

    /* Another key signed nothing here. */
    {
        std::vector<uint8_t> other = pub;
        other[5] ^= 0x40;
        CHECK(check_entitlement(valid, device, issued + 100, other.data()).why == Why::BadSignature);
    }
    /* No file, an empty one, rubbish. */
    CHECK(check_entitlement("", device, issued, pub.data()).why == Why::Missing);
    CHECK(check_entitlement("  \r\n", device, issued, pub.data()).why == Why::Missing);
    const char* rubbish[] = { "{", "{}", "[]", "null", "{\"payload\":1}", "{\"payload\":\"e30\"}",
                              "{\"payload\":\"e30\",\"signature\":\"AAAA\"}", "{\"payload\":\"e30\",\"signature\":\"\"}",
                              "{\"payload\":\"!!\",\"signature\":\"AA\"}", "{\"payload\":\"e30\",\"signature\":\"AA\"",
                              "{\"payload\":\"e30\" \"signature\":\"AA\"}", "\"payload\"", "{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":"
                              "{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{}}}}}}}}}}}}" };
    for (const char* r : rubbish)
        CHECK(check_entitlement(r, device, issued, pub.data()).why == Why::Malformed);

    /* Any one changed character of the payload or the signature makes it worthless;
       any prefix of the file is refused without reading past its end. */
    for (size_t i = 0; i < valid.size(); i++) {
        std::string t = valid;
        char c = t[i];
        if (c == '"' || c == '{' || c == '}' || c == ':' || c == ',')
            continue;
        t[i] = (c == 'A') ? 'B' : 'A';
        if (t == valid)
            continue;
        Entitlement x = check_entitlement(t, device, issued + 100, pub.data());
        /* (the letters of "payload" and "signature" themselves make it malformed) */
        CHECK(!x.valid());
    }
    for (size_t n = 0; n < valid.size(); n++)
        CHECK(!check_entitlement(valid.substr(0, n), device, issued + 100, pub.data()).valid());
    /* The payload of one with the signature of another. */
    {
        size_t at = valid.find("\"signature\"");
        size_t at2 = one_feature.find("\"signature\"");
        std::string mixed = valid.substr(0, at) + one_feature.substr(at2);
        CHECK(check_entitlement(mixed, device, issued + 100, pub.data()).why == Why::BadSignature);
    }
    /* Random bytes never count and never crash. */
    for (int round = 0; round < 300; round++) {
        std::string t = valid;
        int changes = 1 + (int)(rnd() % 4);
        for (int k = 0; k < changes; k++)
            t[rnd() % t.size()] = (char)(rnd() & 0xFF);
        if (t != valid)
            CHECK(!check_entitlement(t, device, issued + 100, pub.data()).valid());
    }
}

/* ---- frame generation: which picture when ---------------------------------------- */

struct PaceRun {
    int repeats;        /* refreshes of the screen with nothing new to show     */
    int backwards;      /* pictures that went back in time                      */
    uint64_t made, skipped;
};

/*
 * A game that makes a picture every `every` refreshes of the PSP's screen,
 * seen on a screen that refreshes every `tick_us`. Each frame arrives up to
 * `jitter_us` early or late.
 */
static PaceRun pace_run(int frames, int every, double tick_us, double phase_us, int jitter_us)
{
    FramePacer p;
    PaceRun r = {};
    const uint32_t psp_start = 0xFFF00000u;      /* the PSP's clock wraps on the way */
    auto arrival = [&](int j) {
        double jitter = jitter_us > 0 ? (double)(rnd() % (2 * (uint32_t)jitter_us + 1)) - jitter_us : 0.0;
        return (double)j * every * (double)kPspVblankUs + phase_us + jitter;
    };
    double next_tick = 0, last_pos = -1e9;
    int j = 0, newest = -1;
    double arrive = arrival(0);

    while (j < frames) {
        if (arrive <= next_tick) {
            p.on_frame(psp_start + (uint32_t)((uint64_t)j * every * kPspVblankUs), true);
            newest = j++;
            arrive = arrival(j);
            continue;
        }
        if (p.tick()) {
            /* Where in the game's time the picture is: frames count 1 apart. */
            double pos = newest - 1 + p.t();
            if (pos <= last_pos + 1e-6)
                r.backwards++;
            last_pos = pos;
        } else if (newest >= 2) {
            r.repeats++;
        }
        next_tick += tick_us;
    }
    r.made = p.made();
    r.skipped = p.skipped();
    return r;
}

static void test_pacing()
{
    const uint32_t V = (uint32_t)kPspVblankUs;

    /* The order of pictures, step by step. */
    {
        FramePacer p;
        CHECK(!p.tick() && p.t() == 1.0f);
        p.on_frame(1000, true);                         /* the first frame: itself */
        CHECK(p.steps() == 1 && p.waiting());
        CHECK(p.tick() && p.t() == 1.0f && !p.tick());
        p.on_frame(1000 + 2 * V, true);                 /* 30 fps: one picture in between */
        CHECK(p.steps() == 2 && p.t() == 0.0f);         /* until the screen asks: the frame before */
        CHECK(p.tick() && p.t() == 0.5f);
        CHECK(p.tick() && p.t() == 1.0f);
        CHECK(!p.tick() && p.t() == 1.0f && p.made() == 1);
        p.on_frame(1000 + 4 * V, false);                /* a cut: nothing in between */
        CHECK(p.steps() == 1 && p.tick() && p.t() == 1.0f && !p.tick());
        p.on_frame(1000 + 7 * V, true);                 /* 20 fps: two in between */
        CHECK(p.steps() == 3);
        CHECK(p.tick() && std::fabs(p.t() - 1.0f / 3) < 1e-6);
        CHECK(p.tick() && std::fabs(p.t() - 2.0f / 3) < 1e-6);
        /* The next frame comes before this one was shown itself: it is shown
           first, as the frame before the new one. */
        p.on_frame(1000 + 9 * V, true);
        CHECK(p.skipped() == 0);
        CHECK(p.tick() && p.t() == 0.0f);
        CHECK(p.tick() && p.t() == 0.5f);
        /* And one that overtakes a picture in between: that one is left out. */
        p.on_frame(1000 + 11 * V, true);
        CHECK(p.tick() && p.t() == 0.0f && p.tick() && p.t() == 0.5f && p.tick() && p.t() == 1.0f);
        p.on_frame(1000 + 13 * V, true);
        p.on_frame(1000 + 15 * V, true);
        CHECK(p.skipped() == 1);
        CHECK(p.tick() && p.t() == 0.0f && p.tick() && p.t() == 0.5f && p.tick() && p.t() == 1.0f && !p.tick());
        /* 60 fps, 15 fps, and a pause in the game. */
        p.on_frame(1000 + 16 * V, true);
        CHECK(p.steps() == 1);
        p.on_frame(1000 + 20 * V, true);
        CHECK(p.steps() == 4);
        p.on_frame(1000 + 25 * V, true);
        CHECK(p.steps() == 1);
        p.on_frame(1000 + 25 * V + 2 * V + 3000, true); /* the PSP's clock is not exact */
        CHECK(p.steps() == 2);
        p.reset();
        CHECK(!p.tick() && p.made() == 0 && p.skipped() == 0);
        p.on_frame(5, true);
        CHECK(p.steps() == 1 && p.t() == 1.0f);
    }
    /* A 30 fps game on a screen exactly as fast as the PSP's, with frames
       that arrive right at the refresh, a few milliseconds early or late:
       the worst case for showing each picture once. One refresh may be
       missed while it settles; after that every refresh has its picture. */
    {
        PaceRun r = pace_run(2000, 2, (double)kPspVblankUs, 0, 4000);
        CHECK(r.repeats <= 1 && r.skipped == 0 && r.backwards == 0);
        CHECK(r.made >= 1990 && r.made <= 2000);
        r = pace_run(2000, 2, (double)kPspVblankUs, 8000, 4000);
        CHECK(r.repeats == 0 && r.skipped == 0 && r.backwards == 0);
        r = pace_run(2000, 3, (double)kPspVblankUs, 0, 5000);      /* 20 fps */
        CHECK(r.repeats <= 1 && r.skipped == 0 && r.backwards == 0);
        CHECK(r.made >= 3980 && r.made <= 4000);
        r = pace_run(2000, 1, (double)kPspVblankUs, 0, 3000);      /* 60 fps: nothing made, nothing lost */
        CHECK(r.repeats <= 1 && r.skipped == 0 && r.backwards == 0 && r.made == 0);
    }
    /* A 60.00 Hz screen is a little faster than the PSP (59.94): in 67
       seconds it refreshes 4 times more than there are pictures. Those four
       repeats are all there is. */
    {
        PaceRun r = pace_run(2000, 2, 1000000.0 / 60.0, 0, 4000);
        CHECK(r.repeats >= 3 && r.repeats <= 6 && r.skipped == 0 && r.backwards == 0);
    }
    /* A slower screen (59.8 Hz) cannot show every picture: 9 or 10 are left
       out in 67 seconds, none shown twice. */
    {
        PaceRun r = pace_run(2000, 2, 1000000.0 / 59.8, 0, 4000);
        CHECK(r.repeats <= 1 && r.skipped >= 7 && r.skipped <= 12 && r.backwards == 0);
    }

    /* Telling a cut from motion. */
    {
        const int W = 480, H = 272;
        auto tiles = [&](std::vector<uint32_t>* out, int ox, int oy, int dim) {
            out->resize((size_t)W * H);
            for (int y = 0; y < H; y++) {
                for (int x = 0; x < W; x++) {
                    int wx = x + ox, wy = y + oy, tx = wx >> 4, ty = wy >> 4;
                    uint32_t h = (uint32_t)(tx * 7919 + ty * 104729) * 2654435761u;
                    uint32_t r = 40 + ((h >> 8) & 127), g = 40 + ((h >> 16) & 127), b = 40 + ((h >> 24) & 127);
                    if ((wx & 15) == 0 || (wy & 15) == 0)
                        r = g = b = 16;                         /* the tiles' edges */
                    r = r * (uint32_t)dim / 16, g = g * (uint32_t)dim / 16, b = b * (uint32_t)dim / 16;
                    (*out)[(size_t)y * W + x] = 0xFF000000u | r << 16 | g << 8 | b;
                }
            }
        };
        std::vector<uint32_t> a, b, c;
        tiles(&a, 0, 0, 16);
        FrameLook la = frame_look(a.data(), W, H);
        CHECK(la.pixels == (uint32_t)(W * H));
        CHECK(frames_apart(la, la) == 0 && frames_follow(la, la));
        /* Scrolled by half a tile, by a tile and a bit, and slanted. */
        tiles(&b, 8, 0, 16);
        CHECK(frames_apart(la, frame_look(b.data(), W, H)) < 30);
        tiles(&b, 21, 9, 16);
        CHECK(frames_follow(la, frame_look(b.data(), W, H)));
        /* A fade: a step of it follows, the whole of it does not. */
        tiles(&b, 0, 0, 15);
        CHECK(frames_follow(la, frame_look(b.data(), W, H)));
        tiles(&b, 0, 0, 4);
        CHECK(!frames_follow(la, frame_look(b.data(), W, H)));
        /* Another picture altogether. */
        c.assign((size_t)W * H, 0xFF102060u);
        CHECK(!frames_follow(la, frame_look(c.data(), W, H)));
        /* Another size, and nothing. */
        CHECK(!frames_follow(la, frame_look(a.data(), W, H / 2)));
        FrameLook none = frame_look(a.data(), 0, 0);
        CHECK(none.pixels == 0 && !frames_follow(none, none));
    }
}

int main()
{
    test_pacing();
    test_entitlement();
    test_parser();
    test_smooth();
    test_pixels();
    test_assembler();
    test_png();
    test_plugins_txt();
    test_mixer_steady();
    test_mixer_drift();
    test_mixer_jitter();
    test_mixer_sfx_timing();
    test_mixer_volume_and_mono();
    test_mixer_wrap();
    test_mixer_pause_and_jump();
    test_mixer_src_rates();
    test_mixer_gaps();
    test_mixer_no_output_device();
    test_mixer_fuzz();

    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all PC core tests passed\n");
    return 0;
}
