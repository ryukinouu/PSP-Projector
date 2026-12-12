//! Puts the plugin on a PSP memory stick that is mounted on this computer (PSP in "USB
//! Connection" mode) and enables it in the custom firmware's plugin list.
//!
//! Only two files on the memory stick are ever written:
//!   SEPLUGINS/psp-projector.prx
//!   SEPLUGINS/PLUGINS.TXT   (the previous version is kept as
//!                            PLUGINS.TXT.psp-projector-backup)
//!
//! The steps and the messages are the Windows app's (pc/src/installer.cpp); the plugin list is
//! edited by the same code (the core's).

use std::io::Write;
use std::path::{Path, PathBuf};

use crate::core;
use crate::volumes;

/// The plugin, built into the program (build.rs). Empty in a build made without it.
pub static PLUGIN: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/psp-projector.prx"));

/// Nothing on the memory stick that this app reads is larger.
const LARGEST: u64 = 4 * 1024 * 1024;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PspDrive {
    /// Where the memory stick is mounted.
    pub root: PathBuf,
    /// Some version of the plugin is there.
    pub plugin_present: bool,
    /// It is exactly this app's version.
    pub plugin_current: bool,
    /// PLUGINS.TXT loads it for games.
    pub enabled: bool,
}

impl PspDrive {
    pub fn ready(&self) -> bool {
        self.plugin_current && self.enabled
    }

    /// What the messages call it: where it is mounted.
    pub fn name(&self) -> String {
        self.root.display().to_string()
    }
}

/// Reads a whole (small) file. None if it cannot be read or is too large.
fn read_file(path: &Path) -> Option<Vec<u8>> {
    let size = std::fs::metadata(path).ok()?.len();
    if size > LARGEST {
        return None;
    }
    std::fs::read(path).ok()
}

/// Writes via a temporary file, so a failure never leaves half a file behind, and has the
/// system hand it to the memory stick before this returns.
fn write_file(path: &Path, data: &[u8]) -> bool {
    let mut tmp = path.as_os_str().to_owned();
    tmp.push(".psp-projector-tmp");
    let tmp = PathBuf::from(tmp);
    let written = (|| -> std::io::Result<()> {
        let mut file = std::fs::File::create(&tmp)?;
        file.write_all(data)?;
        file.sync_all()?;
        drop(file);
        std::fs::rename(&tmp, path)
    })();
    if written.is_err() {
        let _ = std::fs::remove_file(&tmp);
        return false;
    }
    // The folder's entry for it, too (a folder cannot be opened like this on Windows).
    #[cfg(unix)]
    if let Some(dir) = path.parent().and_then(|dir| std::fs::File::open(dir).ok()) {
        let _ = dir.sync_all();
    }
    true
}

/// The folder and the two files, under the names they have on this memory stick (in any
/// capitals), or the usual names where they are not there yet.
struct Places {
    dir: PathBuf,
    plugin: PathBuf,
    list: PathBuf,
}

fn places(root: &Path) -> Places {
    let dir = volumes::entry(root, "SEPLUGINS").unwrap_or_else(|| root.join("SEPLUGINS"));
    let named = |name: &str| volumes::entry(&dir, name).unwrap_or_else(|| dir.join(name));
    Places { plugin: named(&core::plugin_file()), list: named("PLUGINS.TXT"), dir }
}

/// What is on the memory stick at `root`.
pub fn look_at(root: &Path, prx: &[u8]) -> PspDrive {
    let at = places(root);
    let mut drive = PspDrive { root: root.to_path_buf(), plugin_present: false, plugin_current: false, enabled: false };
    if at.plugin.is_file() {
        drive.plugin_present = true;
        drive.plugin_current = !prx.is_empty() && read_file(&at.plugin).is_some_and(|have| have == prx);
    }
    if let Some(list) = read_file(&at.list) {
        drive.enabled = core::plugins_txt_is_enabled(&list);
    }
    drive
}

/// The mounted volumes that look like a PSP memory stick.
pub fn find_psp_drives(prx: &[u8]) -> Vec<PspDrive> {
    volumes::sticks().iter().map(|root| look_at(root, prx)).collect()
}

