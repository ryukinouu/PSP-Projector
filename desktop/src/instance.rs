//! One PSP-Projector at a time, and the mark other Raven Suite apps look for to see that it is
//! running: the file `PSP-Projector.lock`, held with an exclusive lock while the app runs, in
//! the folder for such marks (paths.rs: `$XDG_RUNTIME_DIR/raven-suite` on Linux,
//! `$TMPDIR/raven-suite` on macOS). On Windows the Windows app has a named mutex for this.
//!
//! A second start finds the lock taken, asks the first to come to the front (through a socket
//! next to the lock) and ends.

use std::fs::File;
use std::path::{Path, PathBuf};

const LOCK: &str = "PSP-Projector.lock";
#[cfg(unix)]
const SOCKET: &str = "PSP-Projector.sock";

/// The lock, held for as long as this lives.
pub struct Instance {
    _lock: File,
    #[cfg_attr(not(unix), allow(dead_code))]
    dir: PathBuf,
}

/// PSP-Projector is running already.
#[derive(Debug)]
pub struct Running;

/// Opens the mark's file in `dir` and locks it. `Ok(None)` if another holds the lock.
fn lock_in(dir: &Path) -> std::io::Result<Option<File>> {
    #[cfg(unix)]
    {
        use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
        use std::os::unix::io::AsRawFd;
        // The folder is this user's alone (in /tmp, where it is not by itself, too).
        std::fs::DirBuilder::new().recursive(true).mode(0o700).create(dir)?;
        let file = std::fs::OpenOptions::new().create(true).truncate(false).write(true).mode(0o600).open(dir.join(LOCK))?;
        // SAFETY: flock on a descriptor this function owns; LOCK_NB: it does not wait for a
        // lock another holds.
        if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
            return Ok(Some(file));
        }
        let e = std::io::Error::last_os_error();
        if e.kind() == std::io::ErrorKind::WouldBlock {
            Ok(None)
        } else {
            Err(e)
        }
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        const SHARING_VIOLATION: i32 = 32;
        std::fs::create_dir_all(dir)?;
        // Opened for this program alone: a second open is refused while the first lives.
        match std::fs::OpenOptions::new().create(true).truncate(false).write(true).share_mode(0).open(dir.join(LOCK)) {
            Ok(file) => Ok(Some(file)),
            Err(e) if e.raw_os_error() == Some(SHARING_VIOLATION) => Ok(None),
            Err(e) => Err(e),
        }
    }
}

impl Instance {
    /// Takes the lock. `Ok(None)` if the mark cannot be made at all (no folder to put it in):
    /// the app then runs without it.
    pub fn take() -> Result<Option<Instance>, Running> {
        let dir = crate::paths::real_marks_dir();
        match lock_in(&dir) {
            Ok(Some(lock)) => Ok(Some(Instance { _lock: lock, dir })),
            Ok(None) => Err(Running),
            Err(e) => {
                crate::log!("no mark for other apps in {}: {e}", dir.display());
                Ok(None)
            }
        }
    }

    /// Calls `raise` whenever a second start asks this one to come to the front.
    #[cfg(unix)]
    pub fn listen(&self, raise: impl Fn() + Send + 'static) {
        use std::os::unix::net::UnixListener;
        let path = self.dir.join(SOCKET);
        // Left over from a start that did not end well; the lock says nobody listens there.
        let _ = std::fs::remove_file(&path);
        let Ok(listener) = UnixListener::bind(&path) else { return };
        let _ = std::thread::Builder::new().name("instance".into()).spawn(move || {
            for connection in listener.incoming() {
                if connection.is_ok() {
                    raise();
                }
            }
        });
    }

    #[cfg(not(unix))]
    pub fn listen(&self, _raise: impl Fn() + Send + 'static) {}

    /// Asks the PSP-Projector that is running to come to the front.
    pub fn raise_the_other() {
        #[cfg(unix)]
        {
            let _ = std::os::unix::net::UnixStream::connect(crate::paths::real_marks_dir().join(SOCKET));
        }
    }
}

impl Drop for Instance {
    fn drop(&mut self) {
        #[cfg(unix)]
        {
            let _ = std::fs::remove_file(self.dir.join(SOCKET));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testkit::scratch;

    #[test]
    fn the_lock_is_held_by_one_at_a_time() {
        let dir = scratch("marks").join("raven-suite");
        let first = lock_in(&dir).unwrap();
        assert!(first.is_some());
        assert!(dir.join(LOCK).is_file());
        assert!(lock_in(&dir).unwrap().is_none(), "a second start finds it taken");
        drop(first);
        assert!(lock_in(&dir).unwrap().is_some(), "and free again after the first ended");
        std::fs::remove_dir_all(dir.parent().unwrap()).unwrap();
    }

    /// What another app does to see whether PSP-Projector runs: it tries the same lock.
    #[cfg(unix)]
    #[test]
    fn another_program_sees_the_lock() {
        use std::os::unix::fs::PermissionsExt;
        use std::os::unix::io::AsRawFd;
        let dir = scratch("marks-seen").join("raven-suite");
        let held = lock_in(&dir).unwrap().unwrap();
        assert_eq!(std::fs::metadata(&dir).unwrap().permissions().mode() & 0o777, 0o700);
        let other = File::open(dir.join(LOCK)).unwrap();
        // SAFETY: flock on a descriptor of this test.
        let taken = unsafe { libc::flock(other.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(taken, -1);
        drop(held);
        // SAFETY: as above.
        assert_eq!(unsafe { libc::flock(other.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, 0);
        std::fs::remove_dir_all(dir.parent().unwrap()).unwrap();
    }
}
