//! Plays the mixer's output on the system's default sound device (through cpal: ALSA, which
//! PipeWire and PulseAudio stand behind, on Linux; CoreAudio on macOS). Follows the default
//! device when the user changes it and recovers when a device disappears.
//!
//! The mixer makes 44.1 kHz stereo, as the PSP does. The device is opened as the system has
//! it set up (its rate is not changed for everything else that plays); where that is another
//! rate, the sound is brought to it here.

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::Duration;

use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use cpal::{FromSample, SampleFormat, SizedSample};

use crate::core::Mixer;

struct Shared {
    mixer: Arc<Mixer>,
    /// 0..1, as the bits of an f32.
    volume: AtomicU32,
    muted: AtomicBool,
    quit: AtomicBool,
    /// The stream said its device is gone or changed: open again.
    broken: AtomicBool,
    device_ok: AtomicBool,
}

pub struct Sound {
    shared: Arc<Shared>,
    thread: Option<JoinHandle<()>>,
}

impl Sound {
    pub fn start(mixer: Arc<Mixer>) -> Sound {
        let shared = Arc::new(Shared {
            mixer,
            volume: AtomicU32::new(1.0f32.to_bits()),
            muted: AtomicBool::new(false),
            quit: AtomicBool::new(false),
            broken: AtomicBool::new(false),
            device_ok: AtomicBool::new(false),
        });
        let for_thread = shared.clone();
        let thread = std::thread::Builder::new().name("sound".into()).spawn(move || run(for_thread)).ok();
        Sound { shared, thread }
    }

    /// 0..1
    pub fn set_volume(&self, volume: f32) {
        self.shared.volume.store(volume.clamp(0.0, 1.0).to_bits(), Ordering::Relaxed);
    }

    pub fn set_muted(&self, muted: bool) {
        self.shared.muted.store(muted, Ordering::Relaxed);
    }

    pub fn device_ok(&self) -> bool {
        self.shared.device_ok.load(Ordering::Relaxed)
    }
}

impl Drop for Sound {
    fn drop(&mut self) {
        self.shared.quit.store(true, Ordering::SeqCst);
        if let Some(thread) = self.thread.take() {
            thread.thread().unpark();
            let _ = thread.join();
        }
    }
}

/// The sound's thread: it owns the stream (which may not leave the thread that made it) and
/// looks every two seconds whether the default device is still the one that is open.
fn run(shared: Arc<Shared>) {
    #[cfg(target_os = "linux")]
    quiet_alsa();
    let host = cpal::default_host();
    let mut open: Option<(cpal::Stream, Option<cpal::DeviceId>)> = None;
    let mut said_none = false;
    while !shared.quit.load(Ordering::SeqCst) {
        let device = host.default_output_device();
        let id = device.as_ref().and_then(|d| d.id().ok());
        let stale = match &open {
            None => true,
            Some((_, open_id)) => shared.broken.swap(false, Ordering::SeqCst) || device.is_none() || (id.is_some() && *open_id != id),
        };
        if stale {
            // The old stream goes before the new one is made.
            open = None;
            shared.device_ok.store(false, Ordering::Relaxed);
            match device.as_ref().map(|device| start_stream(device, &shared)) {
                Some(Ok(stream)) => {
                    open = Some((stream, id));
                    shared.device_ok.store(true, Ordering::Relaxed);
                    said_none = false;
                }
                Some(Err(why)) => {
                    if !said_none {
                        crate::log!("sound: the device could not be opened: {why}");
                        said_none = true;
                    }
                }
                None => {
                    if !said_none {
                        crate::log!("sound: no output device");
                        said_none = true;
                    }
                }
            }
        }
        // With no device, try again every second.
        std::thread::park_timeout(Duration::from_millis(if open.is_some() { 2000 } else { 1000 }));
    }
}

/// alsa-lib writes every failure to the terminal by itself, and a computer with no sound
/// device has one each second, of sixteen lines. On this thread they are dropped: the log says
/// once that there is no device.
#[cfg(target_os = "linux")]
fn quiet_alsa() {
    use std::ffi::{c_char, c_int, c_void};
    type Handler = unsafe extern "C" fn(*const c_char, c_int, *const c_char, c_int, *const c_char, *mut c_void);
    extern "C" {
        /// alsa-lib's, for the calling thread; the last argument is C's list of what `fmt` names.
        fn snd_lib_error_set_local(handler: Option<Handler>) -> Option<Handler>;
    }
    unsafe extern "C" fn drop_it(_: *const c_char, _: c_int, _: *const c_char, _: c_int, _: *const c_char, _: *mut c_void) {}
    // SAFETY: the handler has the arguments alsa-lib calls it with, and reads none of them.
    unsafe {
        snd_lib_error_set_local(Some(drop_it));
    }
}

