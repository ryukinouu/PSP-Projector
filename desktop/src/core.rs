//! The app's core, which is the Windows app's own C++ (pc/src/core), through the plain C
//! interface in native/ppj_c.h: the packets from the PSP, the frames, automatic smoothness,
//! frame generation's timing, the sound and Raven Suite Pro's check. build.rs compiles it into
//! this program. The types here own what the C side makes and free it again.

use std::ffi::{c_char, c_int, c_void, CStr};
use std::marker::PhantomData;

/// The protocol's numbers, from protocol/pspprojector_proto.h.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct Protocol {
    pub usb_vid: u32,
    pub usb_pid: u32,
    pub ep_in: u32,
    pub ep_out: u32,
    pub proto_version: u32,
    pub plugin_version: u32,
    pub cmd_size: u32,
    pub video_half: u32,
    pub video_nomem: u32,
    pub audio_on: u32,
    pub start_cachedfb: u32,
}

/// What the plugin says of itself and the PSP.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Info {
    pub proto_version: u32,
    pub plugin_version: u32,
    pub devkit: u32,
    pub model: u32,
    pub usb_speed: u32,
    pub video_state: u32,
    pub audio_state: u32,
    pub video_partition: u32,
    pub audio_partition: u32,
    pub stream_flags: u32,
    pub fps_div: u32,
    pub free_kernel: u32,
    pub free_user: u32,
    pub free_ext: u32,
}

/// The plugin's statistics, sent once a second.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Stats {
    pub time_us: u32,
    pub frames: u32,
    pub audio_records: u32,
    pub audio_dropped: u32,
    pub capture_us: u32,
    pub send_us: u32,
    pub vcount: u32,
    pub video_torn: u32,
    /// The rest only if not 0 (plugin 1.1).
    pub have_more: u32,
    pub game_flips: u32,
    pub video_same: u32,
    pub busy_prio: [u32; 2],
    pub busy_share: [u32; 2],
    pub capture_share: u32,
    pub game_threads: u32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct MixerStats {
    pub records: u64,
    pub late_frames: u64,
    pub resyncs: u64,
    pub slack_ms: f64,
    pub ratio: f64,
    pub peak: f32,
}

#[repr(C)]
struct CSink {
    user: *mut c_void,
    on_info: unsafe extern "C" fn(*mut c_void, *const Info),
    on_video: unsafe extern "C" fn(*mut c_void, *const c_void, *const u8, u32),
    on_audio: unsafe extern "C" fn(*mut c_void, *const c_void, *const u8),
    on_stats: unsafe extern "C" fn(*mut c_void, *const Stats),
    on_bye: unsafe extern "C" fn(*mut c_void, u32),
}

#[repr(C)]
struct CParser(u8);
#[repr(C)]
struct CAssembler(u8);
#[repr(C)]
struct CSmooth(u8);
#[repr(C)]
struct CPacer(u8);
#[repr(C)]
struct CMixer(u8);
#[repr(C)]
struct CDemo(u8);

