//! Owns the USB connection and everything that happens on the receive thread: finding the
//! PSP, starting the stream, parsing packets, assembling frames, feeding the audio mixer and
//! collecting statistics.
//!
//! The window talks to it through three calls: `set_options` when the user changes a setting,
//! `status` to draw the current state, and `get_frame` to fetch the newest frame.
//!
//! This is the Windows app's session (pc/src/session.cpp) step for step, with the same waits
//! and limits; the packets, the frames and automatic smoothness are the core's (core.rs).

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use crate::core::{self, Assembler, Info, Mixer, Packets, Parser, Presence, Record, Sample, Smooth, Stats, Strip};
use crate::link::{self, DemoLink, Link, OpenError};

/// How often to look for the PSP.
const PROBE: Duration = Duration::from_millis(700);
/// How often to repeat START.
const COMMAND: Duration = Duration::from_millis(1000);
/// The stream counts as dead after this.
const SILENCE: Duration = Duration::from_millis(2000);
const READ: Duration = Duration::from_millis(50);
const WRITE: Duration = Duration::from_millis(300);
/// Commands in a row that may fail before the link is opened afresh.
const MAX_FAILED_SENDS: u32 = 3;

/// PSP thread priorities for the capture thread (smaller runs first).
const PRIO_GAME_FIRST: i32 = 40;
const PRIO_BALANCED: i32 = 30;
const PRIO_STREAM_FIRST: i32 = 18;
const AUTO_LEVELS: [i32; 3] = [PRIO_GAME_FIRST, PRIO_BALANCED, PRIO_STREAM_FIRST];
/// --compare-reads: each way this long.
const COMPARE: Duration = Duration::from_millis(15000);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LinkState {
    /// Nothing plugged in, or no game running.
    NoDevice,
    /// PSP is in "USB Connection" mode.
    StorageMode,
    /// PSP seen, but the system does not let this user open it (Linux before the udev rule).
    NoAccess,
    /// PSP seen, opening it.
    Opening,
    /// Connected, plugin has not answered yet.
    WaitingPlugin,
    /// Plugin speaks another protocol version.
    BadVersion,
    Streaming,
}

impl LinkState {
    fn name(self) -> &'static str {
        match self {
            LinkState::NoDevice => "no device",
            LinkState::StorageMode => "PSP in USB storage mode",
            LinkState::NoAccess => "stream device present, opening it is not allowed",
            LinkState::Opening => "stream device present, cannot open",
            LinkState::WaitingPlugin => "open, waiting for plugin",
            LinkState::BadVersion => "plugin version mismatch",
            LinkState::Streaming => "streaming",
        }
    }
}

/// What the user can choose about the stream itself.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct StreamOptions {
    /// 1 = 60 fps, 2 = 30, 3 = 20, 4 = 15
    pub fps_div: i32,
    /// Send 32-bit frames unconverted.
    pub full_color: bool,
    /// 0 auto, 1 game first, 2 balanced, 3 stream first
    pub priority: i32,
    pub use_game_memory: bool,
    /// Not saved; see the command-line switches in main.rs. Read the picture through the PSP's
    /// cache: whole lines of it at a time.
    pub cached_read: bool,
    /// Switch that on and off every few seconds, to compare the two in the log.
    pub compare_reads: bool,
}

impl Default for StreamOptions {
    fn default() -> Self {
        StreamOptions { fps_div: 2, full_color: false, priority: 0, use_game_memory: false, cached_read: true, compare_reads: false }
    }
}

#[derive(Debug, Clone)]
pub struct Status {
    pub state: LinkState,
    /// What the PSP is talked to through.
    pub backend: &'static str,
    pub info: Option<Info>,
    pub stats: Option<Stats>,
    /// Frames shown per second.
    pub fps: f64,
    /// Megabytes received per second.
    pub mbps: f64,
    pub frame_w: usize,
    pub frame_h: usize,
    /// PSP thread priority in use.
    pub capture_priority: i32,
    /// Pictures a second the game itself shows; < 0 if the plugin does not tell.
    pub game_fps: f64,
    /// Automatic smoothness found that running ahead of the game slows it.
    pub held_back: bool,
    /// How the plugin reads the picture now.
    pub cached_read: bool,
    pub lost_packets: u64,
    pub bad_bytes: u64,
    pub broken_frames: u64,
    /// When `state` was entered.
    pub state_since: Instant,
}

