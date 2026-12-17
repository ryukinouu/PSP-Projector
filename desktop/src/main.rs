//! PSP-Projector for Linux and macOS: the PSP's screen and sound on the computer, over the USB
//! cable. The Windows app is pc/; this program does what that one does, with the same core
//! (pc/src/core, compiled in through native/ppj_c.h) and the same plugin on the PSP.
//!
//! Switches, as the Windows app has them:
//!   --demo                   a made-up PSP: a test picture and a tone, no cable needed
//!   --log                    writes log.txt next to the settings
//!   --uncached-read          the plugin reads the picture past the PSP's cache
//!   --compare-reads          it switches between the two every 15 seconds, for the log
//!   --render-test FOLDER     the Pro version: draws made-up pictures without a window;
//!                            with --against FOLDER it compares them with another run's,
//!                            with --software it draws on the processor
//! and two of its own:
//!   --quit-after SECONDS     ends by itself and tells whether a picture was drawn
//!   --version

mod access;
mod app;
mod core;
// The Pro version draws the picture with its own file (see README, Licence).
#[cfg_attr(feature = "pro", path = "../../pro/desktop/src/gfx.rs")]
mod gfx;
mod installer;
mod instance;
mod link;
mod log;
mod paths;
#[cfg_attr(feature = "pro", path = "../../pro/desktop/src/pro.rs")]
mod pro;
#[cfg(feature = "pro")]
#[path = "../../pro/desktop/src/render_test.rs"]
mod render_test;
mod screenshot;
mod session;
mod settings;
mod sound;
#[cfg(test)]
mod testkit;
mod ui;
mod volumes;
#[cfg(windows)]
mod win;

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let has = |name: &str| args.iter().any(|a| a == name);
    let value = |name: &str| args.iter().position(|a| a == name).and_then(|i| args.get(i + 1));

    if has("--version") {
        println!("PSP-Projector {}", env!("PPJ_APP_VERSION"));
        return;
    }
    // The Pro version's pictures, tried without a window.
    #[cfg(feature = "pro")]
    if let Some(dir) = value("--render-test") {
        if has("--log") {
            log::enable("render-test-log.txt");
        }
        std::process::exit(render_test::run(dir.as_ref(), value("--against").map(AsRef::as_ref), has("--software")));
    }
    // One window is enough: a second start just brings the first forward.
    let instance = match instance::Instance::take() {
        Ok(instance) => instance,
        Err(instance::Running) => {
            instance::Instance::raise_the_other();
            return;
        }
    };
    if has("--log") {
        log::enable("log.txt");
    }
    let options = app::Options {
        demo: has("--demo"),
        cached_read: !has("--uncached-read"),
        compare_reads: has("--compare-reads"),
        software: has("--software"),
        quit_after: value("--quit-after").and_then(|seconds| seconds.parse().ok()),
    };
    std::process::exit(app::run(options, instance));
}
