//! Raven Suite Pro. This program has no Pro feature in it: the "Upscaled" and "Pixel art"
//! pictures and frame generation come in PSP-Projector's Pro version, which Raven Suite
//! installs in this one's place once Pro is on (see README, Licence). The Pro version is built
//! with its own file in the place of this one. What is here answers the window's questions
//! for a program without those features: nothing is unlocked, and no picture is made in
//! between two frames.

/// What Raven Suite Pro unlocks: nothing, in this program.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Pro {
    /// The "Upscaled" and "Pixel art" pictures.
    pub upscaling: bool,
    pub frame_generation: bool,
    pub found: bool,
    pub expired: bool,
}

/// True in a build that has the Pro features without an entitlement: never this program.
pub fn unlocked_build() -> bool {
    false
}

pub fn check() -> Pro {
    Pro::default()
}

/// How much longer the sound is held back while pictures are made in between.
pub const FRAME_GEN_SOUND_MS: i32 = 0;

/// What the About message says more.
pub const ABOUT: &str = "";

/// What is said when a Pro feature is asked for.
pub fn locked(what: &str, _pro: &Pro) -> String {
    format!(
        "{what} comes with Raven Suite Pro, the thank-you for people who support the project.\n\n\
         Raven Suite installs the Pro version of PSP-Projector once Pro is on.\n\nMore at raven-suite.com"
    )
}

/// Frame generation's timing: no picture is ever made in between here.
pub struct Pacer;

impl Pacer {
    pub fn new() -> Pacer {
        Pacer
    }
    pub fn reset(&mut self) {}
    pub fn on_frame(&mut self, _psp_us: u32, _between: bool) {}
    pub fn tick(&mut self) -> bool {
        false
    }
    pub fn t(&self) -> f32 {
        1.0
    }
    pub fn steps(&self) -> i32 {
        1
    }
    pub fn made(&self) -> u64 {
        0
    }
    pub fn skipped(&self) -> u64 {
        0
    }
}

/// What a frame looks like, for telling a cut from motion: nothing is looked at here.
#[derive(Clone)]
pub struct Look;

impl Look {
    pub fn of(_bgra: &[u32], _width: usize, _height: usize) -> Look {
        Look
    }
    pub fn followed_by(&self, _next: &Look) -> bool {
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nothing_is_unlocked_and_nothing_is_made_in_between() {
        assert_eq!(check(), Pro { upscaling: false, frame_generation: false, found: false, expired: false });
        assert!(!unlocked_build());
        let mut pacer = Pacer::new();
        pacer.on_frame(0, true);
        pacer.on_frame(33_366, true);
        assert!(!pacer.tick());
        assert_eq!((pacer.t(), pacer.steps(), pacer.made(), pacer.skipped()), (1.0, 1, 0, 0));
        pacer.reset();
        let look = Look::of(&[0xFF00_0000; 4], 2, 2);
        assert!(!look.followed_by(&look.clone()));
        assert!(locked("Frame generation", &check()).starts_with("Frame generation comes with Raven Suite Pro"));
        assert_eq!((FRAME_GEN_SOUND_MS, ABOUT), (0, ""));
    }
}
