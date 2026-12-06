/*
 * The connection to the PSP: finds the device, asks the plugin to stream,
 * and turns what arrives into frames (for the window) and sound (for the
 * mixer). Runs on its own thread; the window only reads snapshots.
 */
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/mixer.h"
#include "core/parser.h"
#include "core/pixels.h"
#include "usb_link.h"

namespace ppj {

enum class LinkState {
    NoDevice,           /* nothing plugged in, or no game running           */
    StorageMode,        /* PSP is in "USB Connection" mode                  */
    NoDriver,           /* PSP seen, but Windows has no usable driver       */
    Opening,            /* PSP seen, opening it                             */
    WaitingPlugin,      /* connected, plugin has not answered yet           */
    BadVersion,         /* plugin speaks another protocol version           */
    Streaming
};

/* What the user can choose about the stream itself. */
struct StreamOptions {
    int fps_div = 2;            /* 1 = 60 fps, 2 = 30, 3 = 20, 4 = 15       */
    bool full_color = false;    /* send 32-bit frames unconverted           */
    int priority = 0;           /* 0 auto, 1 game first, 2 balanced,
                                   3 stream first                           */
    bool use_game_memory = false;
    bool cached_read = false;   /* test switch ("--cached-read"), not saved */
};

struct Status {
    LinkState state = LinkState::NoDevice;
    std::wstring driver;        /* Windows driver bound to the PSP          */
    std::string backend;        /* API used to talk to it                   */
    bool have_info = false;
    ppj_info info = {};
    bool have_stats = false;
    ppj_stats stats = {};
    double fps = 0;             /* frames shown per second                  */
    double mbps = 0;            /* megabytes received per second            */
    int frame_w = 0, frame_h = 0;
    int capture_priority = 0;   /* PSP thread priority in use               */
    uint64_t lost_packets = 0;
    uint64_t bad_bytes = 0;
    uint64_t broken_frames = 0;
    DWORD state_since = 0;      /* GetTickCount() when `state` was entered  */
};

class Session : private PacketSink {
public:
    /* `frame_msg` is posted to `notify` when a new frame is ready,
       `status_msg` when the status changed. */
    Session(HWND notify, UINT frame_msg, UINT status_msg, AudioMixer* mixer);
    ~Session() override;

    void start();
    void stop();

    void set_options(const StreamOptions& o);
    Status status();

    /* Copy the newest frame if it is newer than *serial. */
    bool get_frame(std::vector<uint32_t>* pixels, int* w, int* h, uint64_t* serial);

private:
    void thread_main();
    void set_state(LinkState s);
    bool send_command(int cmd);
    void drop_link();
    int current_priority() const;

    void on_info(const ppj_info& info) override;
    void on_video(const ppj_video_hdr& hdr, const uint8_t* pixels) override;
    void on_audio(const ppj_audio_rec& rec, const uint8_t* samples) override;
    void on_stats(const ppj_stats& stats) override;
    void on_bye(uint32_t reason) override;

    HWND notify_;
    UINT frame_msg_, status_msg_;
    AudioMixer* mixer_;

    std::thread thread_;
    std::atomic<bool> quit_{false};
    HANDLE wake_ = nullptr;

    /* Shared with the window thread. */
    std::mutex m_;
    Status st_;
    StreamOptions opts_;
    unsigned opts_gen_ = 0;
    std::vector<uint32_t> frame_;
    int frame_w_ = 0, frame_h_ = 0;
    uint64_t frame_serial_ = 0;
    std::atomic<bool> frame_posted_{false};

    /* Session thread only. */
    std::unique_ptr<UsbLink> link_;
    StreamParser parser_;
    FrameAssembler assembler_;
    StreamOptions cur_;
    unsigned sent_gen_ = 0;
    bool streaming_ = false;
    bool restart_ = false;
    int failed_sends_ = 0;      /* commands in a row that did not go out */
    bool got_bye_ = false;
    int auto_level_ = 0;
    int starved_ = 0;
    bool have_prev_stats_ = false;
    ppj_stats prev_stats_ = {};
    DWORD last_packet_ = 0;
    DWORD next_command_ = 0;
    DWORD rate_since_ = 0;
    unsigned rate_frames_ = 0;
    uint64_t rate_bytes_ = 0;
};

}  // namespace ppj