extern "C" {
    fn ppj_c_protocol_get(out: *mut Protocol);

    fn ppj_c_parser_new() -> *mut CParser;
    fn ppj_c_parser_free(p: *mut CParser);
    fn ppj_c_parser_reset(p: *mut CParser);
    fn ppj_c_parser_feed(p: *mut CParser, data: *const u8, len: usize, sink: *const CSink);
    fn ppj_c_parser_end_of_transfer(p: *mut CParser);
    fn ppj_c_parser_skipped_bytes(p: *const CParser) -> u64;
    fn ppj_c_parser_lost_packets(p: *const CParser) -> u64;

    fn ppj_c_cmd_hello(out: *mut u8);
    fn ppj_c_cmd_stop(out: *mut u8);
    fn ppj_c_cmd_start(out: *mut u8, full_color: c_int, use_game_memory: c_int, cached_read: c_int, fps_div: c_int, priority: c_int, flags: *mut u32, arg0: *mut u32);

    fn ppj_c_assembler_new() -> *mut CAssembler;
    fn ppj_c_assembler_free(a: *mut CAssembler);
    fn ppj_c_assembler_reset(a: *mut CAssembler);
    fn ppj_c_assembler_add_strip(a: *mut CAssembler, hdr: *const c_void, pixels: *const u8) -> c_int;
    fn ppj_c_assembler_pixels(a: *const CAssembler) -> *const u32;
    fn ppj_c_assembler_width(a: *const CAssembler) -> c_int;
    fn ppj_c_assembler_height(a: *const CAssembler) -> c_int;
    fn ppj_c_assembler_incomplete_frames(a: *const CAssembler) -> u64;

    fn ppj_c_smooth_new() -> *mut CSmooth;
    fn ppj_c_smooth_free(s: *mut CSmooth);
    fn ppj_c_smooth_reset(s: *mut CSmooth);
    fn ppj_c_smooth_on_sample(s: *mut CSmooth, seconds: f64, frames: u32, game_known: c_int, game_pictures: u32, asked_fps: f64, usb_keeps_up: c_int) -> c_int;
    fn ppj_c_smooth_level(s: *const CSmooth) -> c_int;
    fn ppj_c_smooth_held_back(s: *const CSmooth) -> c_int;

    fn ppj_c_pacer_new() -> *mut CPacer;
    fn ppj_c_pacer_free(p: *mut CPacer);
    fn ppj_c_pacer_reset(p: *mut CPacer);
    fn ppj_c_pacer_on_frame(p: *mut CPacer, psp_us: u32, between: c_int);
    fn ppj_c_pacer_tick(p: *mut CPacer) -> c_int;
    fn ppj_c_pacer_t(p: *const CPacer) -> f32;
    fn ppj_c_pacer_steps(p: *const CPacer) -> c_int;
    fn ppj_c_pacer_made(p: *const CPacer) -> u64;
    fn ppj_c_pacer_skipped(p: *const CPacer) -> u64;
    #[cfg(test)]
    fn ppj_c_psp_vblank_us() -> i64;

    fn ppj_c_look_size() -> usize;
    fn ppj_c_frame_look(bgra: *const u32, width: c_int, height: c_int, look: *mut c_void);
    fn ppj_c_frames_follow(a: *const c_void, b: *const c_void) -> c_int;
    fn ppj_c_frames_apart(a: *const c_void, b: *const c_void) -> c_int;

    fn ppj_c_mixer_new() -> *mut CMixer;
    fn ppj_c_mixer_free(m: *mut CMixer);
    fn ppj_c_mixer_rate() -> c_int;
    fn ppj_c_mixer_reset(m: *mut CMixer);
    fn ppj_c_mixer_set_target_ms(m: *mut CMixer, ms: c_int);
    fn ppj_c_mixer_push(m: *mut CMixer, rec: *const c_void, samples: *const u8);
    fn ppj_c_mixer_render(m: *mut CMixer, out: *mut f32, frames: usize, volume: f32);
    fn ppj_c_mixer_stats_get(m: *mut CMixer, out: *mut MixerStats);

    fn ppj_c_entitlement_check(text: *const c_char, len: usize, machine_id: *const c_char, now: i64, public_key: *const u8, features: *const *const c_char, count: c_int, has: *mut u8) -> c_int;
    fn ppj_c_entitlement_expired() -> c_int;
    #[cfg(test)]
    fn ppj_c_device_id(machine_id: *const c_char, out: *mut c_char);

    fn ppj_c_png_encode(pixels: *const u32, width: c_int, height: c_int, len: *mut usize) -> *mut u8;
    fn ppj_c_plugins_txt_enable(text: *const c_char, text_len: usize, len: *mut usize) -> *mut c_char;
    fn ppj_c_free(p: *mut c_void);
    fn ppj_c_plugins_txt_is_enabled(text: *const c_char, text_len: usize) -> c_int;
    fn ppj_c_plugin_file() -> *const c_char;

    fn ppj_c_demo_new() -> *mut CDemo;
    fn ppj_c_demo_free(d: *mut CDemo);
    fn ppj_c_demo_write(d: *mut CDemo, data: *const u8, len: usize, now: f64);
    fn ppj_c_demo_read(d: *mut CDemo, now: f64, data: *mut *const u8) -> usize;
}

pub fn protocol() -> Protocol {
    let mut p = Protocol::default();
    // SAFETY: fills the structure it is given.
    unsafe { ppj_c_protocol_get(&mut p) };
    p
}

