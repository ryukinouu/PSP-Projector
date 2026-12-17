#include "mixer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ppj {

namespace {

constexpr double kRateD = AudioMixer::kRate;
constexpr double kPosPerUs = kRateD / 1e6;

constexpr int64_t kRing = 1 << 16;              /* frames, about 1.5 s      */
constexpr int64_t kMask = kRing - 1;

/* A buffer whose timestamp is this close to the end of the previous one
   followed it without a gap on the PSP. */
constexpr double kContigTol = 0.003 * kRateD;
/* How quickly the timestamp-to-position mapping follows the PSP's audio
   clock drifting against its system clock. Fast enough to track clocks
   that disagree by a tenth of a percent, slow enough that real gaps
   between buffers are never absorbed. */
constexpr double kOffTau = 1.0 * kRateD;

constexpr double kMaxAdjust = 0.005;            /* +-0.5 % speed            */
constexpr double kAdjustTau = 3.0 * kRateD;     /* settle time of the delay */
constexpr int64_t kWindow = AudioMixer::kRate / 2;
constexpr double kTooEarly = 0.100 * kRateD;    /* far more delay than asked*/
constexpr double kFarAhead = 0.600 * kRateD;    /* timeline lost touch      */
constexpr double kFarBehind = 0.500 * kRateD;

inline float hermite(float xm1, float x0, float x1, float x2, float t)
{
    float c1 = 0.5f * (x1 - xm1);
    float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

inline int16_t s16(const uint8_t* p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

}  // namespace

AudioMixer::AudioMixer() : ring_((size_t)kRing * 2, 0.0f)
{
    set_target_ms(40);
    reset();
}

void AudioMixer::set_target_ms(int ms)
{
    std::lock_guard<std::mutex> lock(m_);
    ms = std::max(10, std::min(300, ms));
    target_ = ms * kRateD / 1000.0;
}

void AudioMixer::clear_ring()
{
    std::fill(ring_.begin(), ring_.end(), 0.0f);
}

void AudioMixer::reset()
{
    std::lock_guard<std::mutex> lock(m_);
    clear_ring();
    rp_ = 4.0;
    base_ = 3;
    ratio_ = 1.0;
    running_ = false;
    have_time_ = false;
    t64_ = 0;
    off_ = 0;
    for (Chan& c : ch_)
        c = Chan();
    win_has_ = false;
    win_frames_ = 0;
    win_peak_ = 0;
    st_ = Stats();
}

inline void AudioMixer::add(int64_t pos, float l, float r)
{
    if (pos < base_ + 1) {
        st_.late_frames++;          /* its moment has already been played   */
        return;
    }
    if (pos >= base_ + kRing)
        return;                     /* absurdly far ahead; restart_at() guards */
    float* s = &ring_[(size_t)(pos & kMask) * 2];
    s[0] += l;
    s[1] += r;
}

/* Begin a fresh timeline with the record at `*pos` due in `target_` frames. */
void AudioMixer::restart_at(int64_t* pos)
{
    double want = rp_ + target_;
    double d = want - (double)*pos;

    clear_ring();
    off_ += d;
    for (Chan& c : ch_)
        c.active = false;
    *pos = (int64_t)std::llround(want);
    ratio_ = 1.0;
    win_has_ = false;
}

/* Move everything not yet written later (frames > 0) on the timeline. */
void AudioMixer::shift_writes(double frames)
{
    int64_t n = (int64_t)std::llround(frames);
    off_ += (double)n;
    for (Chan& c : ch_) {
        c.next_pos += n;
        c.call_pos += n;
    }
}

/* Jump the output forward, discarding `frames` of queued sound. */
void AudioMixer::skip_reader(double frames)
{
    if (frames <= 0)
        return;
    if (frames >= (double)kRing) {
        clear_ring();
        rp_ += frames;
        base_ = (int64_t)std::floor(rp_) - 1;
        return;
    }
    rp_ += frames;
    int64_t nb = (int64_t)std::floor(rp_) - 1;
    while (base_ < nb) {
        float* s = &ring_[(size_t)(base_ & kMask) * 2];
        s[0] = s[1] = 0.0f;
        base_++;
    }
}

void AudioMixer::push(const ppj_audio_rec& rec, const uint8_t* data)
{
    if (rec.channel >= PPJ_AUDIO_CHANNELS || rec.samples == 0 ||
        rec.samples > PPJ_AUDIO_MAX_SAMPLES || data == nullptr)
        return;

    std::lock_guard<std::mutex> lock(m_);

    const bool mono = (rec.flags & PPJ_AF_MONO) != 0;
    const bool cont = (rec.flags & PPJ_AF_CONT) != 0;
    const unsigned n = rec.samples;
    unsigned freq = rec.freq;
    if (freq < 4000 || freq > 48000)
        freq = kRate;

    /* The PSP clock is a 32-bit microsecond counter that wraps every 71
       minutes; accumulate differences instead. */
    if (have_time_)
        t64_ += (int32_t)(rec.time_us - last_t32_);
    have_time_ = true;
    last_t32_ = rec.time_us;

    Chan& c = ch_[rec.channel];

    if (!running_) {
        /* First sound of the stream: it is due `target_` frames from now. */
        off_ = (rp_ + target_) - (double)t64_ * kPosPerUs;
        running_ = true;
        ratio_ = 1.0;
        win_has_ = false;
        win_frames_ = 0;
    }

    const double pos_t = (double)t64_ * kPosPerUs + off_;
    int64_t pos;
    bool joined = false;

    if (c.active && freq == c.freq) {
        if (cont && rec.call == c.last_call) {
            pos = c.next_pos;       /* next piece of the same buffer        */
            joined = true;
        } else {
            double err = (double)c.next_pos - pos_t;
            if (!cont && std::fabs(err) <= kContigTol) {
                pos = c.next_pos;   /* followed the previous buffer directly */
                joined = true;
                double since = (double)(pos - c.call_pos);
                off_ += err * std::max(0.0, std::min(1.0, since / kOffTau));
            } else {
                pos = (int64_t)std::llround(pos_t);
            }
        }
    } else {
        pos = (int64_t)std::llround(pos_t);
    }

    if (!joined) {
        c.t = 0;
        std::memset(c.hist, 0, sizeof(c.hist));
    }

    /* If the timeline and real time have come apart (the PSP slept, the
       stream stalled), start again from this record. */
    double slack = (double)pos - rp_;
    if (slack > kFarAhead || slack < -kFarBehind) {
        restart_at(&pos);
        c.t = 0;
        std::memset(c.hist, 0, sizeof(c.hist));
        st_.resyncs++;
        slack = (double)pos - rp_;
    }
    if (!cont) {
        if (!win_has_ || slack < win_min_)
            win_min_ = slack;
        win_has_ = true;
    }

    const float gl = (float)rec.vol_left / (32768.0f * 32768.0f);
    const float gr = (float)rec.vol_right / (32768.0f * 32768.0f);

    if (freq == (unsigned)kRate) {
        for (unsigned i = 0; i < n; i++) {
            float l, r;
            if (mono) {
                l = r = (float)s16(data + i * 2);
            } else {
                l = (float)s16(data + i * 4);
                r = (float)s16(data + i * 4 + 2);
            }
            add(pos + i, l * gl, r * gr);
        }
        c.next_pos = pos + n;
    } else {
        /* Bring this channel to the timeline rate. The output lags the
           input by two frames so that every sample it needs has arrived. */
        const double step = (double)freq / kRateD;
        auto frame = [&](int i, float* l, float* r) {
            if (i < 0) {
                *l = c.hist[3 + i][0];
                *r = c.hist[3 + i][1];
            } else if (mono) {
                *l = *r = (float)s16(data + (size_t)i * 2);
            } else {
                *l = (float)s16(data + (size_t)i * 4);
                *r = (float)s16(data + (size_t)i * 4 + 2);
            }
        };
        int64_t produced = 0;
        while (c.t < (double)n) {
            int i = (int)c.t;
            float f = (float)(c.t - (double)i);
            float l[4], r[4];
            for (int k = 0; k < 4; k++)
                frame(i - 3 + k, &l[k], &r[k]);
            add(pos + produced,
                hermite(l[0], l[1], l[2], l[3], f) * gl,
                hermite(r[0], r[1], r[2], r[3], f) * gr);
            produced++;
            c.t += step;
        }
        c.t -= (double)n;
        float h[3][2];
        for (int k = 0; k < 3; k++)
            frame((int)n - 3 + k, &h[k][0], &h[k][1]);
        std::memcpy(c.hist, h, sizeof(h));
        c.next_pos = pos + produced;
    }

    if (!cont)
        c.call_pos = pos;
    c.active = true;
    c.last_call = rec.call;
    c.freq = freq;
    st_.records++;
}

/* Once per window: steer the delay towards the target. */
void AudioMixer::control()
{
    win_frames_ = 0;
    st_.peak = win_peak_;
    win_peak_ = 0;
    st_.ratio = ratio_;

    if (!win_has_) {
        ratio_ = 1.0;               /* silence: nothing to measure          */
        return;
    }
    win_has_ = false;
    st_.slack_ms = win_min_ * 1000.0 / kRateD;

    double e = win_min_ - target_;  /* > 0: more delay than wanted          */
    if (win_min_ < 0) {
        /* Sound is arriving after its slot. Make room at once. */
        shift_writes(-e);
        ratio_ = 1.0;
        st_.resyncs++;
    } else if (e > kTooEarly) {
        skip_reader(e);
        ratio_ = 1.0;
        st_.resyncs++;
    } else {
        ratio_ = 1.0 + std::max(-kMaxAdjust, std::min(kMaxAdjust, e / kAdjustTau));
    }
    st_.ratio = ratio_;
}

void AudioMixer::render(float* out, size_t frames, float volume)
{
    std::lock_guard<std::mutex> lock(m_);

    if (!running_) {
        std::memset(out, 0, frames * 2 * sizeof(float));
        return;
    }

    for (size_t i = 0; i < frames; i++) {
        int64_t p = (int64_t)std::floor(rp_);
        float f = (float)(rp_ - (double)p);
        const float* a = &ring_[(size_t)((p - 1) & kMask) * 2];
        const float* b = &ring_[(size_t)(p & kMask) * 2];
        const float* c = &ring_[(size_t)((p + 1) & kMask) * 2];
        const float* d = &ring_[(size_t)((p + 2) & kMask) * 2];
        float l = hermite(a[0], b[0], c[0], d[0], f) * volume;
        float r = hermite(a[1], b[1], c[1], d[1], f) * volume;

        float m = std::max(std::fabs(l), std::fabs(r));
        if (m > win_peak_)
            win_peak_ = m;
        out[i * 2] = std::max(-1.0f, std::min(1.0f, l));
        out[i * 2 + 1] = std::max(-1.0f, std::min(1.0f, r));

        rp_ += ratio_;
        int64_t nb = (int64_t)std::floor(rp_) - 1;
        while (base_ < nb) {
            float* s = &ring_[(size_t)(base_ & kMask) * 2];
            s[0] = s[1] = 0.0f;
            base_++;
        }
    }

    win_frames_ += (int64_t)frames;
    if (win_frames_ >= kWindow)
        control();
}

AudioMixer::Stats AudioMixer::stats()
{
    std::lock_guard<std::mutex> lock(m_);
    return st_;
}

}  // namespace ppj
