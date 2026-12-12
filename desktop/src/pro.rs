//! Raven Suite Pro, as PSP-Projector sees it: whether this computer's entitlement unlocks the
//! Upscaled and Pixel art pictures and frame generation.
//!
//! Raven Suite (the hub) keeps the entitlement, a note signed by Raven Suite's licence service,
//! in `Raven Suite/entitlement.json` in the settings folder (paths.rs). This module reads that
//! file and names the computer as the hub does; the check itself is the core's
//! (pc/src/core/entitlement.cpp), the one the Windows app uses. PSP-Projector never goes online
//! for it and never writes the file.

use std::ffi::CStr;
use std::sync::OnceLock;

use crate::core;

/// The licence service's public key (Ed25519). Only the service can sign.
const PUBLIC_KEY: [u8; 32] = [
    0x51, 0x98, 0x72, 0x08, 0xfe, 0x22, 0x04, 0xcf, 0x9e, 0x38, 0xab, 0x04, 0xa2, 0xed, 0xda, 0x24,
    0xd7, 0xe1, 0xdf, 0x63, 0xea, 0x1e, 0x1c, 0x25, 0x4e, 0x83, 0x72, 0x7a, 0x27, 0x28, 0xef, 0xfe,
];

const UPSCALING: &CStr = c"project.upscaling";
const FRAME_GENERATION: &CStr = c"project.frame-generation";

/// What Raven Suite Pro unlocks on this computer.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Pro {
    /// The "Upscaled" and "Pixel art" pictures.
    pub upscaling: bool,
    pub frame_generation: bool,
    /// There is an entitlement, good or not (for the message).
    pub found: bool,
    /// It was good, but the hub has not renewed it for 30 days.
    pub expired: bool,
}

/// True in a build that has the Pro features without an entitlement (the `pro-unlocked`
/// feature, for trying them; never a released version).
pub fn unlocked_build() -> bool {
    cfg!(feature = "pro-unlocked")
}

/// Reads and checks the entitlement. Cheap enough to call when a menu opens.
pub fn check() -> Pro {
    if unlocked_build() {
        return Pro { upscaling: true, frame_generation: true, found: true, expired: false };
    }
    let text = crate::paths::entitlement_file().and_then(|path| read_small(&path));
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
    check_text(text.as_deref(), machine_id(), now, &PUBLIC_KEY)
}

/// The check on the file's text, for the computer with this machine ID.
pub fn check_text(text: Option<&str>, machine_id: Option<&str>, now: i64, key: &[u8; 32]) -> Pro {
    let (Some(text), Some(machine_id)) = (text, machine_id) else { return Pro::default() };
    let checked = core::entitlement_check(text, machine_id.trim(), now, key, &[UPSCALING, FRAME_GENERATION]);
    let pro = Pro { upscaling: checked.has[0], frame_generation: checked.has[1], found: true, expired: checked.expired };
    crate::log!(
        "pro: entitlement {} ({}); upscaling {}, frame generation {}",
        if checked.good { "good" } else { "not good" },
        checked.why,
        pro.upscaling as i32,
        pro.frame_generation as i32
    );
    pro
}

/// The whole file, if it is there and small.
fn read_small(path: &std::path::Path) -> Option<String> {
    let bytes = std::fs::read(path).ok()?;
    (bytes.len() < 16384).then(|| String::from_utf8_lossy(&bytes).into_owned())
}

/// What the system calls this installation; the hub names the computer by it.
fn machine_id() -> Option<&'static str> {
    static ID: OnceLock<Option<String>> = OnceLock::new();
    ID.get_or_init(read_machine_id).as_deref()
}

/// Linux: `/etc/machine-id`, or `/var/lib/dbus/machine-id` when the first is missing or empty.
#[cfg(all(unix, not(target_os = "macos")))]
fn read_machine_id() -> Option<String> {
    let read = |path: &str| std::fs::read_to_string(path).ok();
    linux_machine_id(read("/etc/machine-id"), read("/var/lib/dbus/machine-id"))
}

#[cfg_attr(not(all(unix, not(target_os = "macos"))), allow(dead_code))]
fn linux_machine_id(etc: Option<String>, dbus: Option<String>) -> Option<String> {
    [etc, dbus].into_iter().flatten().map(|text| text.trim().to_string()).find(|id| !id.is_empty())
}

/// macOS: the platform UUID, as `ioreg -rd1 -c IOPlatformExpertDevice` prints it.
#[cfg(target_os = "macos")]
fn read_machine_id() -> Option<String> {
    let output = std::process::Command::new("/usr/sbin/ioreg").args(["-rd1", "-c", "IOPlatformExpertDevice"]).output().ok()?;
    platform_uuid_from_ioreg(&String::from_utf8_lossy(&output.stdout))
}

/// The line `"IOPlatformUUID" = "A5F4C9B2-…"` of ioreg's output.
#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
fn platform_uuid_from_ioreg(output: &str) -> Option<String> {
    output.lines().find_map(|line| {
        let rest = line.trim().strip_prefix("\"IOPlatformUUID\"")?.trim_start().strip_prefix('=')?;
        let value = rest.trim().strip_prefix('"')?.strip_suffix('"')?.trim();
        (!value.is_empty()).then(|| value.to_string())
    })
}