/// One refresh of the PSP's screen, in microseconds (59.94 a second).
#[cfg(test)]
pub fn psp_vblank_us() -> i64 {
    // SAFETY: returns a constant.
    unsafe { ppj_c_psp_vblank_us() }
}

// ---- packets ----------------------------------------------------------------------------------

/// A strip of a frame as it arrived, to be handed to `Assembler::add`.
pub struct Strip<'a> {
    hdr: *const c_void,
    pixels: *const u8,
    /// When the PSP copied the frame (its clock, microseconds, 32 bits).
    pub time_us: u32,
    _packet: PhantomData<&'a [u8]>,
}

/// A record of sound as it arrived, to be handed to `Mixer::push`.
pub struct Record<'a> {
    rec: *const c_void,
    samples: *const u8,
    _packet: PhantomData<&'a [u8]>,
}

/// Receives the packets the parser finds, with their headers and sizes already checked.
pub trait Packets {
    fn info(&mut self, info: &Info);
    fn video(&mut self, strip: Strip<'_>);
    fn audio(&mut self, record: Record<'_>);
    fn stats(&mut self, stats: &Stats);
    fn bye(&mut self, reason: u32);
}

unsafe extern "C" fn sink_info<P: Packets>(user: *mut c_void, info: *const Info) {
    // SAFETY: `user` is the `&mut P` of `Parser::feed`, which outlives the call, and `info` a
    // structure of the C side that lives through it.
    unsafe { (*(user as *mut P)).info(&*info) }
}
unsafe extern "C" fn sink_video<P: Packets>(user: *mut c_void, hdr: *const c_void, pixels: *const u8, time_us: u32) {
    // SAFETY: as above; the strip is used only during the call.
    unsafe { (*(user as *mut P)).video(Strip { hdr, pixels, time_us, _packet: PhantomData }) }
}
unsafe extern "C" fn sink_audio<P: Packets>(user: *mut c_void, rec: *const c_void, samples: *const u8) {
    // SAFETY: as above.
    unsafe { (*(user as *mut P)).audio(Record { rec, samples, _packet: PhantomData }) }
}
unsafe extern "C" fn sink_stats<P: Packets>(user: *mut c_void, stats: *const Stats) {
    // SAFETY: as above.
    unsafe { (*(user as *mut P)).stats(&*stats) }
}
unsafe extern "C" fn sink_bye<P: Packets>(user: *mut c_void, reason: u32) {
    // SAFETY: as above.
    unsafe { (*(user as *mut P)).bye(reason) }
}

/// Turns the bytes coming from the PSP into checked packets.
pub struct Parser(*mut CParser);

// SAFETY: the C++ object has no ties to a thread; it is used through `&mut self` only.
unsafe impl Send for Parser {}

impl Parser {
    pub fn new() -> Parser {
        // SAFETY: makes a new object, freed in Drop.
        Parser(unsafe { ppj_c_parser_new() })
    }
    pub fn reset(&mut self) {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_parser_reset(self.0) }
    }
    /// Hands over received bytes; whole packets go to `to`.
    pub fn feed<P: Packets>(&mut self, data: &[u8], to: &mut P) {
        let sink = CSink {
            user: to as *mut P as *mut c_void,
            on_info: sink_info::<P>,
            on_video: sink_video::<P>,
            on_audio: sink_audio::<P>,
            on_stats: sink_stats::<P>,
            on_bye: sink_bye::<P>,
        };
        // SAFETY: `data` and `sink` live through the call, and the callbacks get `to` back as
        // the type it is.
        unsafe { ppj_c_parser_feed(self.0, data.as_ptr(), data.len(), &sink) }
    }
    /// A USB transfer ended here: a packet still incomplete was cut off.
    pub fn end_of_transfer(&mut self) {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_parser_end_of_transfer(self.0) }
    }
    pub fn skipped_bytes(&self) -> u64 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_parser_skipped_bytes(self.0) }
    }
    pub fn lost_packets(&self) -> u64 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_parser_lost_packets(self.0) }
    }
}

impl Drop for Parser {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_parser_free(self.0) }
    }
}

// ---- commands ---------------------------------------------------------------------------------

/// A command for the plugin, as the bytes to send.
pub struct Command {
    pub bytes: Vec<u8>,
    /// What START carries, for the log.
    pub flags: u32,
    pub arg0: u32,
}

