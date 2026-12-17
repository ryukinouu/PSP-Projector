//! The app's core, which is the Windows app's own C++ (pc/src/core), through the plain C
//! interface in native/ppj_c.h: the packets from the PSP, the frames, automatic smoothness,
//! the sound and the note of the running game for Raven Suite. build.rs compiles it into this
//! program. The types here own what the C side makes and free it again.

use std::ffi::{c_char, c_int, c_void, CStr};
use std::marker::PhantomData;
use std::path::Path;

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
    /// The game that is running, for `game_id`: 0 if the plugin does not know it.
    pub game_prefix: u32,
    pub game_number: u32,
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
struct CMixer(u8);
#[repr(C)]
struct CPresence(u8);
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

    fn ppj_c_mixer_new() -> *mut CMixer;
    fn ppj_c_mixer_free(m: *mut CMixer);
    fn ppj_c_mixer_rate() -> c_int;
    fn ppj_c_mixer_reset(m: *mut CMixer);
    fn ppj_c_mixer_set_target_ms(m: *mut CMixer, ms: c_int);
    fn ppj_c_mixer_push(m: *mut CMixer, rec: *const c_void, samples: *const u8);
    fn ppj_c_mixer_render(m: *mut CMixer, out: *mut f32, frames: usize, volume: f32);
    fn ppj_c_mixer_stats_get(m: *mut CMixer, out: *mut MixerStats);

    fn ppj_c_game_id(game_prefix: u32, game_number: u32, out: *mut c_char) -> c_int;
    fn ppj_c_presence_new(hub_dir: *const c_char) -> *mut CPresence;
    fn ppj_c_presence_free(p: *mut CPresence);
    fn ppj_c_presence_report(p: *mut CPresence, game_prefix: u32, game_number: u32, now: i64) -> c_int;
    fn ppj_c_presence_clear(p: *mut CPresence) -> c_int;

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

// ---- the running game, for Raven Suite --------------------------------------------------------

/// The product code of the game an INFO names, "ULUS10391"; None if it names none.
pub fn game_id(info: &Info) -> Option<String> {
    let mut out = [0 as c_char; 10];
    // SAFETY: `out` has the 10 bytes the function writes, the last one 0.
    unsafe {
        let known = ppj_c_game_id(info.game_prefix, info.game_number, out.as_mut_ptr()) != 0;
        known.then(|| CStr::from_ptr(out.as_ptr()).to_string_lossy().into_owned())
    }
}

/// The note of the running game in Raven Suite's own folder (core/presence.h): there while a
/// PSP with a game is connected.
pub struct Presence(*mut CPresence);

impl Presence {
    /// `hub_dir` is Raven Suite's own folder, the one with entitlement.json. With None, or a
    /// folder that is not there, nothing is ever written.
    pub fn new(hub_dir: Option<&Path>) -> Presence {
        // A folder whose name is not UTF-8 counts as none.
        let dir = hub_dir.and_then(Path::to_str).and_then(|d| std::ffi::CString::new(d).ok()).unwrap_or_default();
        // SAFETY: the string ends in 0 and is copied; makes a new object, freed in Drop.
        Presence(unsafe { ppj_c_presence_new(dir.as_ptr()) })
    }
    /// What an INFO says of the game, at the time `now` (Unix seconds). False if the file
    /// could not be written or removed.
    pub fn report(&mut self, info: &Info, now: i64) -> bool {
        // SAFETY: `self.0` is the object made in `new`.
        unsafe { ppj_c_presence_report(self.0, info.game_prefix, info.game_number, now) != 0 }
    }
    /// No PSP is connected: the file goes. False if it could not be removed.
    pub fn clear(&mut self) -> bool {
        // SAFETY: as in `report`.
        unsafe { ppj_c_presence_clear(self.0) != 0 }
    }
}

impl Drop for Presence {
    fn drop(&mut self) {
        // SAFETY: made in `new`, freed once.
        unsafe { ppj_c_presence_free(self.0) }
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
        // 1.1, or 1.2 where PPJ_GAME_REPORT is on (protocol/pspprojector_proto.h).
        assert!(p.proto_version >= 1 && (p.plugin_version == 0x0101 || p.plugin_version == 0x0102));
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

    /// An INFO packet whose last 8 bytes, the game, are `game`.
    fn info_packet(seq: u32, game: &[u8; 8]) -> Vec<u8> {
        let mut packet = Vec::new();
        packet.extend_from_slice(b"SPSP");
        packet.extend_from_slice(&[1, 0, 0, 0]); // INFO, no filler
        packet.extend_from_slice(&40u32.to_le_bytes());
        packet.extend_from_slice(&seq.to_le_bytes());
        packet.extend_from_slice(&(protocol().proto_version as u16).to_le_bytes());
        packet.extend_from_slice(&(protocol().plugin_version as u16).to_le_bytes());
        packet.extend_from_slice(&[0; 28]);
        packet.extend_from_slice(game);
        packet
    }

    #[test]
    fn the_running_game_comes_through_and_is_noted_for_the_hub() {
        let mut parser = Parser::new();
        let mut seen = Seen::default();
        parser.feed(&info_packet(0, b"ULUS\x97\x28\0\0"), &mut seen); // 10391 = 0x2897
        parser.feed(&info_packet(1, &[0; 8]), &mut seen); // a plugin before 1.2, or no game
        parser.feed(&info_packet(2, b"ulus\x97\x28\0\0"), &mut seen);
        assert_eq!(seen.infos.len(), 3);
        let (game, none) = (seen.infos[0], seen.infos[1]);
        assert_eq!((game.proto_version, game.game_prefix, game.game_number), (protocol().proto_version, 0x5355_4C55, 10391));
        assert_eq!(game_id(&game).as_deref(), Some("ULUS10391"));
        assert_eq!((game_id(&none), game_id(&seen.infos[2])), (None, None));

        // Without the hub's folder nothing is made.
        let root = crate::testkit::scratch("presence");
        let hub = root.join("Raven Suite");
        let file = hub.join("presence").join("project.json");
        assert!(Presence::new(Some(&hub)).report(&game, 1_797_200_000) && !hub.exists());
        assert!(Presence::new(None).report(&game, 1_797_200_000));

        std::fs::create_dir(&hub).unwrap();
        let mut presence = Presence::new(Some(&hub));
        assert!(presence.clear() && presence.report(&game, 1_797_200_000));
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "{ \"v\": 1, \"id\": \"ULUS10391\", \"title\": null, \"since\": 1797200000 }\n");
        assert!(!hub.join("presence").join("project.json.tmp").exists());
        // No game, and the file goes; the same game again keeps its time.
        assert!(presence.report(&none, 1_797_200_600) && !file.exists());
        assert!(presence.report(&game, 1_797_200_700));
        assert!(std::fs::read_to_string(&file).unwrap().contains("\"since\": 1797200000 "));
        assert!(presence.clear() && !file.exists());
        let _ = std::fs::remove_dir_all(&root);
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
}