/// What the session tells the window's thread.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Notice {
    /// A new frame is ready (`get_frame`).
    Frame,
    /// The status changed.
    Status,
}

/// The newest frame, as `get_frame` hands it over.
#[derive(Default)]
pub struct Frame {
    /// 0xFFRRGGBB, top row first.
    pub pixels: Vec<u32>,
    pub width: usize,
    pub height: usize,
    pub serial: u64,
    /// When the PSP copied it (its clock).
    pub psp_us: u32,
}

struct Shared {
    status: Status,
    opts: StreamOptions,
    opts_gen: u32,
    frame: Vec<u32>,
    frame_w: usize,
    frame_h: usize,
    frame_serial: u64,
    frame_psp_us: u32,
}

struct Common {
    shared: Mutex<Shared>,
    frame_posted: AtomicBool,
    quit: AtomicBool,
    mixer: Arc<Mixer>,
    notify: Box<dyn Fn(Notice) + Send + Sync>,
    demo: bool,
}

pub struct Session {
    common: Arc<Common>,
    thread: Option<JoinHandle<()>>,
    wake: Sender<()>,
    wake_rx: Option<Receiver<()>>,
}

impl Session {
    /// `notify` is called on the session's thread when a new frame is ready or the status
    /// changed. `demo`: the built-in test picture and tone instead of a PSP.
    pub fn new(mixer: Arc<Mixer>, demo: bool, notify: impl Fn(Notice) + Send + Sync + 'static) -> Session {
        let status = Status {
            state: LinkState::NoDevice,
            backend: "",
            info: None,
            stats: None,
            fps: 0.0,
            mbps: 0.0,
            frame_w: 0,
            frame_h: 0,
            capture_priority: 0,
            game_fps: -1.0,
            held_back: false,
            cached_read: false,
            lost_packets: 0,
            bad_bytes: 0,
            broken_frames: 0,
            state_since: Instant::now(),
        };
        let shared = Shared { status, opts: StreamOptions::default(), opts_gen: 0, frame: Vec::new(), frame_w: 0, frame_h: 0, frame_serial: 0, frame_psp_us: 0 };
        let (wake, wake_rx) = mpsc::channel();
        Session {
            common: Arc::new(Common { shared: Mutex::new(shared), frame_posted: AtomicBool::new(false), quit: AtomicBool::new(false), mixer, notify: Box::new(notify), demo }),
            thread: None,
            wake,
            wake_rx: Some(wake_rx),
        }
    }

    pub fn start(&mut self) {
        let Some(wake) = self.wake_rx.take() else { return };
        let common = self.common.clone();
        self.thread = std::thread::Builder::new().name("session".into()).spawn(move || Worker::new(common, wake).run()).ok();
    }

    /// Asks the plugin to stop and ends the thread.
    pub fn stop(&mut self) {
        let Some(thread) = self.thread.take() else { return };
        self.common.quit.store(true, Ordering::SeqCst);
        let _ = self.wake.send(());
        let _ = thread.join();
    }

    pub fn set_options(&self, o: StreamOptions) {
        let mut s = self.common.shared.lock().unwrap();
        s.opts = o;
        s.opts_gen = s.opts_gen.wrapping_add(1);
    }

    pub fn status(&self) -> Status {
        self.common.shared.lock().unwrap().status.clone()
    }

    /// Copies the newest frame into `into` if it is newer than the one there.
    pub fn get_frame(&self, into: &mut Frame) -> bool {
        let s = self.common.shared.lock().unwrap();
        self.common.frame_posted.store(false, Ordering::SeqCst);
        if s.frame_serial == into.serial || s.frame.is_empty() {
            return false;
        }
        into.pixels.clear();
        into.pixels.extend_from_slice(&s.frame);
        into.width = s.frame_w;
        into.height = s.frame_h;
        into.serial = s.frame_serial;
        into.psp_us = s.frame_psp_us;
        true
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        self.stop();
    }
}