fn command(fill: impl FnOnce(*mut u8, &mut u32, &mut u32)) -> Command {
    let mut bytes = vec![0u8; protocol().cmd_size as usize];
    let (mut flags, mut arg0) = (0, 0);
    fill(bytes.as_mut_ptr(), &mut flags, &mut arg0);
    Command { bytes, flags, arg0 }
}

pub fn cmd_hello() -> Command {
    // SAFETY: the buffer has the command's size.
    command(|out, _, _| unsafe { ppj_c_cmd_hello(out) })
}

pub fn cmd_stop() -> Command {
    // SAFETY: as above.
    command(|out, _, _| unsafe { ppj_c_cmd_stop(out) })
}

pub fn cmd_start(full_color: bool, use_game_memory: bool, cached_read: bool, fps_div: i32, priority: i32) -> Command {
    // SAFETY: as above; flags and arg0 are written through valid pointers.
    command(|out, flags, arg0| unsafe { ppj_c_cmd_start(out, full_color as c_int, use_game_memory as c_int, cached_read as c_int, fps_div, priority, flags, arg0) })
}

// ---- frames -----------------------------------------------------------------------------------

/// Puts the strips of a frame together, as 0xFFRRGGBB pixels.
pub struct Assembler(*mut CAssembler);

// SAFETY: as for Parser.
unsafe impl Send for Assembler {}

impl Assembler {
    pub fn new() -> Assembler {
        // SAFETY: makes a new object, freed in Drop.
        Assembler(unsafe { ppj_c_assembler_new() })
    }
    pub fn reset(&mut self) {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_assembler_reset(self.0) }
    }
    /// True when the strip completed a frame, which `frame` then gives.
    pub fn add(&mut self, strip: &Strip<'_>) -> bool {
        // SAFETY: the strip's pointers are the parser's, valid while the strip is.
        unsafe { ppj_c_assembler_add_strip(self.0, strip.hdr, strip.pixels) != 0 }
    }
    /// The last whole frame: its pixels, width and height.
    pub fn frame(&self) -> (&[u32], usize, usize) {
        // SAFETY: the pixels are width x height words that stay until the next `add`, which
        // needs `&mut self`.
        unsafe {
            let (w, h) = (ppj_c_assembler_width(self.0).max(0) as usize, ppj_c_assembler_height(self.0).max(0) as usize);
            let pixels = ppj_c_assembler_pixels(self.0);
            if pixels.is_null() || w * h == 0 {
                (&[], 0, 0)
            } else {
                (std::slice::from_raw_parts(pixels, w * h), w, h)
            }
        }
    }
    pub fn incomplete_frames(&self) -> u64 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_assembler_incomplete_frames(self.0) }
    }
}

impl Drop for Assembler {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_assembler_free(self.0) }
    }
}

// ---- automatic smoothness ---------------------------------------------------------------------

/// About a second of the stream: the difference of two statistics packets.
#[derive(Debug, Clone, Copy)]
pub struct Sample {
    pub seconds: f64,
    pub frames: u32,
    pub game_known: bool,
    pub game_pictures: u32,
    pub asked_fps: f64,
    pub usb_keeps_up: bool,
}

/// How far ahead of the game the PSP's capture thread may run (core/smooth.h).
pub struct Smooth(*mut CSmooth);

// SAFETY: as for Parser.
unsafe impl Send for Smooth {}

impl Smooth {
    pub fn new() -> Smooth {
        // SAFETY: makes a new object, freed in Drop.
        Smooth(unsafe { ppj_c_smooth_new() })
    }
    pub fn reset(&mut self) {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_smooth_reset(self.0) }
    }
    /// True if the level changed: the stream is to be started again with it.
    pub fn on_sample(&mut self, s: &Sample) -> bool {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_smooth_on_sample(self.0, s.seconds, s.frames, s.game_known as c_int, s.game_pictures, s.asked_fps, s.usb_keeps_up as c_int) != 0 }
    }
    pub fn level(&self) -> usize {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_smooth_level(self.0).max(0) as usize }
    }
    pub fn held_back(&self) -> bool {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_smooth_held_back(self.0) != 0 }
    }
}

impl Drop for Smooth {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_smooth_free(self.0) }
    }
}

// ---- frame generation's timing ----------------------------------------------------------------

