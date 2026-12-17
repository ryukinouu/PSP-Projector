//! User settings, kept in settings.ini in the app's folder (paths.rs): the same section, keys
//! and ranges as the Windows app's file.

use std::path::PathBuf;

use crate::session::StreamOptions;

const SECTION: &str = "PSP-Projector";
/// A window position that was never saved (the Windows app writes the same number).
pub const NO_POSITION: i32 = i32::MIN;

#[derive(Debug, Clone, PartialEq)]
pub struct Settings {
    pub stream: StreamOptions,
    /// 0..100
    pub volume: i32,
    pub muted: bool,
    /// Crisp pixels instead of smooth blur.
    pub sharp: bool,
    /// Only enlarge by whole factors.
    pub whole_number: bool,
    /// Raven Suite Pro; without it the two stay as set and do nothing.
    /// 0 as `sharp` says, 1 upscaled, 2 pixel art.
    pub upscale: i32,
    /// Pictures made between the frames.
    pub frame_gen: bool,
    pub always_on_top: bool,
    pub show_stats: bool,
    pub audio_delay_ms: i32,
    pub win_x: i32,
    pub win_y: i32,
    /// The picture area's size in pixels; 0 = default.
    pub win_w: i32,
    pub win_h: i32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            stream: StreamOptions::default(),
            volume: 100,
            muted: false,
            sharp: true,
            whole_number: false,
            upscale: 0,
            frame_gen: false,
            always_on_top: false,
            show_stats: false,
            audio_delay_ms: 40,
            win_x: NO_POSITION,
            win_y: NO_POSITION,
            win_w: 0,
            win_h: 0,
        }
    }
}

impl Settings {
    fn path() -> Option<PathBuf> {
        Some(crate::paths::data_dir()?.join("settings.ini"))
    }

    pub fn load() -> Settings {
        let text = Settings::path().and_then(|p| std::fs::read(p).ok()).unwrap_or_default();
        Settings::from_text(&String::from_utf8_lossy(&text))
    }

    pub fn save(&self) {
        let Some(path) = Settings::path() else { return };
        // Through a second file, so that a failure never leaves half a file behind.
        let tmp = path.with_extension("ini.tmp");
        if std::fs::write(&tmp, self.to_text()).is_ok() && std::fs::rename(&tmp, &path).is_err() {
            let _ = std::fs::remove_file(&tmp);
        }
    }

    /// Every value is range-checked: the file may be hand-edited or stale.
    pub fn from_text(text: &str) -> Settings {
        let mut ours = false;
        let mut values: Vec<(String, i32)> = Vec::new();
        for line in text.lines() {
            let line = line.trim().trim_start_matches('\u{feff}');
            if let Some(section) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
                ours = section.trim().eq_ignore_ascii_case(SECTION);
            } else if ours {
                if let Some((key, value)) = line.split_once('=') {
                    if let Ok(value) = value.trim().parse::<i32>() {
                        values.push((key.trim().to_ascii_lowercase(), value));
                    }
                }
            }
        }
        let get = |key: &str, default: i32| values.iter().rev().find(|(k, _)| *k == key.to_ascii_lowercase()).map_or(default, |(_, v)| *v);
        let flag = |key: &str, default: bool| get(key, default as i32) != 0;
        let d = Settings::default();
        Settings {
            stream: StreamOptions {
                fps_div: get("FpsDivisor", d.stream.fps_div).clamp(1, 4),
                full_color: flag("FullColor", d.stream.full_color),
                priority: get("Priority", d.stream.priority).clamp(0, 3),
                use_game_memory: flag("UseGameMemory", d.stream.use_game_memory),
                ..d.stream
            },
            volume: get("Volume", d.volume).clamp(0, 100),
            muted: flag("Muted", d.muted),
            sharp: flag("Sharp", d.sharp),
            whole_number: flag("WholeNumber", d.whole_number),
            upscale: get("Upscale", d.upscale).clamp(0, 2),
            frame_gen: flag("FrameGeneration", d.frame_gen),
            always_on_top: flag("AlwaysOnTop", d.always_on_top),
            show_stats: flag("ShowStats", d.show_stats),
            audio_delay_ms: get("AudioDelayMs", d.audio_delay_ms).clamp(10, 300),
            win_x: get("WindowX", d.win_x),
            win_y: get("WindowY", d.win_y),
            win_w: get("WindowW", d.win_w).clamp(0, 16384),
            win_h: get("WindowH", d.win_h).clamp(0, 16384),
        }
    }

    pub fn to_text(&self) -> String {
        let values = [
            ("FpsDivisor", self.stream.fps_div),
            ("FullColor", self.stream.full_color as i32),
            ("Priority", self.stream.priority),
            ("UseGameMemory", self.stream.use_game_memory as i32),
            ("Volume", self.volume),
            ("Muted", self.muted as i32),
            ("Sharp", self.sharp as i32),
            ("WholeNumber", self.whole_number as i32),
            ("Upscale", self.upscale),
            ("FrameGeneration", self.frame_gen as i32),
            ("AlwaysOnTop", self.always_on_top as i32),
            ("ShowStats", self.show_stats as i32),
            ("AudioDelayMs", self.audio_delay_ms),
            ("WindowX", self.win_x),
            ("WindowY", self.win_y),
            ("WindowW", self.win_w),
            ("WindowH", self.win_h),
        ];
        let mut text = format!("[{SECTION}]\n");
        for (key, value) in values {
            text.push_str(&format!("{key}={value}\n"));
        }
        text
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_is_saved_is_read_back() {
        let mut s = Settings::default();
        assert_eq!(Settings::from_text(&s.to_text()), s);
        s.stream.fps_div = 1;
        s.stream.full_color = true;
        s.stream.priority = 3;
        s.volume = 35;
        s.muted = true;
        s.sharp = false;
        s.upscale = 2;
        s.frame_gen = true;
        s.audio_delay_ms = 100;
        s.win_x = -40;
        s.win_y = 12;
        s.win_w = 1440;
        s.win_h = 816;
        assert_eq!(Settings::from_text(&s.to_text()), s);
    }

    #[test]
    fn the_windows_apps_file_is_read_and_bad_values_are_put_right() {
        // As Windows writes it: CRLF, in any order, other sections around it.
        let text = "[Other]\r\nVolume=3\r\n[psp-projector]\r\nfpsdivisor=9\r\nVolume=250\r\nSharp=0\r\nUpscale=-1\r\n\
                    AudioDelayMs=5\r\nPriority=two\r\nWindowX=-2147483648\r\nWindowW=99999\r\nMuted=7\r\n[Last]\r\nMuted=0\r\n";
        let s = Settings::from_text(text);
        assert_eq!(s.stream.fps_div, 4);
        assert_eq!(s.volume, 100);
        assert!(!s.sharp && s.muted);
        assert_eq!(s.upscale, 0);
        assert_eq!(s.audio_delay_ms, 10);
        assert_eq!(s.stream.priority, 0, "not a number: the default");
        assert_eq!(s.win_x, NO_POSITION);
        assert_eq!(s.win_w, 16384);
        // What is not saved keeps its default.
        assert!(s.stream.cached_read && !s.stream.compare_reads);
        assert_eq!(Settings::from_text(""), Settings::default());
    }
}
