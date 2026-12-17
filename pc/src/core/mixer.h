/*
 * Rebuilds the PSP's sound from the buffers games hand to its audio driver.
 *
 * The PSP mixes up to nine channels in its audio driver; the plugin forwards
 * each buffer with the time the driver accepted it. This class does the
 * mixing on the PC:
 *
 *   - every buffer is added into one shared "timeline" at 44100 Hz, at the
 *     position its timestamp says; buffers that follow each other without a
 *     gap on the PSP are joined seamlessly here too;
 *   - the output side reads the timeline a little behind the newest data and
 *     speeds up or slows down by a fraction of a percent to follow the PSP's
 *     clock, so the delay stays constant without clicks.
 *
 * No Windows dependencies: this file is also built for the unit tests.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "pspprojector_proto.h"

namespace ppj {

class AudioMixer {
public:
    static constexpr int kRate = 44100;     /* timeline and output rate, Hz */

    AudioMixer();

    /* Forget everything (new stream). */
    void reset();

    /* How far behind the newest sound the output plays; trades delay for
       resistance to hiccups. 10..300 ms. */
    void set_target_ms(int ms);

    /* One audio record from the PSP; `samples` holds rec.samples frames of
       signed 16-bit audio (mono or stereo). Any thread. */
    void push(const ppj_audio_rec& rec, const uint8_t* samples);

    /* Produce `frames` interleaved stereo frames at kRate. Any thread. */
    void render(float* out, size_t frames, float volume);

    struct Stats {
        uint64_t records = 0;       /* records accepted                     */
        uint64_t late_frames = 0;   /* frames that arrived after their slot */
        uint64_t resyncs = 0;       /* times the delay had to jump          */
        double slack_ms = 0;        /* smallest arrival margin, last window */
        double ratio = 1.0;         /* current speed correction             */
        float peak = 0;             /* loudest output sample, last window   */
    };
    Stats stats();

private:
    struct Chan {
        bool active = false;
        int64_t next_pos = 0;       /* where a seamless follow-up goes      */
        int64_t call_pos = 0;       /* where the current buffer started     */
        uint16_t last_call = 0;
        unsigned freq = kRate;
        /* Resampler state for channels that are not at kRate. */
        double t = 0;
        float hist[3][2] = {};
    };

    void add(int64_t pos, float l, float r);
    void clear_ring();
    void restart_at(int64_t* pos);
    void shift_writes(double frames);
    void skip_reader(double frames);
    void control();

    std::mutex m_;
    std::vector<float> ring_;
    int64_t base_ = 0;      /* oldest timeline position still in the ring   */
    double rp_ = 0;         /* next position the output reads               */
    double ratio_ = 1.0;    /* timeline frames per output frame             */
    bool running_ = false;

    bool have_time_ = false;
    uint32_t last_t32_ = 0;
    int64_t t64_ = 0;       /* PSP time of the current record, microseconds */
    double off_ = 0;        /* position = t64_ * rate + off_                */

    Chan ch_[PPJ_AUDIO_CHANNELS];

    double target_ = 0;     /* wanted arrival margin, frames                */
    double win_min_ = 0;
    bool win_has_ = false;
    int64_t win_frames_ = 0;
    float win_peak_ = 0;

    Stats st_;
};

}  // namespace ppj