/// Which picture is shown when, with frame generation on (core/pacing.h).
pub struct Pacer(*mut CPacer);

impl Pacer {
    pub fn new() -> Pacer {
        // SAFETY: makes a new object, freed in Drop.
        Pacer(unsafe { ppj_c_pacer_new() })
    }
    pub fn reset(&mut self) {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_pacer_reset(self.0) }
    }
    /// A frame arrived that the PSP copied at `psp_us`; `between` says pictures can be made
    /// between the frame before and this one.
    pub fn on_frame(&mut self, psp_us: u32, between: bool) {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_on_frame(self.0, psp_us, between as c_int) }
    }
    /// The screen takes its next picture. True if there is another one to show.
    pub fn tick(&mut self) -> bool {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_tick(self.0) != 0 }
    }
    /// What is to be on the screen: 1 the newest frame, 0 the one before, else in between.
    pub fn t(&self) -> f32 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_t(self.0) }
    }
    pub fn steps(&self) -> i32 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_steps(self.0) }
    }
    pub fn made(&self) -> u64 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_made(self.0) }
    }
    pub fn skipped(&self) -> u64 {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_pacer_skipped(self.0) }
    }
}

impl Drop for Pacer {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_pacer_free(self.0) }
    }
}

/// What a frame looks like, in a few numbers: enough to tell a cut from motion.
#[derive(Clone)]
pub struct Look(Vec<u64>);

impl Look {
    pub fn of(bgra: &[u32], width: usize, height: usize) -> Look {
        assert!(bgra.len() >= width * height);
        // SAFETY: the buffer holds ppj_c_look_size() bytes, aligned for anything in it; the
        // pixels are width x height words.
        unsafe {
            let mut look = vec![0u64; ppj_c_look_size().div_ceil(8)];
            ppj_c_frame_look(bgra.as_ptr(), width as c_int, height as c_int, look.as_mut_ptr().cast());
            Look(look)
        }
    }
    /// True if `next` may be the same scene a moment later: pictures between the two make
    /// sense. False for a cut.
    pub fn followed_by(&self, next: &Look) -> bool {
        // SAFETY: both were filled by ppj_c_frame_look.
        unsafe { ppj_c_frames_follow(self.0.as_ptr().cast(), next.0.as_ptr().cast()) != 0 }
    }
    /// How unlike the two frames' colours are (core/pacing.h).
    pub fn apart(&self, other: &Look) -> i32 {
        // SAFETY: as above.
        unsafe { ppj_c_frames_apart(self.0.as_ptr().cast(), other.0.as_ptr().cast()) }
    }
}

// ---- sound ------------------------------------------------------------------------------------

/// Rebuilds the PSP's sound from the buffers games hand to its audio driver (core/mixer.h).
/// The session's thread pushes, the sound's thread renders, the window asks for the numbers:
/// the C++ object locks itself.
pub struct Mixer(*mut CMixer);

// SAFETY: every method of the C++ object takes its own lock ("any thread" in mixer.h).
unsafe impl Send for Mixer {}
// SAFETY: as above.
unsafe impl Sync for Mixer {}

impl Mixer {
    pub fn new() -> Mixer {
        // SAFETY: makes a new object, freed in Drop.
        Mixer(unsafe { ppj_c_mixer_new() })
    }
    /// The rate of what `render` gives, in Hz.
    pub fn rate() -> u32 {
        // SAFETY: returns a constant.
        unsafe { ppj_c_mixer_rate() as u32 }
    }
    pub fn reset(&self) {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_mixer_reset(self.0) }
    }
    /// How far behind the newest sound the output plays, 10..300 ms.
    pub fn set_target_ms(&self, ms: i32) {
        // SAFETY: as in `reset`.
        unsafe { ppj_c_mixer_set_target_ms(self.0, ms) }
    }
    pub fn push(&self, record: &Record<'_>) {
        // SAFETY: the record's pointers are the parser's, valid while the record is.
        unsafe { ppj_c_mixer_push(self.0, record.rec, record.samples) }
    }
    /// Fills `out` with interleaved stereo frames at `rate()`.
    pub fn render(&self, out: &mut [f32], volume: f32) {
        // SAFETY: `out` holds out.len() / 2 stereo frames.
        unsafe { ppj_c_mixer_render(self.0, out.as_mut_ptr(), out.len() / 2, volume) }
    }
    pub fn stats(&self) -> MixerStats {
        let mut s = MixerStats::default();
        // SAFETY: fills the structure it is given.
        unsafe { ppj_c_mixer_stats_get(self.0, &mut s) };
        s
    }
}

