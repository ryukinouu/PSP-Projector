//! Where the app keeps its files, on each system: the places Raven Suite (the hub) expects, so
//! its "Open the settings and log folder" and "Open the screenshots folder" find them.
//!
//! | | Linux | macOS | Windows |
//! |---|---|---|---|
//! | Settings and log | `$XDG_CONFIG_HOME/PSP-Projector` (`~/.config`) | `~/Library/Application Support/PSP-Projector` | `%APPDATA%\PSP-Projector` |
//! | Raven Suite's own folder: Pro's entitlement, the note of the running game | `$XDG_CONFIG_HOME/Raven Suite` | `~/Library/Application Support/Raven Suite` | `%APPDATA%\Raven Suite` |
//! | Screenshots | `PSP-Projector` in the Pictures folder | `~/Pictures/PSP-Projector` | `Pictures\PSP-Projector` |
//! | The mark other apps look for | `$XDG_RUNTIME_DIR/raven-suite` | `$TMPDIR/raven-suite` | `%TEMP%\raven-suite` |

use std::path::{Path, PathBuf};

const APP: &str = "PSP-Projector";

/// The system's folders, as the environment gives them (the tests give their own).
pub struct Env<'a> {
    pub var: &'a dyn Fn(&str) -> Option<String>,
    pub home: Option<PathBuf>,
}

fn real_var(name: &str) -> Option<String> {
    std::env::var(name).ok().filter(|v| !v.is_empty())
}

fn real() -> Env<'static> {
    Env { var: &real_var, home: dirs::home_dir() }
}

/// An `XDG_` folder: the variable when it is an absolute path (as the XDG specification and
/// the hub have it), else its usual place in the home folder.
#[cfg_attr(not(all(unix, not(target_os = "macos"))), allow(dead_code))]
fn xdg(env: &Env, name: &str, fallback: &str) -> Option<PathBuf> {
    (env.var)(name).map(PathBuf::from).filter(|p| p.is_absolute()).or_else(|| env.home.as_ref().map(|h| h.join(fallback)))
}

/// The folder settings of all apps are in: what the hub's catalog calls `{AppData}`.
pub fn settings_base(env: &Env) -> Option<PathBuf> {
    #[cfg(windows)]
    {
        (env.var)("APPDATA").map(PathBuf::from)
    }
    #[cfg(target_os = "macos")]
    {
        env.home.as_ref().map(|h| h.join("Library").join("Application Support"))
    }
    #[cfg(all(unix, not(target_os = "macos")))]
    {
        xdg(env, "XDG_CONFIG_HOME", ".config")
    }
}

/// The app's own folder (settings.ini, log.txt), made if it is not there.
pub fn data_dir() -> Option<PathBuf> {
    let dir = settings_base(&real())?.join(APP);
    std::fs::create_dir_all(&dir).ok()?;
    Some(dir)
}

/// Raven Suite's own folder, whether it is there or not.
pub fn hub_dir() -> Option<PathBuf> {
    Some(settings_base(&real())?.join("Raven Suite"))
}

/// Where the hub keeps Raven Suite Pro's entitlement.
#[cfg_attr(not(feature = "pro"), allow(dead_code))] // the Pro version reads it
pub fn entitlement_file() -> Option<PathBuf> {
    Some(hub_dir()?.join("entitlement.json"))
}

/// The folder for screenshots, made if it is not there.
pub fn screenshot_dir() -> Option<PathBuf> {
    // Linux keeps the user's own folders in user-dirs.dirs, which `dirs` reads; elsewhere, and
    // where that says nothing, it is Pictures in the home folder.
    let pictures = dirs::picture_dir().or_else(|| dirs::home_dir().map(|h| h.join("Pictures")))?;
    let dir = pictures.join(APP);
    std::fs::create_dir_all(&dir).ok()?;
    Some(dir)
}

/// What the screenshots folder is called in the window's messages.
pub fn screenshot_dir_name() -> String {
    if cfg!(windows) {
        format!("Pictures\\{APP}")
    } else {
        format!("Pictures/{APP}")
    }
}

/// The folder of the marks the Raven Suite apps leave for each other while they run
/// (instance.rs). `uid` is the user's number, for the folder in /tmp.
pub fn marks_dir(env: &Env, uid: u32) -> PathBuf {
    let absolute = |name: &str| (env.var)(name).map(PathBuf::from).filter(|p| p.is_absolute());
    let own = if cfg!(target_os = "macos") {
        absolute("TMPDIR")
    } else if cfg!(windows) {
        absolute("TEMP")
    } else {
        absolute("XDG_RUNTIME_DIR")
    };
    match own {
        Some(dir) => dir.join("raven-suite"),
        None => Path::new("/tmp").join(format!("raven-suite-{uid}")),
    }
}

pub fn real_marks_dir() -> PathBuf {
    #[cfg(unix)]
    // SAFETY: getuid only returns a number.
    let uid = unsafe { libc::getuid() };
    #[cfg(not(unix))]
    let uid = 0;
    marks_dir(&real(), uid)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn env<'a>(var: &'a dyn Fn(&str) -> Option<String>, home: &str) -> Env<'a> {
        Env { var, home: Some(PathBuf::from(home)) }
    }

    #[cfg(all(unix, not(target_os = "macos")))]
    #[test]
    fn linux_folders_are_the_hubs() {
        let none = |_: &str| None;
        assert_eq!(settings_base(&env(&none, "/home/me")), Some(PathBuf::from("/home/me/.config")));
        let set = |name: &str| (name == "XDG_CONFIG_HOME").then(|| "/data/config".to_string());
        assert_eq!(settings_base(&env(&set, "/home/me")), Some(PathBuf::from("/data/config")));
        // A relative XDG folder does not count.
        let relative = |name: &str| (name == "XDG_CONFIG_HOME").then(|| "config".to_string());
        assert_eq!(settings_base(&env(&relative, "/home/me")), Some(PathBuf::from("/home/me/.config")));

        let runtime = |name: &str| (name == "XDG_RUNTIME_DIR").then(|| "/run/user/1000".to_string());
        assert_eq!(marks_dir(&env(&runtime, "/home/me"), 1000), PathBuf::from("/run/user/1000/raven-suite"));
        assert_eq!(marks_dir(&env(&none, "/home/me"), 1000), PathBuf::from("/tmp/raven-suite-1000"));
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn mac_folders_are_the_hubs() {
        let none = |_: &str| None;
        assert_eq!(settings_base(&env(&none, "/Users/me")), Some(PathBuf::from("/Users/me/Library/Application Support")));
        let tmp = |name: &str| (name == "TMPDIR").then(|| "/var/folders/ab/T/".to_string());
        assert_eq!(marks_dir(&env(&tmp, "/Users/me"), 501), PathBuf::from("/var/folders/ab/T/raven-suite"));
        assert_eq!(marks_dir(&env(&none, "/Users/me"), 501), PathBuf::from("/tmp/raven-suite-501"));
    }

    #[cfg(windows)]
    #[test]
    fn windows_folders_are_the_windows_apps() {
        let set = |name: &str| (name == "APPDATA").then(|| r"C:\Users\me\AppData\Roaming".to_string());
        assert_eq!(settings_base(&env(&set, r"C:\Users\me")), Some(PathBuf::from(r"C:\Users\me\AppData\Roaming")));
    }
}