/// Everything the session's thread alone uses.
struct Worker {
    common: Arc<Common>,
    wake: Receiver<()>,
    link: Option<Box<dyn Link>>,
    assembler: Assembler,
    cur: StreamOptions,
    sent_gen: u32,
    streaming: bool,
    restart: bool,
    /// Commands in a row that did not go out.
    failed_sends: u32,
    got_bye: bool,
    smooth: Smooth,
    prev_stats: Option<Stats>,
    /// When compare_reads last switched.
    compared_at: Instant,
    last_packet: Instant,
    next_command: Instant,
    rate_since: Instant,
    rate_frames: u32,
    rate_bytes: u64,
    /// The parser's counters after the last transfer, for the log.
    lost_packets: u64,
    bad_bytes: u64,
    /// The running game, for Raven Suite.
    presence: Presence,
}

impl Worker {
    fn new(common: Arc<Common>, wake: Receiver<()>) -> Worker {
        let now = Instant::now();
        // The made-up PSP of --demo runs no game, and leaves the hub's folder alone.
        let hub = if common.demo { None } else { crate::paths::hub_dir() };
        Worker {
            common,
            wake,
            link: None,
            assembler: Assembler::new(),
            cur: StreamOptions::default(),
            sent_gen: 0,
            streaming: false,
            restart: false,
            failed_sends: 0,
            got_bye: false,
            smooth: Smooth::new(),
            prev_stats: None,
            compared_at: now,
            last_packet: now,
            next_command: now,
            rate_since: now,
            rate_frames: 0,
            rate_bytes: 0,
            lost_packets: 0,
            bad_bytes: 0,
            presence: Presence::new(hub.as_deref()),
        }
    }

    fn quit(&self) -> bool {
        self.common.quit.load(Ordering::SeqCst)
    }

    /// Waits, unless the window is closing.
    fn wait(&self, time: Duration) {
        let _ = self.wake.recv_timeout(time);
    }

    fn notify(&self, notice: Notice) {
        (self.common.notify)(notice);
    }

    fn state(&self) -> LinkState {
        self.common.shared.lock().unwrap().status.state
    }

    fn set_state(&self, s: LinkState) {
        let changed = {
            let mut shared = self.common.shared.lock().unwrap();
            let st = &mut shared.status;
            let changed = st.state != s;
            if changed {
                st.state = s;
                st.state_since = Instant::now();
                if s != LinkState::Streaming {
                    st.fps = 0.0;
                    st.mbps = 0.0;
                    st.stats = None;
                }
                if matches!(s, LinkState::NoDevice | LinkState::StorageMode | LinkState::NoAccess) {
                    st.info = None;
                }
            }
            changed
        };
        if changed {
            crate::log!("state: {}", s.name());
            self.notify(Notice::Status);
        }
    }

    fn current_priority(&self) -> i32 {
        match self.cur.priority {
            1 => PRIO_GAME_FIRST,
            2 => PRIO_BALANCED,
            3 => PRIO_STREAM_FIRST,
            _ => AUTO_LEVELS[self.smooth.level().min(AUTO_LEVELS.len() - 1)],
        }
    }

    /// 1 HELLO, 2 START, 3 STOP.
    fn send_command(&mut self, cmd: u8) -> bool {
        let command = match cmd {
            1 => core::cmd_hello(),
            2 => core::cmd_start(self.cur.full_color, self.cur.use_game_memory, self.cur.cached_read, self.cur.fps_div, self.current_priority()),
            _ => core::cmd_stop(),
        };
        let Some(link) = self.link.as_mut() else { return false };
        // One failed write is not fatal: the plugin may simply not be listening yet. The
        // command is repeated until an answer arrives; the caller opens the link afresh when
        // several in a row fail.
        let sent = link.write(&command.bytes, WRITE);
        crate::log!("command {} flags={:02x} arg0={:08x} -> {}", cmd, command.flags, command.arg0, if sent { "sent" } else { "NOT sent" });
        self.failed_sends = if sent { 0 } else { self.failed_sends + 1 };
        sent
    }

