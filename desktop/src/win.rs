//! Windows, for running this program there while working on it (the Windows app is pc/): the
//! machine's name for Raven Suite Pro, and the removable drives.

use std::path::PathBuf;

use windows_sys::Win32::Storage::FileSystem::{GetDriveTypeW, GetLogicalDrives};
use windows_sys::Win32::System::Registry::{RegGetValueW, HKEY_LOCAL_MACHINE, RRF_RT_REG_SZ, RRF_SUBKEY_WOW6464KEY};

const DRIVE_REMOVABLE: u32 = 2;

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

/// `MachineGuid`, which the hub names this computer by.
#[cfg_attr(not(feature = "pro"), allow(dead_code))] // the Pro version names the computer by it
pub fn machine_guid() -> Option<String> {
    let mut buf = [0u16; 128];
    let mut size = std::mem::size_of_val(&buf) as u32;
    let (key, value) = (wide(r"SOFTWARE\Microsoft\Cryptography"), wide("MachineGuid"));
    // SAFETY: the strings end in 0; `buf` is writable for `size` bytes, and RegGetValueW ends
    // the REG_SZ data it puts there with a 0.
    let status = unsafe { RegGetValueW(HKEY_LOCAL_MACHINE, key.as_ptr(), value.as_ptr(), RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, std::ptr::null_mut(), buf.as_mut_ptr().cast(), &mut size) };
    let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    let guid = String::from_utf16_lossy(&buf[..end]);
    (status == 0 && !guid.trim().is_empty()).then_some(guid)
}

/// The removable drives, as `E:\`.
pub fn removable_drives() -> Vec<PathBuf> {
    // SAFETY: returns a bit for each drive letter.
    let mask = unsafe { GetLogicalDrives() };
    (0..26u8)
        .filter(|i| mask & (1 << i) != 0)
        .map(|i| format!("{}:\\", (b'A' + i) as char))
        // SAFETY: the string ends in 0.
        .filter(|root| unsafe { GetDriveTypeW(wide(root).as_ptr()) } == DRIVE_REMOVABLE)
        .map(PathBuf::from)
        .collect()
}

/// The time of day here.
pub fn local_time() -> crate::screenshot::Local {
    use windows_sys::Win32::System::SystemInformation::GetLocalTime;
    // SAFETY: GetLocalTime fills the struct it is handed.
    let t = unsafe {
        let mut t = std::mem::zeroed();
        GetLocalTime(&mut t);
        t
    };
    crate::screenshot::Local {
        year: i32::from(t.wYear),
        month: u32::from(t.wMonth),
        day: u32::from(t.wDay),
        hour: u32::from(t.wHour),
        minute: u32::from(t.wMinute),
        second: u32::from(t.wSecond),
        milli: u32::from(t.wMilliseconds),
    }
}
