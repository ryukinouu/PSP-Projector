//! "--log": a log file next to the settings (log.txt), replaced at every start. Each line
//! begins with the seconds since the start, as the Windows app's does.

use std::fs::File;
use std::io::Write;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::Instant;

static ON: AtomicBool = AtomicBool::new(false);
static FILE: OnceLock<(Mutex<File>, Instant)> = OnceLock::new();

/// Starts the log in `name` in the app's folder. Without a folder there is no log.
pub fn enable(name: &str) {
    let Some(dir) = crate::paths::data_dir() else { return };
    let Ok(file) = File::create(dir.join(name)) else { return };
    if FILE.set((Mutex::new(file), Instant::now())).is_ok() {
        ON.store(true, Ordering::Relaxed);
    }
}

pub fn enabled() -> bool {
    ON.load(Ordering::Relaxed)
}

pub fn write(text: std::fmt::Arguments<'_>) {
    let Some((file, start)) = FILE.get() else { return };
    let t = start.elapsed().as_millis();
    let line = format!("{:7}.{:03}  {}\n", t / 1000, t % 1000, text);
    if let Ok(mut file) = file.lock() {
        let _ = file.write_all(line.as_bytes());
    }
}

/// A line for the log, if there is one: `log!("state: {name}")`.
#[macro_export]
macro_rules! log {
    ($($arg:tt)*) => {
        if $crate::log::enabled() {
            $crate::log::write(format_args!($($arg)*));
        }
    };
}