fn start_stream(device: &cpal::Device, shared: &Arc<Shared>) -> Result<cpal::Stream, String> {
    let supported = device.default_output_config().map_err(|e| e.to_string())?;
    let name = device.description().map(|d| d.name().to_string()).unwrap_or_else(|_| "?".into());
    let format = supported.sample_format();
    let mut config = supported.config();
    // About 10 ms at a time where the device lets the size be chosen, so the sound is not held
    // back longer than it has to be; else what the device does by itself.
    let wanted = match *supported.buffer_size() {
        cpal::SupportedBufferSize::Range { min, max } if min <= max => Some((config.sample_rate / 100).clamp(min, max)),
        _ => None,
    };
    let mut sizes = vec![cpal::BufferSize::Default];
    if let Some(frames) = wanted {
        sizes.insert(0, cpal::BufferSize::Fixed(frames));
    }
    let mut last = String::new();
    for size in sizes {
        config.buffer_size = size;
        let made = match format {
            SampleFormat::F32 => build::<f32>(device, config, shared),
            SampleFormat::I16 => build::<i16>(device, config, shared),
            SampleFormat::I32 => build::<i32>(device, config, shared),
            SampleFormat::U16 => build::<u16>(device, config, shared),
            SampleFormat::I8 => build::<i8>(device, config, shared),
            SampleFormat::U8 => build::<u8>(device, config, shared),
            SampleFormat::F64 => build::<f64>(device, config, shared),
            other => Err(format!("its samples are {other}, which this app does not make")),
        };
        match made.and_then(|stream| stream.play().map(|()| stream).map_err(|e| e.to_string())) {
            Ok(stream) => {
                crate::log!("sound: {name}, {} Hz, {} channels, {format}, {size:?}", config.sample_rate, config.channels);
                return Ok(stream);
            }
            Err(why) => last = why,
        }
    }
    Err(last)
}

fn build<T: SizedSample + FromSample<f32>>(device: &cpal::Device, config: cpal::StreamConfig, shared: &Arc<Shared>) -> Result<cpal::Stream, String> {
    let channels = usize::from(config.channels.max(1));
    let mut rate = Rate::new(config.sample_rate);
    let (for_data, for_errors) = (shared.clone(), shared.clone());
    device
        .build_output_stream(
            config,
            move |out: &mut [T], _: &cpal::OutputCallbackInfo| {
                let volume = if for_data.muted.load(Ordering::Relaxed) { 0.0 } else { f32::from_bits(for_data.volume.load(Ordering::Relaxed)) };
                let stereo = rate.fill(out.len() / channels, |into| for_data.mixer.render(into, volume));
                for (frame, lr) in out.chunks_exact_mut(channels).zip(stereo.chunks_exact(2)) {
                    match frame {
                        [mono] => *mono = T::from_sample((lr[0] + lr[1]) * 0.5),
                        [left, right, rest @ ..] => {
                            *left = T::from_sample(lr[0]);
                            *right = T::from_sample(lr[1]);
                            rest.fill(T::EQUILIBRIUM);
                        }
                        [] => {}
                    }
                }
            },
            move |error: cpal::Error| {
                use cpal::ErrorKind::{DeviceChanged, DeviceNotAvailable, StreamInvalidated};
                if matches!(error.kind(), DeviceChanged | DeviceNotAvailable | StreamInvalidated) {
                    crate::log!("sound: {error}: opening the device again");
                    for_errors.broken.store(true, Ordering::SeqCst);
                }
            },
            None,
        )
        .map_err(|e| e.to_string())
}

/// Brings the mixer's 44.1 kHz to the device's rate: every output frame is read off a smooth
/// curve through the four mixer frames around its place in time (the same curve the mixer
/// itself uses to follow the PSP's clock).
pub struct Rate {
    /// Mixer frames for one device frame.
    step: f64,
    /// Where the next output frame lies between `last[1]` and `last[2]`, 0..1.
    pos: f64,
    last: [[f32; 2]; 4],
    input: Vec<f32>,
    out: Vec<f32>,
}