impl Drop for Mixer {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_mixer_free(self.0) }
    }
}

// ---- Raven Suite Pro --------------------------------------------------------------------------

/// What the entitlement's check said, and which of the asked features it unlocks.
pub struct Checked {
    pub good: bool,
    pub expired: bool,
    /// Entitlement::Why as a number, for the log.
    pub why: i32,
    pub has: Vec<bool>,
}

/// Checks the text of entitlement.json for the computer with this machine ID, at the time
/// `now` (Unix seconds), against the licence service's public key.
pub fn entitlement_check(text: &str, machine_id: &str, now: i64, public_key: &[u8; 32], features: &[&CStr]) -> Checked {
    let Ok(machine_id) = std::ffi::CString::new(machine_id) else {
        return Checked { good: false, expired: false, why: -1, has: vec![false; features.len()] };
    };
    let names: Vec<*const c_char> = features.iter().map(|f| f.as_ptr()).collect();
    let mut has = vec![0u8; features.len()];
    // SAFETY: the text is given with its length, the other strings end in 0, and `has` has
    // room for one byte a feature.
    let why = unsafe { ppj_c_entitlement_check(text.as_ptr().cast(), text.len(), machine_id.as_ptr(), now, public_key.as_ptr(), names.as_ptr(), names.len() as c_int, has.as_mut_ptr()) };
    // SAFETY: returns a constant.
    let expired = why == unsafe { ppj_c_entitlement_expired() };
    Checked { good: why == 0, expired, why, has: has.iter().map(|&h| h != 0).collect() }
}

/// The device ID the licence service knows a computer by, for its machine ID (the check works
/// it out by itself; the tests look at it).
#[cfg(test)]
pub fn device_id(machine_id: &str) -> String {
    let Ok(machine_id) = std::ffi::CString::new(machine_id) else { return String::new() };
    let mut out = [0 as c_char; 33];
    // SAFETY: `out` has the 33 bytes the function writes, the last one 0.
    unsafe {
        ppj_c_device_id(machine_id.as_ptr(), out.as_mut_ptr());
        CStr::from_ptr(out.as_ptr()).to_string_lossy().into_owned()
    }
}

// ---- screenshots and the plugin list ----------------------------------------------------------

/// Takes over memory the C side made with malloc.
unsafe fn taken<T: Copy>(data: *mut T, len: usize) -> Vec<T> {
    if data.is_null() {
        return Vec::new();
    }
    // SAFETY (the caller's): `data` holds `len` values and is freed here, once.
    unsafe {
        let out = std::slice::from_raw_parts(data, len).to_vec();
        ppj_c_free(data.cast());
        out
    }
}

/// 0xFFRRGGBB pixels as a PNG file (24-bit, not compressed), exactly as the Windows app writes.
pub fn png_encode(pixels: &[u32], width: usize, height: usize) -> Vec<u8> {
    assert!(pixels.len() >= width * height);
    let mut len = 0usize;
    // SAFETY: the pixels are width x height words; the result is taken over at once.
    unsafe { taken(ppj_c_png_encode(pixels.as_ptr(), width as c_int, height as c_int, &mut len), len) }
}

/// PLUGINS.TXT with the plugin switched on for games and homebrew, every other line kept.
pub fn plugins_txt_enable(text: &[u8]) -> Vec<u8> {
    let mut len = 0usize;
    // SAFETY: the text is given with its length; the result is taken over at once.
    unsafe { taken(ppj_c_plugins_txt_enable(text.as_ptr().cast(), text.len(), &mut len).cast::<u8>(), len) }
}

pub fn plugins_txt_is_enabled(text: &[u8]) -> bool {
    // SAFETY: the text is given with its length.
    unsafe { ppj_c_plugins_txt_is_enabled(text.as_ptr().cast(), text.len()) != 0 }
}

/// The plugin's file name on the memory stick.
pub fn plugin_file() -> String {
    // SAFETY: a constant string that ends in 0.
    unsafe { CStr::from_ptr(ppj_c_plugin_file()).to_string_lossy().into_owned() }
}