#[cfg(windows)]
fn read_machine_id() -> Option<String> {
    crate::win::machine_guid()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The sample of raven-suite's docs/entitlement.md: signed with the documented test key,
    /// for the documented machine GUID, issued 2026-12-09 12:00 UTC, good for 30 days. It
    /// unlocks project.upscaling, project.frame-generation and read.catalogs.
    const SAMPLE: &str = r#"{
  "payload": "eyJ2IjoxLCJ0aWVyIjoicHJvIiwiZmVhdHVyZXMiOlsicHJvamVjdC51cHNjYWxpbmciLCJwcm9qZWN0LmZyYW1lLWdlbmVyYXRpb24iLCJyZWFkLmNhdGFsb2dzIl0sImRldmljZSI6IjkyZDI2NTg2YzlmOGY5YzUzNDFmODFiZWUzMjkxNGY2IiwiaXNzdWVkIjoxNzk2ODE3NjAwLCJleHBpcmVzIjoxNzk5NDA5NjAwfQ",
  "signature": "v07jNZWeYTkVU9DpPloDjtBM2P5mkFcZktmyq82-HfwDt22A_tbSYUL5e_lwQOWCMn4FrtUPMIbDwkUd3gO-AA"
}"#;
    const SAMPLE_KEY_HEX: &str = "ea4a6c63e29c520abef5507b132ec5f9954776aebebe7b92421eea691446d22c";
    const SAMPLE_MACHINE: &str = "6F9619FF-8B86-D011-B42D-00C04FC964FF";
    const NOW: i64 = 1_796_817_600;

    fn sample_key() -> [u8; 32] {
        let mut k = [0u8; 32];
        for (i, b) in k.iter_mut().enumerate() {
            *b = u8::from_str_radix(&SAMPLE_KEY_HEX[i * 2..i * 2 + 2], 16).unwrap();
        }
        k
    }

    #[test]
    fn the_documented_sample_unlocks_both_features_with_the_test_key_only() {
        let pro = check_text(Some(SAMPLE), Some(SAMPLE_MACHINE), NOW, &sample_key());
        assert_eq!(pro, Pro { upscaling: true, frame_generation: true, found: true, expired: false });
        // The machine ID as a file gives it: in any capitals, with a line break.
        let pro = check_text(Some(SAMPLE), Some("6f9619ff-8b86-d011-b42d-00c04fc964ff\n"), NOW, &sample_key());
        assert!(pro.upscaling && pro.frame_generation);
        // Not with the real key, not on another computer, not after 30 days.
        let locked = Pro { found: true, ..Pro::default() };
        assert_eq!(check_text(Some(SAMPLE), Some(SAMPLE_MACHINE), NOW, &PUBLIC_KEY), locked);
        assert_eq!(check_text(Some(SAMPLE), Some("b08dfa6083e7567a1921a715000001fb"), NOW, &sample_key()), locked);
        let late = check_text(Some(SAMPLE), Some(SAMPLE_MACHINE), 1_799_409_600, &sample_key());
        assert_eq!(late, Pro { expired: true, ..locked });
        assert_eq!(check_text(Some("{}"), Some(SAMPLE_MACHINE), NOW, &sample_key()), locked);
    }

    #[test]
    fn without_a_file_or_a_machine_id_there_is_no_pro() {
        assert_eq!(check_text(None, Some(SAMPLE_MACHINE), NOW, &sample_key()), Pro::default());
        assert_eq!(check_text(Some(SAMPLE), None, NOW, &sample_key()), Pro::default());
    }

    #[test]
    fn the_built_in_key_is_the_licence_services() {
        let hex: String = PUBLIC_KEY.iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(hex, "51987208fe2204cf9e38ab04a2edda24d7e1df63ea1e1c254e83727a2728effe");
    }

    #[test]
    fn the_machine_id_is_read_as_the_hub_reads_it() {
        let id = |etc: Option<&str>, dbus: Option<&str>| linux_machine_id(etc.map(String::from), dbus.map(String::from));
        assert_eq!(id(Some("b08dfa6083e7567a1921a715000001fb\n"), Some("other")).as_deref(), Some("b08dfa6083e7567a1921a715000001fb"));
        assert_eq!(id(None, Some("dbus-id\n")).as_deref(), Some("dbus-id"));
        assert_eq!(id(Some("\n"), Some("dbus-id")).as_deref(), Some("dbus-id"));
        assert_eq!(id(Some(""), None), None);

        let output = r#"+-o J314sAP  <class IOPlatformExpertDevice, id 0x100000202, registered, matched, active, busy 0 (0 ms), retain 39>
    {
      "IOPlatformSerialNumber" = "XXXXXXXXXX"
      "IOPlatformUUID" = "A5F4C9B2-3D6E-4F70-8A12-B3C4D5E6F708"
      "model" = <"MacBookPro18,3">
    }
"#;
        assert_eq!(platform_uuid_from_ioreg(output).as_deref(), Some("A5F4C9B2-3D6E-4F70-8A12-B3C4D5E6F708"));
        assert_eq!(platform_uuid_from_ioreg("no such line"), None);
        assert_eq!(platform_uuid_from_ioreg(r#"  "IOPlatformUUID" = """#), None);
    }

    #[test]
    fn this_computer_has_a_machine_id() {
        // Not in a container without one; where there is one, it names a device.
        if let Some(id) = machine_id() {
            assert_eq!(core::device_id(id.trim()).len(), 32);
        }
    }
}
