/*
 * A message to the window every 1/59.94 s (the PSP's own rhythm), for frame
 * generation (core/pacing.h): each one shows the next picture.
 *
 * Each message comes right after a refresh of the screen the window is on,
 * the one nearest to when it is due, so every picture stays on the screen
 * for whole refreshes: one each on a 60 Hz screen, four on a 240 Hz one.
 * Where the refreshes cannot be waited for, the clock alone is used.
 */
#pragma once

#include <windows.h>

#include <atomic>
#include <thread>

namespace ppj {

class Ticker {
public:
    ~Ticker() { stop(); }

    void start(HWND notify, UINT message);
    void stop();
    bool running() const { return thread_.joinable(); }

    /* The window got the message: the next one may be sent. */
    void taken() { posted_ = false; }

    /* True while the messages follow the screen's refreshes. */
    bool with_screen() const { return with_screen_; }

private:
    void run();

    HWND notify_ = nullptr;
    UINT message_ = 0;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> posted_{false};
    std::atomic<bool> with_screen_{false};
};

}  // namespace ppj