    fn drop_link(&mut self) {
        self.link = None;
        self.streaming = false;
        self.common.mixer.reset();
        self.assembler.reset();
        self.forget_game();
    }

    /// Tells Raven Suite the game an INFO names (core/presence.h).
    fn tell_game(&mut self, info: &Info) {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
        if !self.presence.report(info, now) {
            crate::log!("presence: the note of the game for Raven Suite could not be written");
        }
    }

    fn forget_game(&mut self) {
        if !self.presence.clear() {
            crate::log!("presence: the note of the game for Raven Suite could not be removed");
        }
    }

    /// One transfer from the PSP.
    fn take(&mut self, parser: &mut Parser, transfer: &[u8]) {
        parser.feed(transfer, self);
        if transfer.len() < link::READ_SIZE {
            parser.end_of_transfer();
        }
        self.lost_packets = parser.lost_packets();
        self.bad_bytes = parser.skipped_bytes();
    }

    fn run(mut self) {
        let mut parser = Parser::new();
        let mut transfer: Vec<u8> = Vec::with_capacity(link::READ_SIZE);
        let mut seen_device = false;

        // What a run that did not end in order left for the hub goes first.
        self.forget_game();

        while !self.quit() {
            // Pick up option changes made in the window.
            {
                let shared = self.common.shared.lock().unwrap();
                if self.sent_gen != shared.opts_gen {
                    if self.cur.priority != shared.opts.priority {
                        self.smooth.reset();
                    }
                    self.cur = shared.opts;
                    self.sent_gen = shared.opts_gen;
                    self.restart = true;
                }
            }

            if self.link.is_none() {
                let probe = if self.common.demo { link::Probe { stream_device: true, storage_mode: false } } else { link::probe() };
                if probe.stream_device != seen_device {
                    seen_device = probe.stream_device;
                    crate::log!("stream device {}", if seen_device { "present" } else { "gone" });
                }
                if !probe.stream_device {
                    self.set_state(if probe.storage_mode { LinkState::StorageMode } else { LinkState::NoDevice });
                    self.wait(PROBE);
                    continue;
                }
                let opened: Result<Box<dyn Link>, OpenError> = if self.common.demo { Ok(Box::new(DemoLink::new())) } else { link::open() };
                let link = match opened {
                    Ok(link) => link,
                    Err(why) => {
                        crate::log!("not opened: {why:?}");
                        self.set_state(if why == OpenError::Refused { LinkState::NoAccess } else { LinkState::Opening });
                        self.wait(PROBE);
                        continue;
                    }
                };
                parser.reset();
                self.assembler.reset();
                self.common.mixer.reset();
                self.streaming = false;
                self.restart = false;
                self.smooth.reset();
                let now = Instant::now();
                self.compared_at = now;
                self.failed_sends = 0;
                self.next_command = now;
                self.last_packet = now;
                {
                    let mut shared = self.common.shared.lock().unwrap();
                    shared.status.backend = link.backend();
                    shared.status.info = None;
                }
                crate::log!("opened through {}", link.backend());
                self.link = Some(link);
                self.set_state(LinkState::WaitingPlugin);
            }

            let now = Instant::now();

            // The stream went quiet: the plugin gave up on a stalled transfer, or the game is
            // exiting. Ask again.
            if self.streaming && now.duration_since(self.last_packet) > SILENCE {
                crate::log!("stream silent for {} ms", now.duration_since(self.last_packet).as_millis());
                self.streaming = false;
                self.set_state(LinkState::WaitingPlugin);
                self.next_command = now;
            }

            let state = self.state();
            // --compare-reads: the picture read through the cache and around it by turns, for
            // the log to show what each costs.
            if self.cur.compare_reads && self.streaming && now.duration_since(self.compared_at) >= COMPARE {
                self.compared_at = now;
                self.cur.cached_read = !self.cur.cached_read;
                crate::log!("compare reads: now {} the cache", if self.cur.cached_read { "through" } else { "around" });
                self.restart = true;
            }
            if self.restart && state != LinkState::BadVersion {
                self.restart = false;
                self.send_command(2);
                self.next_command = Instant::now() + COMMAND;
            } else if !self.streaming && now >= self.next_command {
                // With the wrong plugin version only ask who is there.
                let bad = state == LinkState::BadVersion;
                self.send_command(if bad { 1 } else { 2 });
                self.next_command = Instant::now() + COMMAND * if bad { 3 } else { 1 };
            }

            // When the game ends, the PSP's stream device goes away and comes back with the
            // next game, but reads on the old handle only time out and writes fail (seen on
            // hardware: the window stayed empty for every game after the first). So a link
            // that takes no commands is closed and looked for again.
            if self.failed_sends >= MAX_FAILED_SENDS {
                crate::log!("{} commands in a row not sent: opening the link afresh", self.failed_sends);
                self.drop_link();
                self.failed_sends = 0;
                self.set_state(LinkState::NoDevice);
                self.wait(PROBE);
                continue;
            }

            let Some(link) = self.link.as_mut() else { continue };
            match link.read(&mut transfer, READ) {
                Err(why) => {
                    crate::log!("read failed ({why}): link dropped");
                    self.drop_link();
                    self.set_state(LinkState::NoDevice);
                    // The device is usually still listed for a moment after the game ended; do
                    // not reopen it at once (seen on hardware).
                    self.wait(PROBE);
                    continue;
                }
                Ok(true) => {
                    self.last_packet = Instant::now();
                    self.rate_bytes += transfer.len() as u64;
                    self.take(&mut parser, &transfer);
                }
                Ok(false) => {}
            }

            // Once a second: rates and counters for the window.
            let now = Instant::now();
            let since = now.duration_since(self.rate_since);
            if since >= Duration::from_millis(1000) {
                let dt = since.as_secs_f64();
                {
                    let mut shared = self.common.shared.lock().unwrap();
                    let st = &mut shared.status;
                    st.fps = if self.streaming { f64::from(self.rate_frames) / dt } else { 0.0 };
                    st.mbps = if self.streaming { self.rate_bytes as f64 / dt / (1024.0 * 1024.0) } else { 0.0 };
                    st.lost_packets = parser.lost_packets();
                    st.bad_bytes = parser.skipped_bytes();
                    st.broken_frames = self.assembler.incomplete_frames();
                    st.capture_priority = self.current_priority();
                }
                self.rate_since = now;
                self.rate_frames = 0;
                self.rate_bytes = 0;
                self.notify(Notice::Status);
            }
        }

        if self.link.is_some() {
            // Ask the plugin to stop, and keep collecting until it confirms. Closing at once
            // would strand the packet it is sending right now.
            self.send_command(3);
            self.got_bye = false;
            let until = Instant::now() + Duration::from_millis(500);
            while !self.got_bye && Instant::now() < until {
                let Some(link) = self.link.as_mut() else { break };
                match link.read(&mut transfer, READ) {
                    Err(_) => break,
                    Ok(true) => self.take(&mut parser, &transfer),
                    Ok(false) => {}
                }
            }
            crate::log!("stopped: plugin {}", if self.got_bye { "confirmed" } else { "did not confirm" });
            self.link = None;
        }
        self.forget_game();
    }
}

