#include "session.h"

#include <cstring>
#include <ctime>

#include "log.h"
#include "hub.h"

namespace ppj {

namespace {

const DWORD kProbeMs = 700;         /* how often to look for the PSP        */
const DWORD kCommandMs = 1000;      /* how often to repeat START            */
const DWORD kSilenceMs = 2000;      /* stream counts as dead after this     */
const int kReadMs = 50;
const int kWriteMs = 300;
const int kMaxFailedSends = 3;      /* then the link is opened afresh       */

/* PSP thread priorities for the capture thread (smaller runs first). */
const int kPrioGameFirst = 40;
const int kPrioBalanced = 30;
const int kPrioStreamFirst = 18;
const int kAutoLevels[] = { kPrioGameFirst, kPrioBalanced, kPrioStreamFirst };
const DWORD kCompareMs = 15000;     /* --compare-reads: each way this long  */

const char* state_name(LinkState s)
{
    switch (s) {
    case LinkState::NoDevice: return "no device";
    case LinkState::StorageMode: return "PSP in USB storage mode";
    case LinkState::NoDriver: return "stream device present, no driver";
    case LinkState::Opening: return "stream device present, cannot open";
    case LinkState::WaitingPlugin: return "open, waiting for plugin";
    case LinkState::BadVersion: return "plugin version mismatch";
    case LinkState::Streaming: return "streaming";
    }
    return "?";
}

/* Raven Suite's folder as core/presence.h takes it: in UTF-8. */
std::string hub_dir_utf8()
{
    const std::wstring dir = hub_dir();
    std::string out;
    const int n = WideCharToMultiByte(CP_UTF8, 0, dir.data(), (int)dir.size(), nullptr, 0, nullptr, nullptr);
    if (n > 0) {
        out.resize((size_t)n);
        WideCharToMultiByte(CP_UTF8, 0, dir.data(), (int)dir.size(), &out[0], n, nullptr, nullptr);
    }
    return out;
}

}  // namespace

Session::Session(HWND notify, UINT frame_msg, UINT status_msg, AudioMixer* mixer)
    : notify_(notify), frame_msg_(frame_msg), status_msg_(status_msg), mixer_(mixer),
      presence_(hub_dir_utf8())
{
    st_.state_since = GetTickCount();
}

Session::~Session()
{
    stop();
}

void Session::start()
{
    if (thread_.joinable())
        return;
    quit_ = false;
    wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread(&Session::thread_main, this);
}

void Session::stop()
{
    if (!thread_.joinable())
        return;
    quit_ = true;
    if (wake_ != nullptr)
        SetEvent(wake_);
    thread_.join();
    if (wake_ != nullptr) {
        CloseHandle(wake_);
        wake_ = nullptr;
    }
}

void Session::set_options(const StreamOptions& o)
{
    std::lock_guard<std::mutex> lock(m_);
    opts_ = o;
    opts_gen_++;
}

Status Session::status()
{
    std::lock_guard<std::mutex> lock(m_);
    return st_;
}

bool Session::get_frame(std::vector<uint32_t>* pixels, int* w, int* h, uint64_t* serial, uint32_t* psp_us)
{
    std::lock_guard<std::mutex> lock(m_);
    frame_posted_ = false;
    if (frame_serial_ == *serial || frame_.empty())
        return false;
    *pixels = frame_;
    *w = frame_w_;
    *h = frame_h_;
    *serial = frame_serial_;
    if (psp_us != nullptr)
        *psp_us = frame_psp_us_;
    return true;
}

void Session::set_state(LinkState s)
{
    bool changed;
    {
        std::lock_guard<std::mutex> lock(m_);
        changed = st_.state != s;
        if (changed) {
            st_.state = s;
            st_.state_since = GetTickCount();
            if (s != LinkState::Streaming) {
                st_.fps = 0;
                st_.mbps = 0;
                st_.have_stats = false;
            }
            if (s == LinkState::NoDevice || s == LinkState::StorageMode || s == LinkState::NoDriver)
                st_.have_info = false;
        }
    }
    if (changed) {
        log("state: %s", state_name(s));
        PostMessageW(notify_, status_msg_, 0, 0);
    }
}

int Session::current_priority() const
{
    switch (cur_.priority) {
    case 1: return kPrioGameFirst;
    case 2: return kPrioBalanced;
    case 3: return kPrioStreamFirst;
    default: return kAutoLevels[smooth_.level()];
    }
}

bool Session::send_command(int cmd)
{
    if (!link_)
        return false;
    ppj_cmd c;
    std::memset(&c, 0, sizeof(c));
    c.magic = PPJ_CMD_MAGIC;
    c.cmd = (uint8_t)cmd;
    c.version = PPJ_PROTO_VERSION;
    if (cmd == PPJ_CMD_START) {
        c.flags = PPJ_START_VIDEO | PPJ_START_AUDIO;
        if (cur_.full_color)
            c.flags |= PPJ_START_NATIVE32;
        if (cur_.use_game_memory)
            c.flags |= PPJ_START_USERMEM;
        if (cur_.cached_read)
            c.flags |= PPJ_START_CACHEDFB;
        int div = cur_.fps_div < 1 ? 1 : (cur_.fps_div > 6 ? 6 : cur_.fps_div);
        c.arg0 = PPJ_START_ARG0(div, current_priority());
    }
    /* One failed write is not fatal: the plugin may simply not be listening
       yet. The command is repeated until an answer arrives; the caller opens
       the link afresh when several in a row fail. */
    bool sent = link_->write(&c, sizeof(c), kWriteMs);
    log("command %d flags=%02x arg0=%08x -> %s", cmd, (unsigned)c.flags, (unsigned)c.arg0,
        sent ? "sent" : "NOT sent");
    failed_sends_ = sent ? 0 : failed_sends_ + 1;
    return sent;
}

void Session::drop_link()
{
    link_.reset();
    streaming_ = false;
    mixer_->reset();
    assembler_.reset();
    forget_game();
}

/* ---- the running game, for Raven Suite (core/presence.h) ------------------- */

void Session::tell_game(const ppj_info& info)
{
    /* The made-up PSP of --demo runs no game. */
    if (usb_demo())
        return;
    if (!presence_.report(info.game_prefix, info.game_number, (int64_t)std::time(nullptr)))
        log("presence: the note of the game for Raven Suite could not be written");
}

void Session::forget_game()
{
    if (!presence_.clear())
        log("presence: the note of the game for Raven Suite could not be removed");
}

/* ---- packets (session thread) ---------------------------------------------- */

void Session::on_info(const ppj_info& info)
{
    char game[PPJ_GAME_ID_SIZE];
    ppj_game_id(info.game_prefix, info.game_number, game);
    log("INFO proto=%u plugin=%08x devkit=%08x model=%u usb_speed=%u video=%u(part %u) audio=%u(part %u) "
        "flags=%02x fps_div=%u free: kernel=%uK user=%uK ext=%uK game=%s",
        (unsigned)info.proto_version, (unsigned)info.plugin_version, (unsigned)info.devkit,
        (unsigned)info.model, (unsigned)info.usb_speed, (unsigned)info.video_state,
        (unsigned)info.video_partition, (unsigned)info.audio_state, (unsigned)info.audio_partition,
        (unsigned)info.stream_flags, (unsigned)info.fps_div, (unsigned)(info.free_kernel / 1024),
        (unsigned)(info.free_user / 1024), (unsigned)(info.free_ext / 1024), game[0] != 0 ? game : "-");
    {
        std::lock_guard<std::mutex> lock(m_);
        st_.info = info;
        st_.have_info = true;
        st_.capture_priority = current_priority();
        st_.cached_read = (info.stream_flags & PPJ_START_CACHEDFB) != 0;
    }
    /* The plugin's counters start again with each START. */
    have_prev_stats_ = false;
    have_prev_more_ = false;
    if (info.proto_version != PPJ_PROTO_VERSION) {
        streaming_ = false;
        forget_game();          /* another protocol may say it otherwise    */
        set_state(LinkState::BadVersion);
        return;
    }
    tell_game(info);
    {
        /* A matching plugin answered after a mismatching one (new game). */
        bool was_bad;
        {
            std::lock_guard<std::mutex> lock(m_);
            was_bad = st_.state == LinkState::BadVersion;
        }
        if (was_bad)
            set_state(LinkState::WaitingPlugin);
    }
    if (info.stream_flags != 0) {
        /* A (re)started stream: its sound and picture start from scratch. */
        streaming_ = true;
        mixer_->reset();
        assembler_.reset();
        have_prev_stats_ = false;
        have_prev_more_ = false;
        rate_since_ = GetTickCount();
        rate_frames_ = 0;
        rate_bytes_ = 0;
        set_state(LinkState::Streaming);
    }
    PostMessageW(notify_, status_msg_, 0, 0);
}

void Session::on_video(const ppj_video_hdr& hdr, const uint8_t* pixels)
{
    if (!streaming_)
        return;                 /* leftovers of an earlier stream           */
    if (!assembler_.add_strip(hdr, pixels))
        return;
    {
        std::lock_guard<std::mutex> lock(m_);
        frame_ = assembler_.pixels();
        frame_w_ = assembler_.width();
        frame_h_ = assembler_.height();
        frame_serial_++;
        frame_psp_us_ = hdr.time_us;
        st_.frame_w = frame_w_;
        st_.frame_h = frame_h_;
    }
    rate_frames_++;
    if (!frame_posted_.exchange(true))
        PostMessageW(notify_, frame_msg_, 0, 0);
}

void Session::on_audio(const ppj_audio_rec& rec, const uint8_t* samples)
{
    if (streaming_)
        mixer_->push(rec, samples);
}

void Session::on_stats(const ppj_stats& stats, const ppj_stats_more* more)
{
    log("STATS t=%u frames=%u audio=%u audio_dropped=%u capture=%uus send=%uus vcount=%u torn=%u "
        "flips=%d same=%d cached=%d prio=%d busy=%d@%d%%,%d@%d%% cap=%d%% threads=%d | "
        "pc: lost=%llu bad=%llu broken=%llu",
        (unsigned)stats.time_us, (unsigned)stats.frames, (unsigned)stats.audio_records,
        (unsigned)stats.audio_dropped, (unsigned)stats.capture_us, (unsigned)stats.send_us,
        (unsigned)stats.vcount, (unsigned)stats.video_torn, more ? (int)more->game_flips : -1,
        more ? (int)more->video_same : -1, cur_.cached_read ? 1 : 0, current_priority(),
        more ? more->busy_prio[0] : -1, more ? more->busy_share[0] : -1,
        more ? more->busy_prio[1] : -1, more ? more->busy_share[1] : -1,
        more ? more->capture_share : -1, more ? more->game_threads : -1,
        (unsigned long long)parser_.lost_packets(),
        (unsigned long long)parser_.skipped_bytes(), (unsigned long long)assembler_.incomplete_frames());
    if (!streaming_)
        return;

    double game_fps = -1;
    if (have_prev_stats_) {
        AutoSmooth::Sample s;
        s.seconds = (int32_t)(stats.time_us - prev_stats_.time_us) / 1e6;
        s.frames = stats.frames - prev_stats_.frames;
        s.asked_fps = 60.0 / (cur_.fps_div < 1 ? 1 : cur_.fps_div);
        s.usb_keeps_up = (double)stats.send_us < 0.6 * 1e6 / s.asked_fps;
        if (more != nullptr && have_prev_more_) {
            s.game_known = true;
            s.game_pictures = more->game_flips - prev_more_.game_flips;
            if (s.seconds > 0.2 && s.seconds < 5.0)
                game_fps = s.game_pictures / s.seconds;
        }
        /* Automatic smoothness (see core/smooth.h). */
        if (cur_.priority == 0) {
            const int before = smooth_.level();
            if (smooth_.on_sample(s)) {
                if (smooth_.level() > before)
                    log("auto smoothness: %.1f fps of %.0f asked, the game shows %.1f: capture runs ahead of "
                        "the game (level %d)", s.frames / s.seconds, s.asked_fps, game_fps, smooth_.level());
                else
                    log("auto smoothness: the game fell to %.1f pictures a second: capture goes back behind "
                        "it (level %d) and stays there", game_fps, smooth_.level());
                restart_ = true;
            }
        }
    }
    prev_stats_ = stats;
    have_prev_stats_ = true;
    have_prev_more_ = more != nullptr;
    if (more != nullptr)
        prev_more_ = *more;

    std::lock_guard<std::mutex> lock(m_);
    st_.stats = stats;
    st_.have_stats = true;
    st_.game_fps = game_fps;
    st_.video_same = more != nullptr ? more->video_same : 0;
    st_.have_more = more != nullptr;
    if (more != nullptr)
        st_.more = *more;
    st_.held_back = cur_.priority == 0 && smooth_.held_back();
}

void Session::on_bye(uint32_t reason)
{
    log("BYE reason=%u", (unsigned)reason);
    got_bye_ = true;
    streaming_ = false;
    set_state(LinkState::WaitingPlugin);
}

/* ---- thread ------------------------------------------------------------------ */

void Session::thread_main()
{
    /* What a run that did not end in order left for the hub goes first. */
    forget_game();

    while (!quit_) {
        /* Pick up option changes made in the window. */
        {
            std::lock_guard<std::mutex> lock(m_);
            if (sent_gen_ != opts_gen_) {
                if (cur_.priority != opts_.priority)
                    smooth_.reset();
                cur_ = opts_;
                sent_gen_ = opts_gen_;
                restart_ = true;
            }
        }

        if (!link_) {
            UsbProbe probe = usb_probe();
            {
                std::lock_guard<std::mutex> lock(m_);
                if (log_enabled() && (probe.stream_device || !st_.driver.empty()) && st_.driver != probe.driver)
                    log("stream device %s, driver \"%ls\"", probe.stream_device ? "present" : "gone",
                        probe.driver.c_str());
                st_.driver = probe.driver;
            }
            if (!probe.stream_device) {
                set_state(probe.storage_mode ? LinkState::StorageMode : LinkState::NoDevice);
                WaitForSingleObject(wake_, kProbeMs);
                continue;
            }
            link_ = usb_open();
            if (!link_) {
                set_state(probe.driver.empty() ? LinkState::NoDriver : LinkState::Opening);
                WaitForSingleObject(wake_, kProbeMs);
                continue;
            }
            parser_.reset();
            assembler_.reset();
            mixer_->reset();
            streaming_ = false;
            restart_ = false;
            smooth_.reset();
            compared_at_ = GetTickCount();
            failed_sends_ = 0;
            next_command_ = GetTickCount();
            last_packet_ = GetTickCount();
            {
                std::lock_guard<std::mutex> lock(m_);
                st_.backend = link_->backend();
                st_.have_info = false;
            }
            log("opened through %s", link_->backend());
            set_state(LinkState::WaitingPlugin);
        }

        DWORD now = GetTickCount();

        /* The stream went quiet: the plugin gave up on a stalled transfer,
           or the game is exiting. Ask again. */
        if (streaming_ && now - last_packet_ > kSilenceMs) {
            log("stream silent for %u ms", (unsigned)(now - last_packet_));
            streaming_ = false;
            set_state(LinkState::WaitingPlugin);
            next_command_ = now;
        }

        LinkState state;
        {
            std::lock_guard<std::mutex> lock(m_);
            state = st_.state;
        }
        /* --compare-reads: the picture read through the cache and around it
           by turns, for the log to show what each costs. */
        if (cur_.compare_reads && streaming_ && now - compared_at_ >= kCompareMs) {
            compared_at_ = now;
            cur_.cached_read = !cur_.cached_read;
            log("compare reads: now %s the cache", cur_.cached_read ? "through" : "around");
            restart_ = true;
        }
        if (restart_ && state != LinkState::BadVersion) {
            restart_ = false;
            send_command(PPJ_CMD_START);
            next_command_ = GetTickCount() + kCommandMs;
        } else if (!streaming_ && (int32_t)(now - next_command_) >= 0) {
            /* With the wrong plugin version only ask who is there. */
            send_command(state == LinkState::BadVersion ? PPJ_CMD_HELLO : PPJ_CMD_START);
            next_command_ = GetTickCount() + kCommandMs * (state == LinkState::BadVersion ? 3 : 1);
        }

        /*
         * When the game ends, the PSP's stream device goes away and comes
         * back with the next game, but reads on the old handle only time out
         * and writes fail (seen on hardware: the window stayed empty for
         * every game after the first). So a link that takes no
         * commands is closed and looked for again.
         */
        if (failed_sends_ >= kMaxFailedSends) {
            log("%d commands in a row not sent: opening the link afresh", failed_sends_);
            drop_link();
            failed_sends_ = 0;
            set_state(LinkState::NoDevice);
            WaitForSingleObject(wake_, kProbeMs);
            continue;
        }

        const uint8_t* data = nullptr;
        int n = link_->read(&data, kReadMs);
        if (n < 0) {
            log("read failed (%d): link dropped", n);
            drop_link();
            set_state(LinkState::NoDevice);
            /* The device is usually still listed for a moment after the game
               ended; do not reopen it at once (seen on hardware). */
            WaitForSingleObject(wake_, kProbeMs);
            continue;
        }
        if (n > 0) {
            last_packet_ = GetTickCount();
            rate_bytes_ += (uint64_t)n;
            parser_.feed(data, (size_t)n, *this);
            if (n < UsbLink::kReadSize)
                parser_.end_of_transfer();
        }

        /* Once a second: rates and counters for the window. */
        now = GetTickCount();
        if (now - rate_since_ >= 1000) {
            double dt = (now - rate_since_) / 1000.0;
            {
                std::lock_guard<std::mutex> lock(m_);
                st_.fps = streaming_ ? rate_frames_ / dt : 0;
                st_.mbps = streaming_ ? (double)rate_bytes_ / dt / (1024.0 * 1024.0) : 0;
                st_.lost_packets = parser_.lost_packets();
                st_.bad_bytes = parser_.skipped_bytes();
                st_.broken_frames = assembler_.incomplete_frames();
                st_.capture_priority = current_priority();
            }
            rate_since_ = now;
            rate_frames_ = 0;
            rate_bytes_ = 0;
            PostMessageW(notify_, status_msg_, 0, 0);
        }
    }

    if (link_) {
        /*
         * Ask the plugin to stop, and keep collecting until it confirms.
         * Closing at once would strand the packet it is sending right now.
         */
        send_command(PPJ_CMD_STOP);
        got_bye_ = false;
        const DWORD until = GetTickCount() + 500;
        while (!got_bye_ && (int32_t)(until - GetTickCount()) > 0) {
            const uint8_t* data = nullptr;
            int n = link_->read(&data, kReadMs);
            if (n < 0)
                break;
            if (n > 0) {
                parser_.feed(data, (size_t)n, *this);
                if (n < UsbLink::kReadSize)
                    parser_.end_of_transfer();
            }
        }
        log("stopped: plugin %s", got_bye_ ? "confirmed" : "did not confirm");
        link_.reset();
    }
    forget_game();
}

}  // namespace ppj