// ---- demo mode --------------------------------------------------------------------------------

/// A stand-in for the PSP: the packets the plugin would send, with a test picture and a tone.
pub struct Demo(*mut CDemo);

// SAFETY: as for Parser.
unsafe impl Send for Demo {}

impl Demo {
    pub fn new() -> Demo {
        // SAFETY: makes a new object, freed in Drop.
        Demo(unsafe { ppj_c_demo_new() })
    }
    /// A command for the PSP; `now` is seconds since the demo began.
    pub fn write(&mut self, data: &[u8], now: f64) {
        // SAFETY: `data` lives through the call.
        unsafe { ppj_c_demo_write(self.0, data.as_ptr(), data.len(), now) }
    }
    /// The next transfer, if one is due.
    pub fn read(&mut self, now: f64) -> Option<&[u8]> {
        let mut data = std::ptr::null();
        // SAFETY: the transfer stays valid until the next call, which needs `&mut self`.
        unsafe {
            let len = ppj_c_demo_read(self.0, now, &mut data);
            (len != 0 && !data.is_null()).then(|| std::slice::from_raw_parts(data, len))
        }
    }
}

impl Drop for Demo {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_demo_free(self.0) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_protocols_numbers_come_through() {
        let p = protocol();
        assert_eq!((p.usb_vid, p.usb_pid), (0x054C, 0x01C9));
        assert_eq!((p.ep_in, p.ep_out), (0x81, 0x02));
        assert_eq!(p.cmd_size, 16);
        assert!(p.proto_version >= 1 && p.plugin_version >= 0x0101);
        assert_eq!(psp_vblank_us(), 16683);
        assert_eq!(Mixer::rate(), 44100);
        assert_eq!(plugin_file(), "psp-projector.prx");
    }

    #[test]
    fn commands_are_the_protocols() {
        let hello = cmd_hello();
        assert_eq!(&hello.bytes[..4], b"SPSC");
        assert_eq!(hello.bytes[4], 1);
        let start = cmd_start(true, false, true, 2, 30);
        assert_eq!(start.bytes[4], 2);
        assert_eq!(start.flags, 0x01 | 0x02 | 0x04 | 0x10);
        assert_eq!(start.arg0, 2 | 30 << 8);
        assert_eq!(start.bytes[5] as u32, start.flags);
        assert_eq!(u32::from_le_bytes(start.bytes[8..12].try_into().unwrap()), start.arg0);
        // The frame rate's divisor is kept to 1..6.
        assert_eq!(cmd_start(false, false, false, 9, 0).arg0, 6);
        assert_eq!(cmd_stop().bytes[4], 3);
    }

    /// Everything the demo PSP sends, as the session would take it in.
    #[derive(Default)]
    struct Seen {
        assembler: Option<Assembler>,
        infos: Vec<Info>,
        frames: usize,
        size: (usize, usize),
        corner: u32,
        records: usize,
        stats: Vec<Stats>,
        byes: Vec<u32>,
    }

    impl Packets for Seen {
        fn info(&mut self, info: &Info) {
            self.infos.push(*info);
        }
        fn video(&mut self, strip: Strip<'_>) {
            let assembler = self.assembler.get_or_insert_with(Assembler::new);
            if assembler.add(&strip) {
                let (pixels, w, h) = assembler.frame();
                self.frames += 1;
                self.size = (w, h);
                self.corner = pixels[w * h - 1];
            }
        }
        fn audio(&mut self, _record: Record<'_>) {
            self.records += 1;
        }
        fn stats(&mut self, stats: &Stats) {
            self.stats.push(*stats);
        }
        fn bye(&mut self, reason: u32) {
            self.byes.push(reason);
        }
    }

