//! Where a PSP's memory stick may be mounted: on Linux the devices under /media, /run/media and
//! /mnt of the mount table, on macOS the local volumes in /Volumes. Only text and folders are
//! read in the parts with tests, so those run on any system, with a made-up folder standing in
//! for `/`.

// (Each system uses its own part; all of it is compiled everywhere for the tests.)
#![cfg_attr(not(target_os = "linux"), allow(dead_code))]

use std::path::{Path, PathBuf};

/// The folders under which a Linux desktop (udisks: /media/<user> or /run/media/<user>) or a
/// person (/mnt) mounts removable drives.
const LINUX_PLACES: [&str; 3] = ["/media/", "/run/media/", "/mnt/"];

/// A field of /proc/self/mounts as it is meant: the table writes a space as `\040`, and a tab,
/// a line break and `\` the same way.
pub fn unescape(field: &str) -> String {
    let bytes = field.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        let octal = bytes.get(i + 1..i + 4).filter(|digits| digits.iter().all(|d| (b'0'..=b'7').contains(d)));
        match (bytes[i], octal) {
            (b'\\', Some(digits)) => {
                out.push(digits.iter().fold(0u32, |value, d| value * 8 + u32::from(d - b'0')) as u8);
                i += 4;
            }
            (byte, _) => {
                out.push(byte);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// The volumes in a Linux mount table (the text of /proc/self/mounts) that may be a memory
/// stick: a device (`/dev/sdb1`) mounted somewhere under /media, /run/media or /mnt. Network
/// shares (`server:/share`, `//server/share`) are left out: asking one that has gone away can
/// take minutes. `base` stands for `/`.
pub fn from_table(base: &Path, table: &str) -> Vec<PathBuf> {
    let mut found: Vec<PathBuf> = table
        .lines()
        .filter_map(|line| {
            let mut fields = line.split_whitespace();
            let (device, place) = (unescape(fields.next()?), unescape(fields.next()?));
            let removable = device.starts_with("/dev/") && LINUX_PLACES.iter().any(|under| place.starts_with(under) && place.len() > under.len());
            removable.then(|| base.join(place.trim_start_matches('/')))
        })
        .collect();
    found.sort();
    found.dedup();
    found
}

/// The folders directly in `dir`, by name; none if it cannot be read.
fn folders_in(dir: &Path) -> Vec<PathBuf> {
    let mut found: Vec<PathBuf> =
        std::fs::read_dir(dir).into_iter().flatten().flatten().filter(|entry| entry.file_type().is_ok_and(|kind| kind.is_dir())).map(|entry| entry.path()).collect();
    found.sort();
    found
}

/// Without a mount table: the folders a Linux system mounts drives in, looked into. Those in
/// /media/<user> and /run/media/<user> (the desktop's), the others in /media (where some
/// systems mount drives themselves), and those in /mnt. The user's own folder in /media is not
/// a volume: it holds them. `base` stands for `/`.
pub fn listed(base: &Path, user: Option<&str>) -> Vec<PathBuf> {
    let mut found = Vec::new();
    for dir in folders_in(&base.join("media")) {
        if user.is_some_and(|user| dir.file_name().is_some_and(|name| name == user)) {
            found.extend(folders_in(&dir));
        } else {
            found.push(dir);
        }
    }
    if let Some(user) = user {
        found.extend(folders_in(&base.join("run").join("media").join(user)));
    }
    found.extend(folders_in(&base.join("mnt")));
    found.sort();
    found.dedup();
    found
}

/// macOS: the folders in /Volumes. `base` stands for `/`.
#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub fn in_volumes_folder(base: &Path) -> Vec<PathBuf> {
    folders_in(&base.join("Volumes"))
}

/// Whether a macOS mount point is one of the volumes in /Volumes.
#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub fn in_volumes(place: &str) -> bool {
    place.strip_prefix("/Volumes/").is_some_and(|name| !name.is_empty() && !name.contains('/'))
}

/// The entry of `dir` with this name in any capitals (a memory stick's file system does not
/// tell them apart, the system it is mounted on may).
pub fn entry(dir: &Path, name: &str) -> Option<PathBuf> {
    let exact = dir.join(name);
    if exact.exists() {
        return Some(exact);
    }
    std::fs::read_dir(dir).ok()?.flatten().find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(name)).map(|e| e.path())
}

/// Every PSP memory stick has a PSP folder at its top level.
pub fn looks_like_a_stick(root: &Path) -> bool {
    entry(root, "PSP").is_some_and(|psp| psp.is_dir())
}

/// The mounted volumes that may be memory sticks. Nothing on them is read yet.
#[cfg(all(unix, not(target_os = "macos")))]
pub fn mounted() -> Vec<PathBuf> {
    let root = Path::new("/");
    match std::fs::read_to_string("/proc/self/mounts") {
        Ok(table) if !table.trim().is_empty() => from_table(root, &table),
        _ => {
            let user = std::env::var("USER").or_else(|_| std::env::var("LOGNAME")).ok();
            listed(root, user.as_deref())
        }
    }
}

/// The volumes in /Volumes that are on this Mac or plugged into it: network shares, which are
/// mounted there too, are left out, as is the start-up disk.
#[cfg(target_os = "macos")]
pub fn mounted() -> Vec<PathBuf> {
    let mut list: *mut libc::statfs = std::ptr::null_mut();
    // SAFETY: getmntinfo points `list` at an array of `count` statfs that the system owns; with
    // MNT_NOWAIT it answers from what it knows and asks no volume, so a share that is gone
    // cannot hold it up.
    let count = unsafe { libc::getmntinfo(&mut list, libc::MNT_NOWAIT) };
    if count <= 0 || list.is_null() {
        return in_volumes_folder(Path::new("/"));
    }
    // SAFETY: as above; the array is read before anything else could change it.
    let all = unsafe { std::slice::from_raw_parts(list, count as usize) };
    let mut found: Vec<PathBuf> = all
        .iter()
        .filter(|stat| stat.f_flags & libc::MNT_LOCAL as u32 != 0)
        .filter_map(|stat| {
            let bytes: Vec<u8> = stat.f_mntonname.iter().take_while(|&&c| c != 0).map(|&c| c as u8).collect();
            let place = String::from_utf8_lossy(&bytes).into_owned();
            in_volumes(&place).then(|| PathBuf::from(place))
        })
        .collect();
    found.sort();
    found.dedup();
    found
}

