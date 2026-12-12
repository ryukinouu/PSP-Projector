//! Screenshots: the frame as the PSP sent it (480 x 272), as a PNG file in the Pictures
//! folder or as a picture on the clipboard.

use std::io::Write;
use std::path::{Path, PathBuf};

/// The time of day here, for a file's name.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Local {
    pub year: i32,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
    pub milli: u32,
}

#[cfg(unix)]
pub fn local_time() -> Local {
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    let secs = now.as_secs() as libc::time_t;
    // SAFETY: localtime_r fills the struct it is handed and keeps nothing.
    let tm = unsafe {
        let mut tm: libc::tm = std::mem::zeroed();
        libc::localtime_r(&secs, &mut tm);
        tm
    };
    Local {
        year: tm.tm_year + 1900,
        month: (tm.tm_mon + 1) as u32,
        day: tm.tm_mday as u32,
        hour: tm.tm_hour as u32,
        minute: tm.tm_min as u32,
        second: tm.tm_sec as u32,
        milli: now.subsec_millis(),
    }
}

#[cfg(windows)]
pub fn local_time() -> Local {
    crate::win::local_time()
}

/// "PSP 2026-12-11 16.03.59.120.png": sorts by time, and no two in a second have one name.
pub fn file_name(t: &Local) -> String {
    format!("PSP {:04}-{:02}-{:02} {:02}.{:02}.{:02}.{:03}.png", t.year, t.month, t.day, t.hour, t.minute, t.second, t.milli)
}

/// Writes the frame into `dir`. An older file is never replaced.
pub fn save_in(dir: &Path, pixels: &[u32], w: usize, h: usize, at: &Local) -> Option<PathBuf> {
    let png = crate::core::png_encode(pixels, w, h);
    if png.is_empty() {
        return None;
    }
    let path = dir.join(file_name(at));
    let mut file = std::fs::OpenOptions::new().write(true).create_new(true).open(&path).ok()?;
    file.write_all(&png).ok()?;
    Some(path)
}

/// The frame as the clipboard takes it: red, green, blue, alpha.
pub fn rgba(pixels: &[u32]) -> Vec<u8> {
    pixels.iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8, 0xFF]).collect()
}

/// Puts the frame on the clipboard. The clipboard is kept by the caller for as long as the app
/// runs: on Linux what was copied is handed out by the program that copied it.
pub fn copy(clipboard: &mut Option<arboard::Clipboard>, pixels: &[u32], w: usize, h: usize) -> bool {
    if clipboard.is_none() {
        *clipboard = arboard::Clipboard::new().map_err(|e| crate::log!("clipboard: {e}")).ok();
    }
    let Some(board) = clipboard.as_mut() else { return false };
    let image = arboard::ImageData { width: w, height: h, bytes: rgba(&pixels[..w * h]).into() };
    board.set_image(image).map_err(|e| crate::log!("clipboard: {e}")).is_ok()
}

/// Shows a folder in the system's file manager.
pub fn open_folder(dir: &Path) {
    let program = if cfg!(target_os = "macos") {
        "open"
    } else if cfg!(windows) {
        "explorer"
    } else {
        "xdg-open"
    };
    use std::process::Stdio;
    match std::process::Command::new(program).arg(dir).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).spawn() {
        // Waited for on a thread of its own, so that nothing of it is left behind.
        Ok(mut child) => {
            let _ = std::thread::Builder::new().name("open".into()).spawn(move || {
                let _ = child.wait();
            });
        }
        Err(e) => crate::log!("{program} {}: {e}", dir.display()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_screenshot_is_a_png_file_named_after_the_time() {
        let dir = crate::testkit::scratch("shots");
        let at = Local { year: 2026, month: 12, day: 11, hour: 6, minute: 3, second: 59, milli: 7 };
        assert_eq!(file_name(&at), "PSP 2026-12-11 06.03.59.007.png");
        let pixels: Vec<u32> = (0..480 * 272).map(|i| 0xFF00_0000 | i as u32).collect();
        let path = save_in(&dir, &pixels, 480, 272, &at).expect("saved");
        assert_eq!(path, dir.join("PSP 2026-12-11 06.03.59.007.png"));
        let bytes = std::fs::read(&path).unwrap();
        assert_eq!(&bytes[..8], b"\x89PNG\r\n\x1a\n");
        // The same moment again: the first file stays as it is.
        assert!(save_in(&dir, &pixels[..4], 2, 2, &at).is_none());
        assert_eq!(std::fs::read(&path).unwrap(), bytes);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn the_time_here_is_a_time() {
        let t = local_time();
        assert!(t.year >= 2026 && (1..=12).contains(&t.month) && (1..=31).contains(&t.day));
        assert!(t.hour < 24 && t.minute < 60 && t.second < 61 && t.milli < 1000);
    }

    #[test]
    fn the_clipboard_gets_red_green_blue() {
        assert_eq!(rgba(&[0xFF11_2233, 0x0044_5566]), [0x11, 0x22, 0x33, 0xFF, 0x44, 0x55, 0x66, 0xFF]);
    }
}