fn hermite(a: f32, b: f32, c: f32, d: f32, t: f32) -> f32 {
    let c0 = b;
    let c1 = 0.5 * (c - a);
    let c2 = a - 2.5 * b + 2.0 * c - 0.5 * d;
    let c3 = 0.5 * (d - a) + 1.5 * (b - c);
    ((c3 * t + c2) * t + c1) * t + c0
}

impl Rate {
    pub fn new(device_rate: u32) -> Rate {
        Rate { step: f64::from(Mixer::rate()) / f64::from(device_rate.max(1)), pos: 0.0, last: [[0.0; 2]; 4], input: Vec::new(), out: Vec::new() }
    }

    /// `frames` stereo frames at the device's rate; `render` fills what it is handed with the
    /// mixer's next frames.
    pub fn fill(&mut self, frames: usize, render: impl FnOnce(&mut [f32])) -> &[f32] {
        self.out.clear();
        self.out.resize(frames * 2, 0.0);
        if self.step == 1.0 {
            render(&mut self.out);
            return &self.out;
        }
        // The mixer frames this many device frames step over.
        let need = (self.pos + frames as f64 * self.step).floor() as usize;
        self.input.clear();
        self.input.resize(need * 2, 0.0);
        render(&mut self.input);
        let mut taken = 0;
        for frame in self.out.chunks_exact_mut(2) {
            self.pos += self.step;
            while self.pos >= 1.0 {
                self.pos -= 1.0;
                self.last.rotate_left(1);
                // (Rounding may ask for one more than was fetched: the last one again.)
                self.last[3] = if taken < need { [self.input[taken * 2], self.input[taken * 2 + 1]] } else { self.last[2] };
                taken += 1;
            }
            let t = self.pos as f32;
            let l = &self.last;
            frame[0] = hermite(l[0][0], l[1][0], l[2][0], l[3][0], t).clamp(-1.0, 1.0);
            frame[1] = hermite(l[0][1], l[1][1], l[2][1], l[3][1], t).clamp(-1.0, 1.0);
        }
        &self.out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A 1 kHz tone at 44.1 kHz, as the mixer would hand it over.
    fn tone(n: &mut u64) -> impl FnMut(&mut [f32]) + '_ {
        move |into: &mut [f32]| {
            for frame in into.chunks_exact_mut(2) {
                let v = (*n as f64 * 1000.0 * std::f64::consts::TAU / 44100.0).sin() as f32 * 0.5;
                frame[0] = v;
                frame[1] = -v;
                *n += 1;
            }
        }
    }

    #[test]
    fn at_the_mixers_own_rate_nothing_is_changed() {
        let mut n = 0;
        let mut rate = Rate::new(44100);
        let got = rate.fill(441, tone(&mut n)).to_vec();
        assert_eq!(n, 441);
        let mut again = 0;
        let mut expected = vec![0.0f32; 882];
        tone(&mut again)(&mut expected);
        assert_eq!(got, expected);
    }

    #[test]
    fn a_tone_keeps_its_pitch_and_size_at_48_khz() {
        let mut n = 0;
        let mut rate = Rate::new(48000);
        let mut out = Vec::new();
        // A second of it, 10 ms at a time as a device asks for it.
        for _ in 0..100 {
            out.extend_from_slice(rate.fill(480, tone(&mut n)));
        }
        assert_eq!(out.len(), 96000);
        assert!((44099..=44101).contains(&n), "a second of the device took {n} mixer frames");
        // 1000 cycles in the second: the left channel crosses zero upwards 1000 times.
        let left: Vec<f32> = out.chunks_exact(2).map(|f| f[0]).collect();
        let ups = left.windows(2).filter(|w| w[0] < 0.0 && w[1] >= 0.0).count();
        assert!((999..=1001).contains(&ups), "{ups} cycles");
        let peak = left[4800..].iter().fold(0.0f32, |m, v| m.max(v.abs()));
        assert!((0.49..=0.51).contains(&peak), "peak {peak}");
        // The right channel is the left one upside down.
        assert!(out.chunks_exact(2).all(|f| (f[0] + f[1]).abs() < 1e-6));
    }

    #[test]
    fn a_slower_device_takes_more_of_the_mixer_each_time() {
        let mut n = 0;
        let mut rate = Rate::new(22050);
        let out = rate.fill(100, tone(&mut n)).to_vec();
        assert_eq!((out.len(), n), (200, 200));
    }
}
