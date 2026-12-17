//! Linux: an ordinary user may not open the PSP's USB device. One udev rules file allows it for
//! the person at the computer; it is shared with PSP-Connect and PSP-Controller, which write
//! the same file. When the PSP is on the cable and opening it is refused, the window offers one
//! action that installs the file with one password prompt (pkexec), has udev read it and apply
//! it to the PSP that is there.
//!
//! macOS needs no driver and no rule; Windows has the Windows app.

/// Where the rules file goes.
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub const RULES_PATH: &str = "/etc/udev/rules.d/70-raven-suite-psp.rules";

/// The rules file, the same in the three apps that use the PSP over USB. Before 73 in udev's
/// order, where the "uaccess" tag is acted on.
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub const RULES: &str = r#"# Raven Suite: lets the person at this computer use a PSP over USB (PSP-Projector, PSP-Connect,
# PSP-Controller), and lets PSP-Controller make its virtual keyboard, mouse and controller.
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="01c9", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0de", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0df", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0e0", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="054c", ATTR{idProduct}=="c0c1", TAG+="uaccess"
KERNEL=="uinput", SUBSYSTEM=="misc", TAG+="uaccess", OPTIONS+="static_node=uinput"
"#;

/// What runs as the administrator: the file is written from the text handed over as an
/// argument (nothing is read from a place another program could change), udev reads its rules
/// again, and the PSP that is on the cable is gone through again.
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
const SCRIPT: &str = r#"set -e
umask 022
printf '%s' "$1" > "$2"
udevadm control --reload-rules || true
udevadm trigger --action=change --subsystem-match=usb --attr-match=idVendor=054c || true
udevadm settle --timeout=5 || true
"#;

/// Installs the rules. The sentence to show, good or bad. This waits for the person (a
/// password prompt), so it is called from a thread of its own.
#[cfg(target_os = "linux")]
pub fn allow() -> Result<String, String> {
    use std::process::{Command, Stdio};
    let status = Command::new("pkexec")
        .args(["/bin/sh", "-c", SCRIPT, "sh", RULES, RULES_PATH])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .status()
        .map_err(|e| {
            format!(
                "This system has no pkexec to ask for the administrator's password with ({e}).\n\nAs the administrator, put the rules from PSP-Projector's README into {RULES_PATH}, then run:\nudevadm control --reload-rules && udevadm trigger"
            )
        })?;
    crate::log!("the udev rules: pkexec ended with {status}");
    match status.code() {
        Some(0) => {}
        // pkexec's own: 126 the prompt was closed, 127 not allowed.
        Some(126 | 127) => return Err("Nothing was changed: the password prompt was closed or refused.".into()),
        _ => return Err(format!("The rules could not be put in place ({status}). Nothing else was changed.")),
    }
    if crate::link::refused() {
        Err(format!(
            "The rules are in place ({RULES_PATH}), but this system still refuses the PSP. Unplug the PSP and plug it in again, or log out and in.\n\nA system without systemd-logind or elogind does not act on such a rule."
        ))
    } else {
        Ok("Allowed: PSP-Projector may use the PSP from now on.".into())
    }
}

#[cfg(not(target_os = "linux"))]
pub fn allow() -> Result<String, String> {
    Err("There is nothing to allow on this system.".into())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The file names every USB ID the three apps' PSP sides show, this app's among them, and
    /// uinput; udev acts on the "uaccess" tag in a file that sorts before 73.
    #[test]
    fn the_rules_file_is_the_one_the_three_apps_share() {
        let expected = concat!(
            "# Raven Suite: lets the person at this computer use a PSP over USB (PSP-Projector, PSP-Connect,\n",
            "# PSP-Controller), and lets PSP-Controller make its virtual keyboard, mouse and controller.\n",
            "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"054c\", ATTR{idProduct}==\"01c9\", TAG+=\"uaccess\"\n",
            "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"054c\", ATTR{idProduct}==\"c0de\", TAG+=\"uaccess\"\n",
            "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"054c\", ATTR{idProduct}==\"c0df\", TAG+=\"uaccess\"\n",
            "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"054c\", ATTR{idProduct}==\"c0e0\", TAG+=\"uaccess\"\n",
            "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"054c\", ATTR{idProduct}==\"c0c1\", TAG+=\"uaccess\"\n",
            "KERNEL==\"uinput\", SUBSYSTEM==\"misc\", TAG+=\"uaccess\", OPTIONS+=\"static_node=uinput\"\n",
        );
        assert_eq!(RULES, expected);
        // This app's own devices are among them: the PSP alone, and shared with PSP-Connect.
        let p = crate::core::protocol();
        assert!(RULES.contains(&format!("ATTR{{idVendor}}==\"{:04x}\", ATTR{{idProduct}}==\"{:04x}\"", p.usb_vid, p.usb_pid)));
        assert!(RULES.contains("ATTR{idProduct}==\"c0e0\""));
        let name = RULES_PATH.rsplit('/').next().unwrap();
        assert!(name.ends_with(".rules") && name < "73-", "{name}");
    }

    /// The README shows the file for putting it in place by hand (in a list, so three spaces in).
    #[test]
    fn the_readme_shows_the_same_rules() {
        let readme = include_str!("../../README.md").replace("\r\n", "\n");
        let shown: String = readme.lines().map(|line| format!("{}\n", line.strip_prefix("   ").unwrap_or(line))).collect();
        assert!(shown.contains(RULES), "the README's rules are not the file's");
        assert!(readme.contains(RULES_PATH));
    }

    /// The script writes exactly the text it is handed to the place it is handed, with stand-ins
    /// for udevadm that only note how they were called.
    #[cfg(target_os = "linux")]
    #[test]
    fn the_script_writes_the_file_and_has_udev_take_it_up() {
        use std::os::unix::fs::PermissionsExt;
        let dir = crate::testkit::scratch("rules");
        let bin = dir.join("bin");
        std::fs::create_dir_all(&bin).unwrap();
        let noted = dir.join("calls.txt");
        let stand_in = format!("#!/bin/sh\necho \"udevadm $*\" >> '{}'\n", noted.display());
        std::fs::write(bin.join("udevadm"), stand_in).unwrap();
        std::fs::set_permissions(bin.join("udevadm"), std::fs::Permissions::from_mode(0o755)).unwrap();
        let to = dir.join("70-raven-suite-psp.rules");
        let path = format!("{}:{}", bin.display(), std::env::var("PATH").unwrap_or_default());
        let status = std::process::Command::new("/bin/sh").args(["-c", SCRIPT, "sh", RULES]).arg(&to).env("PATH", path).status().unwrap();
        assert!(status.success());
        assert_eq!(std::fs::read_to_string(&to).unwrap(), RULES);
        assert_eq!(std::fs::metadata(&to).unwrap().permissions().mode() & 0o777, 0o644);
        let calls = std::fs::read_to_string(&noted).unwrap();
        assert_eq!(calls, "udevadm control --reload-rules\nudevadm trigger --action=change --subsystem-match=usb --attr-match=idVendor=054c\nudevadm settle --timeout=5\n");
        std::fs::remove_dir_all(dir).unwrap();
    }
}