impl Packets for Worker {
    fn info(&mut self, info: &Info) {
        crate::log!(
            "INFO proto={} plugin={:08x} devkit={:08x} model={} usb_speed={} video={}(part {}) audio={}(part {}) flags={:02x} fps_div={} free: kernel={}K user={}K ext={}K game={}",
            info.proto_version,
            info.plugin_version,
            info.devkit,
            info.model,
            info.usb_speed,
            info.video_state,
            info.video_partition,
            info.audio_state,
            info.audio_partition,
            info.stream_flags,
            info.fps_div,
            info.free_kernel / 1024,
            info.free_user / 1024,
            info.free_ext / 1024,
            core::game_id(info).as_deref().unwrap_or("-")
        );
        let protocol = core::protocol();
        {
            let priority = self.current_priority();
            let mut shared = self.common.shared.lock().unwrap();
            shared.status.info = Some(*info);
            shared.status.capture_priority = priority;
            shared.status.cached_read = info.stream_flags & protocol.start_cachedfb != 0;
        }
        // The plugin's counters start again with each START.
        self.prev_stats = None;
        if info.proto_version != protocol.proto_version {
            self.streaming = false;
            self.forget_game(); // another protocol may say it otherwise
            self.set_state(LinkState::BadVersion);
            return;
        }
        self.tell_game(info);
        // A matching plugin answered after a mismatching one (new game).
        if self.state() == LinkState::BadVersion {
            self.set_state(LinkState::WaitingPlugin);
        }
        if info.stream_flags != 0 {
            // A (re)started stream: its sound and picture start from scratch.
            self.streaming = true;
            self.common.mixer.reset();
            self.assembler.reset();
            self.prev_stats = None;
            self.rate_since = Instant::now();
            self.rate_frames = 0;
            self.rate_bytes = 0;
            self.set_state(LinkState::Streaming);
        }
        self.notify(Notice::Status);
    }