    #[test]
    fn the_demo_psp_streams_through_the_parser() {
        let mut demo = Demo::new();
        let mut parser = Parser::new();
        let mut seen = Seen::default();
        demo.write(&cmd_start(false, false, true, 2, 0).bytes, 0.0);
        // Two and a half seconds of it, a millisecond at a time.
        for ms in 0..2500 {
            while let Some(transfer) = demo.read(ms as f64 / 1000.0) {
                let transfer = transfer.to_vec();
                parser.feed(&transfer, &mut seen);
                parser.end_of_transfer();
            }
        }
        demo.write(&cmd_stop().bytes, 2.5);
        while let Some(transfer) = demo.read(2.5) {
            let transfer = transfer.to_vec();
            parser.feed(&transfer, &mut seen);
        }
        assert_eq!(seen.infos.len(), 1);
        let info = seen.infos[0];
        assert_eq!((info.proto_version, info.plugin_version), (protocol().proto_version, protocol().plugin_version));
        assert_eq!((info.model, info.fps_div, info.audio_state), (2, 2, protocol().audio_on));
        assert_ne!(info.stream_flags & protocol().start_cachedfb, 0);
        // 30 frames a second, 480 x 272, the last pixel black (the bars along the bottom).
        assert!((74..=76).contains(&seen.frames), "{} frames", seen.frames);
        assert_eq!(seen.size, (480, 272));
        assert_eq!(seen.corner, 0xFF00_0000);
        assert!((214..=217).contains(&seen.records), "{} records of sound", seen.records);
        assert_eq!(seen.stats.len(), 2);
        assert!(seen.stats[1].have_more != 0 && seen.stats[1].game_flips == seen.stats[1].frames);
        assert_eq!(seen.byes, [1]);
        assert_eq!((parser.lost_packets(), parser.skipped_bytes()), (0, 0));
        assert_eq!(seen.assembler.unwrap().incomplete_frames(), 0);
    }

    #[test]
    fn a_cut_is_told_from_motion() {
        let grey = vec![0xFF80_8080u32; 480 * 272];
        let mut moved = grey.clone();
        moved[..480 * 20].fill(0xFF90_9090);
        let red = vec![0xFFFF_0000u32; 480 * 272];
        let (a, b, c) = (Look::of(&grey, 480, 272), Look::of(&moved, 480, 272), Look::of(&red, 480, 272));
        assert!(a.followed_by(&a) && a.followed_by(&b));
        assert!(!a.followed_by(&c));
        assert!(a.apart(&c) > a.apart(&b));
    }

    #[test]
    fn the_pacer_gives_a_30_fps_game_a_picture_in_between() {
        let mut pacer = Pacer::new();
        pacer.on_frame(0, false);
        assert!(pacer.tick());
        assert_eq!(pacer.t(), 1.0);
        pacer.on_frame(33_366, true);
        assert_eq!(pacer.steps(), 2);
        assert!(pacer.tick());
        assert_eq!(pacer.t(), 0.5);
        assert!(pacer.tick());
        assert_eq!(pacer.t(), 1.0);
        assert!(!pacer.tick());
        assert_eq!((pacer.made(), pacer.skipped()), (1, 0));
    }

    #[test]
    fn screenshots_are_png_files_and_the_plugin_list_is_edited_by_the_core() {
        let png = png_encode(&[0xFFFF_0000, 0xFF00_FF00, 0xFF00_00FF, 0xFFFF_FFFF], 2, 2);
        assert_eq!(&png[..8], b"\x89PNG\r\n\x1a\n");
        let enabled = plugins_txt_enable(b"game, ms0:/SEPLUGINS/other.prx, on\r\n");
        let text = String::from_utf8(enabled.clone()).unwrap();
        assert!(text.starts_with("game, ms0:/SEPLUGINS/other.prx, on"), "{text}");
        assert!(text.contains("umd, ms0:/SEPLUGINS/psp-projector.prx, on") && text.contains("homebrew, ms0:/SEPLUGINS/psp-projector.prx, on"));
        assert!(plugins_txt_is_enabled(&enabled) && !plugins_txt_is_enabled(b""));
        assert_eq!(plugins_txt_enable(&enabled), enabled, "nothing is added twice");
    }

    #[test]
    fn device_ids_are_the_hubs() {
        // The examples in raven-suite's docs/entitlement.md.
        assert_eq!(device_id("6F9619FF-8B86-D011-B42D-00C04FC964FF"), "92d26586c9f8f9c5341f81bee32914f6");
        assert_eq!(device_id("b08dfa6083e7567a1921a715000001fb"), "3792f1131b82015fdd3da045a919050b");
        assert_eq!(device_id("A5F4C9B2-3D6E-4F70-8A12-B3C4D5E6F708"), "988e10489a9c89c0e2c203959148dde3");
    }
}