/// Windows: the removable drives.
#[cfg(windows)]
pub fn mounted() -> Vec<PathBuf> {
    crate::win::removable_drives()
}

/// The memory sticks that are mounted now.
pub fn sticks() -> Vec<PathBuf> {
    mounted().into_iter().filter(|root| looks_like_a_stick(root)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testkit::scratch;

    #[test]
    fn the_mount_table_reads_as_it_is_meant() {
        assert_eq!(unescape("/media/me/MY\\040STICK"), "/media/me/MY STICK");
        assert_eq!(unescape("a\\011b\\134c\\012"), "a\tb\\c\n");
        assert_eq!(unescape("\\04"), "\\04");
        assert_eq!(unescape("caf\\303\\251"), "café");
    }

    #[test]
    fn removable_drives_are_found_in_the_mount_table() {
        let base = Path::new("/fake-root");
        let table = "\
sysfs /sys sysfs rw,nosuid,nodev,noexec,relatime 0 0
/dev/nvme0n1p2 / ext4 rw,relatime 0 0
/dev/nvme0n1p1 /boot/efi vfat rw,relatime 0 0
/dev/sdb1 /media/me/PSP vfat rw,nosuid,nodev,relatime,uid=1000,shortname=mixed,utf8=1 0 0
/dev/sdc1 /run/media/me/MY\\040STICK exfat rw,nosuid,nodev,relatime 0 0
/dev/sdd1 /mnt/psp vfat rw 0 0
/dev/sdd1 /mnt/psp vfat rw 0 0
nas:/export/games /mnt/nas nfs4 rw 0 0
//server/share /media/me/share cifs rw 0 0
/dev/sde1 /media vfat rw 0 0
tmpfs /run/user/1000 tmpfs rw 0 0
";
        let found = from_table(base, table);
        assert_eq!(found, [base.join("media/me/PSP"), base.join("mnt/psp"), base.join("run/media/me/MY STICK")]);
        assert!(from_table(base, "").is_empty());
        assert!(from_table(base, "half a line\n\n").is_empty());
    }

    #[test]
    fn mounted_drives_are_found_in_a_stand_in_for_the_root() {
        let base = scratch("mounts-linux");
        for dir in ["media/me/PSP/PSP/GAME", "media/me/CAMERA/DCIM", "media/usb0/PSP", "run/media/me/STICK/psp", "mnt/psp/PSP", "srv/data"] {
            std::fs::create_dir_all(base.join(dir)).unwrap();
        }
        std::fs::write(base.join("media/me/notes.txt"), b"not a volume").unwrap();
        let found = listed(&base, Some("me"));
        let at = |volumes: &[&str]| volumes.iter().map(|volume| base.join(volume)).collect::<Vec<_>>();
        assert_eq!(found, at(&["media/me/CAMERA", "media/me/PSP", "media/usb0", "mnt/psp", "run/media/me/STICK"]));
        // Of those, the memory sticks: a PSP folder, in any capitals.
        let sticks: Vec<PathBuf> = found.into_iter().filter(|root| looks_like_a_stick(root)).collect();
        assert_eq!(sticks, at(&["media/me/PSP", "media/usb0", "mnt/psp", "run/media/me/STICK"]));
        // Someone else's volumes are not; without a user, the folders in /media are taken as
        // volumes themselves.
        assert!(!listed(&base, Some("you")).contains(&base.join("run/media/me/STICK")));
        assert!(listed(&base, None).contains(&base.join("media/me")));
        assert!(listed(&base.join("nothing-here"), Some("me")).is_empty());
        std::fs::remove_dir_all(base).unwrap();
    }

    #[test]
    fn mac_volumes_are_the_folders_in_volumes() {
        let base = scratch("mounts-mac");
        for dir in ["Volumes/PSP/PSP", "Volumes/Backup", "Users/me"] {
            std::fs::create_dir_all(base.join(dir)).unwrap();
        }
        std::fs::write(base.join("Volumes/.DS_Store"), b"").unwrap();
        assert_eq!(in_volumes_folder(&base), [base.join("Volumes/Backup"), base.join("Volumes/PSP")]);
        assert!(in_volumes("/Volumes/PSP") && in_volumes("/Volumes/NO NAME"));
        assert!(!in_volumes("/") && !in_volumes("/Volumes/") && !in_volumes("/System/Volumes/Data") && !in_volumes("/Volumes/PSP/inner"));
        std::fs::remove_dir_all(base).unwrap();
    }

    #[test]
    fn a_file_is_found_in_any_capitals() {
        let base = scratch("entry");
        std::fs::create_dir_all(base.join("seplugins")).unwrap();
        std::fs::write(base.join("seplugins").join("Plugins.txt"), b"").unwrap();
        let dir = entry(&base, "SEPLUGINS").expect("the folder");
        assert!(dir.is_dir());
        let list = entry(&dir, "PLUGINS.TXT").expect("the list");
        assert!(list.is_file());
        assert_eq!(entry(&dir, "psp-projector.prx"), None);
        assert!(!looks_like_a_stick(&base));
        std::fs::remove_dir_all(base).unwrap();
    }
}