    fn video(&mut self, strip: Strip<'_>) {
        if !self.streaming {
            return; // leftovers of an earlier stream
        }
        if !self.assembler.add(&strip) {
            return;
        }
        {
            let (pixels, w, h) = self.assembler.frame();
            let mut shared = self.common.shared.lock().unwrap();
            shared.frame.clear();
            shared.frame.extend_from_slice(pixels);
            shared.frame_w = w;
            shared.frame_h = h;
            shared.frame_serial += 1;
            shared.frame_psp_us = strip.time_us;
            shared.status.frame_w = w;
            shared.status.frame_h = h;
        }
        self.rate_frames += 1;
        if !self.common.frame_posted.swap(true, Ordering::SeqCst) {
            self.notify(Notice::Frame);
        }
    }

    fn audio(&mut self, record: Record<'_>) {
        if self.streaming {
            self.common.mixer.push(&record);
        }
    }

    fn stats(&mut self, stats: &Stats) {
        let more = stats.have_more != 0;
        let or = |v: u32| if more { i64::from(v) } else { -1 };
        crate::log!(
            "STATS t={} frames={} audio={} audio_dropped={} capture={}us send={}us vcount={} torn={} flips={} same={} cached={} prio={} busy={}@{}%,{}@{}% cap={}% threads={} | pc: lost={} bad={} broken={}",
            stats.time_us,
            stats.frames,
            stats.audio_records,
            stats.audio_dropped,
            stats.capture_us,
            stats.send_us,
            stats.vcount,
            stats.video_torn,
            or(stats.game_flips),
            or(stats.video_same),
            self.cur.cached_read as i32,
            self.current_priority(),
            or(stats.busy_prio[0]),
            or(stats.busy_share[0]),
            or(stats.busy_prio[1]),
            or(stats.busy_share[1]),
            or(stats.capture_share),
            or(stats.game_threads),
            self.lost_packets,
            self.bad_bytes,
            self.assembler.incomplete_frames()
        );
        if !self.streaming {
            return;
        }

        let mut game_fps = -1.0;
        if let Some(prev) = self.prev_stats {
            let asked_fps = 60.0 / f64::from(self.cur.fps_div.max(1));
            let mut s = Sample {
                seconds: f64::from(stats.time_us.wrapping_sub(prev.time_us) as i32) / 1e6,
                frames: stats.frames.wrapping_sub(prev.frames),
                game_known: false,
                game_pictures: 0,
                asked_fps,
                usb_keeps_up: f64::from(stats.send_us) < 0.6 * 1e6 / asked_fps,
            };
            if more && prev.have_more != 0 {
                s.game_known = true;
                s.game_pictures = stats.game_flips.wrapping_sub(prev.game_flips);
                if s.seconds > 0.2 && s.seconds < 5.0 {
                    game_fps = f64::from(s.game_pictures) / s.seconds;
                }
            }
            // Automatic smoothness (see pc/src/core/smooth.h).
            if self.cur.priority == 0 {
                let before = self.smooth.level();
                if self.smooth.on_sample(&s) {
                    if self.smooth.level() > before {
                        crate::log!(
                            "auto smoothness: {:.1} fps of {:.0} asked, the game shows {:.1}: capture runs ahead of the game (level {})",
                            f64::from(s.frames) / s.seconds,
                            s.asked_fps,
                            game_fps,
                            self.smooth.level()
                        );
                    } else {
                        crate::log!("auto smoothness: the game fell to {:.1} pictures a second: capture goes back behind it (level {}) and stays there", game_fps, self.smooth.level());
                    }
                    self.restart = true;
                }
            }
        }
        self.prev_stats = Some(*stats);

        let held_back = self.cur.priority == 0 && self.smooth.held_back();
        let mut shared = self.common.shared.lock().unwrap();
        shared.status.stats = Some(*stats);
        shared.status.game_fps = game_fps;
        shared.status.held_back = held_back;
    }