/// Installs or updates. On failure says why.
pub fn install_plugin(drive: &PspDrive, prx: &[u8]) -> Result<(), &'static str> {
    let root = &drive.root;
    if prx.is_empty() {
        return Err("This copy of PSP-Projector does not contain the plugin file.");
    }
    if !volumes::looks_like_a_stick(root) {
        return Err("The memory stick is no longer available.");
    }
    let at = places(root);
    if !at.dir.is_dir() && std::fs::create_dir(&at.dir).is_err() {
        return Err("Could not create the SEPLUGINS folder on the memory stick.");
    }

    if !write_file(&at.plugin, prx) {
        return Err("Could not copy the plugin to the memory stick. Is it full or write-protected?");
    }
    if read_file(&at.plugin).is_none_or(|check| check != prx) {
        return Err("The plugin was copied but does not read back correctly. The memory stick may be faulty.");
    }

    let had_list = at.list.is_file();
    let list = match (had_list, read_file(&at.list)) {
        (true, None) => return Err("Could not read PLUGINS.TXT on the memory stick."),
        (_, list) => list.unwrap_or_default(),
    };
    let updated = core::plugins_txt_enable(&list);
    if updated != list {
        if had_list {
            let mut backup = at.list.as_os_str().to_owned();
            backup.push(".psp-projector-backup");
            let backup = PathBuf::from(backup);
            if !backup.is_file() && !write_file(&backup, &list) {
                return Err("Could not back up PLUGINS.TXT, so it was left unchanged.");
            }
        }
        if !write_file(&at.list, &updated) {
            return Err("Could not update PLUGINS.TXT on the memory stick.");
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testkit::scratch;

    const PRX: &[u8] = b"~PSP stands in for the plugin";

    fn text(path: PathBuf) -> String {
        String::from_utf8(std::fs::read(path).unwrap()).unwrap()
    }

    #[test]
    fn a_new_memory_stick_gets_the_plugin_and_its_two_lines() {
        let root = scratch("install-new");
        std::fs::create_dir_all(root.join("PSP").join("GAME")).unwrap();
        let before = look_at(&root, PRX);
        assert!(!before.plugin_present && !before.plugin_current && !before.enabled && !before.ready());

        install_plugin(&before, PRX).unwrap();
        assert_eq!(std::fs::read(root.join("SEPLUGINS").join("psp-projector.prx")).unwrap(), PRX);
        let list = text(root.join("SEPLUGINS").join("PLUGINS.TXT"));
        assert!(list.contains("umd, ms0:/SEPLUGINS/psp-projector.prx, on") && list.contains("homebrew, ms0:/SEPLUGINS/psp-projector.prx, on"), "{list}");
        assert!(look_at(&root, PRX).ready());
        // Nothing else was made: no backup of a list that was not there, no temporary file.
        let mut names: Vec<String> = std::fs::read_dir(root.join("SEPLUGINS")).unwrap().map(|e| e.unwrap().file_name().to_string_lossy().into_owned()).collect();
        names.sort();
        assert_eq!(names, ["PLUGINS.TXT", "psp-projector.prx"]);
        // Again: nothing changes.
        install_plugin(&look_at(&root, PRX), PRX).unwrap();
        assert_eq!(text(root.join("SEPLUGINS").join("PLUGINS.TXT")), list);
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn an_old_plugin_is_replaced_and_the_list_is_kept_with_a_backup() {
        let root = scratch("install-update");
        // As a memory stick may have it: in small letters, with other plugins, ours switched off.
        std::fs::create_dir_all(root.join("psp")).unwrap();
        std::fs::create_dir_all(root.join("seplugins")).unwrap();
        std::fs::write(root.join("seplugins").join("psp-projector.prx"), b"an older plugin").unwrap();
        let old = "game, ms0:/seplugins/cheat.prx, on\r\numd, ms0:/SEPLUGINS/psp-projector.prx, off\r\n";
        std::fs::write(root.join("seplugins").join("plugins.txt"), old).unwrap();

        let before = look_at(&root, PRX);
        assert!(before.plugin_present && !before.plugin_current && !before.enabled);
        install_plugin(&before, PRX).unwrap();

        let dir = root.join("seplugins");
        assert_eq!(std::fs::read(dir.join("psp-projector.prx")).unwrap(), PRX);
        let list = text(dir.join("plugins.txt"));
        assert!(list.starts_with("game, ms0:/seplugins/cheat.prx, on\r\n"), "{list}");
        assert!(core::plugins_txt_is_enabled(list.as_bytes()));
        assert_eq!(text(dir.join("plugins.txt.psp-projector-backup")), old);
        assert!(!root.join("SEPLUGINS").exists() || cfg!(any(windows, target_os = "macos")), "no second folder next to the one that was there");
        let after = look_at(&root, PRX);
        assert!(after.ready());

        // A later change keeps the first backup.
        std::fs::write(dir.join("plugins.txt"), "game, ms0:/seplugins/cheat.prx, on\r\n").unwrap();
        install_plugin(&look_at(&root, PRX), PRX).unwrap();
        assert_eq!(text(dir.join("plugins.txt.psp-projector-backup")), old);
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn what_cannot_be_done_is_said() {
        let root = scratch("install-errors");
        std::fs::create_dir_all(root.join("PSP")).unwrap();
        let drive = look_at(&root, PRX);
        assert_eq!(install_plugin(&drive, b""), Err("This copy of PSP-Projector does not contain the plugin file."));
        // A file where the folder should be.
        std::fs::write(root.join("SEPLUGINS"), b"").unwrap();
        assert_eq!(install_plugin(&drive, PRX), Err("Could not create the SEPLUGINS folder on the memory stick."));
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(install_plugin(&drive, PRX), Err("The memory stick is no longer available."));
    }

    #[test]
    fn the_plugin_in_this_program_is_a_psp_module() {
        // A build without the plugin (see build.rs) has an empty one; where it is there, it is
        // the PSP's packed module format.
        assert!(PLUGIN.is_empty() || PLUGIN.starts_with(b"~PSP") || PLUGIN.starts_with(b"\x7fELF"), "{:?}", &PLUGIN[..PLUGIN.len().min(4)]);
    }
}
