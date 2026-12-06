/*
 * Plays the mixer's output on the default Windows sound device (WASAPI,
 * shared mode). Follows the default device when the user changes it and
 * recovers when a device disappears.
 */
#pragma once

#include <atomic>
#include <thread>

#include "core/mixer.h"

namespace ppj {

class AudioOut {
public:
    explicit AudioOut(AudioMixer* mixer) : mixer_(mixer) {}
    ~AudioOut() { stop(); }

    void start();
    void stop();

    void set_volume(float v) { volume_.store(v); }      /* 0..1 */
    void set_muted(bool m) { muted_.store(m); }
    bool device_ok() const { return device_ok_.load(); }

private:
    void thread_main();

    AudioMixer* mixer_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<bool> muted_{false};
    std::atomic<bool> device_ok_{false};
    void* wake_ = nullptr;      /* event that interrupts waits on shutdown */
};

}  // namespace ppj