    fn bye(&mut self, reason: u32) {
        crate::log!("BYE reason={reason}");
        self.got_bye = true;
        self.streaming = false;
        self.set_state(LinkState::WaitingPlugin);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wait_for(what: &str, limit: Duration, mut done: impl FnMut() -> bool) {
        let until = Instant::now() + limit;
        while !done() {
            assert!(Instant::now() < until, "waited {limit:?} for {what}");
            std::thread::sleep(Duration::from_millis(10));
        }
    }

    #[test]
    fn the_demo_psp_is_found_streamed_and_stopped() {
        let mixer = Arc::new(Mixer::new());
        let (tell, told) = mpsc::channel();
        let mut session = Session::new(mixer.clone(), true, move |notice| {
            let _ = tell.send(notice);
        });
        assert_eq!(session.status().state, LinkState::NoDevice);
        session.set_options(StreamOptions { fps_div: 1, ..StreamOptions::default() });
        session.start();

        wait_for("the stream", Duration::from_secs(5), || session.status().state == LinkState::Streaming);
        let mut frame = Frame::default();
        wait_for("a frame", Duration::from_secs(5), || session.get_frame(&mut frame));
        assert_eq!((frame.width, frame.height, frame.pixels.len()), (480, 272, 480 * 272));
        assert!(frame.serial >= 1);
        assert!(!session.get_frame(&mut frame) || frame.serial > 1, "the same frame is not handed out twice");

        // After the plugin's second statistics the rates are known: 60 asked, 60 shown.
        wait_for("the statistics", Duration::from_secs(8), || session.status().game_fps > 0.0 && session.status().fps > 0.0);
        let st = session.status();
        let info = st.info.expect("the plugin's INFO");
        assert_eq!((info.model, info.fps_div), (2, 1));
        assert_eq!(st.backend, "demo");
        assert!(st.cached_read);
        assert_eq!(st.capture_priority, PRIO_GAME_FIRST);
        assert!((50.0..=70.0).contains(&st.fps), "{} fps", st.fps);
        assert!((50.0..=70.0).contains(&st.game_fps), "the game's {} fps", st.game_fps);
        assert_eq!((st.lost_packets, st.bad_bytes, st.broken_frames), (0, 0, 0));
        assert!(mixer.stats().records > 0, "sound reached the mixer");

        // Another frame rate starts the stream again.
        session.set_options(StreamOptions { fps_div: 4, ..StreamOptions::default() });
        wait_for("15 fps", Duration::from_secs(5), || session.status().info.is_some_and(|i| i.fps_div == 4));

        session.stop();
        let notices: Vec<Notice> = told.try_iter().collect();
        assert!(notices.contains(&Notice::Frame) && notices.contains(&Notice::Status));
    }
}
