//! The window: the picture with the bar over it, the keys and the mouse, and what the menu's
//! choices do. It follows the Windows app (pc/src/app.cpp) function for function; where that
//! one talks to Windows, this one talks to winit (the window), wgpu (the picture), egui (what
//! is drawn over it) and cpal (the sound).

use std::collections::VecDeque;
use std::sync::Arc;
use std::time::{Duration, Instant};

use winit::application::ApplicationHandler;
use winit::dpi::{LogicalSize, PhysicalPosition, PhysicalSize};
use winit::event::{ElementState, KeyEvent, MouseScrollDelta, WindowEvent};
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop, EventLoopProxy};
use winit::keyboard::{Key, KeyCode, ModifiersState, NamedKey, PhysicalKey};
use winit::window::{Fullscreen, Theme, Window, WindowId, WindowLevel};

use crate::core::{self, Look, Mixer, Pacer};
use crate::gfx::{self, Filter, Gfx, Picture, Target};
use crate::installer::{self, PspDrive};
use crate::instance::Instance;
use crate::pro::{self, Pro};
use crate::session::{Frame, LinkState, Notice, Session, Status};
use crate::settings::{Settings, NO_POSITION};
use crate::sound::Sound;
use crate::ui::{self, Action, Card, Cmd, Dialog};
use crate::{access, paths, screenshot};

const TITLE: &str = "PSP-Projector";
/// The app's housekeeping: the bar's fade, notes that go away, the status.
const TIMER: Duration = Duration::from_millis(33);
/// One picture of a 60 Hz screen (59.94, as the PSP's own).
const TICK: Duration = Duration::from_micros(16683);
/// The bar stays this long after the mouse last moved.
const OVERLAY_HOLD: Duration = Duration::from_millis(2500);
const TOAST: Duration = Duration::from_millis(2600);
/// Frame generation shows each picture a little later; the sound is held back as much.
const FRAME_GEN_SOUND_MS: i32 = 25;

/// How the app was started.
pub struct Options {
    /// The built-in test picture and tone instead of a PSP.
    pub demo: bool,
    pub cached_read: bool,
    pub compare_reads: bool,
    /// Draw on the processor instead of the graphics card, where the system has such a renderer.
    pub software: bool,
    /// End after this many seconds and say whether a picture was drawn (for the build's check
    /// that the app starts).
    pub quit_after: Option<f64>,
}

/// What other threads tell the window's thread.
#[derive(Debug)]
pub enum UserEvent {
    Notice(Notice),
    /// A second start asks this one to come to the front.
    Raise,
    /// The udev rules were installed, or not: the sentence to show.
    Allowed(Result<String, String>),
}

/// What happens once a message is answered.
enum After {
    Nothing,
    /// OK: install on this memory stick.
    Install(PspDrive),
    /// The next memory stick's turn.
    NextStick,
}

/// The window and everything that draws into it.
struct Win {
    window: Arc<Window>,
    surface: wgpu::Surface<'static>,
    config: wgpu::SurfaceConfiguration,
    /// The format the window is drawn in: the surface's, without a conversion to sRGB (the
    /// picture is the PSP's, as it is).
    format: wgpu::TextureFormat,
    gfx: Gfx,
    /// "Vulkan", for the statistics.
    backend: String,
    egui: egui::Context,
    input: egui_winit::State,
    painter: egui_wgpu::Renderer,
    /// A Wayland compositor places windows itself: no position, no "always on top".
    wayland: bool,
}

struct App {
    options: Options,
    proxy: EventLoopProxy<UserEvent>,
    proto: core::Protocol,
    cfg: Settings,
    mixer: Arc<Mixer>,
    sound: Option<Sound>,
    session: Option<Session>,
    st: Status,
    win: Option<Win>,
    /// Why there is no window, if it could not be made.
    failed: Option<String>,

    /// The newest frame.
    frame: Frame,

    /// Raven Suite Pro (pro.rs), and frame generation's timing.
    pro: Pro,
    /// The newest frame is not on the graphics card yet.
    gfx_dirty: bool,
    /// These graphics cannot draw the Pro pictures: the plain one is shown.
    gfx_off: bool,
    pacer: Pacer,
    look: Option<Look>,
    /// When frame generation's next picture is due; None while it is off.
    next_tick: Option<Instant>,
    /// For "pictures made a second".
    made_seen: u64,
    made_at: Option<Instant>,
    made_rate: f32,
    quiet: u32,

    /// Interaction.
    mouse_in: bool,
    last_move: Instant,
    /// 0 = the bar is hidden, 1 = fully shown.
    overlay: f32,
    cursor_hidden: bool,
    fullscreen: bool,
    occluded: bool,
    menu_open: bool,
    held: bool,
    modifiers: ModifiersState,
    wheel: f32,
    toast: Option<(String, Instant)>,
    asked: Option<(Dialog, After)>,
    /// The window's size and place while it is neither full screen nor maximised.
    normal_size: Option<PhysicalSize<u32>>,
    normal_pos: Option<PhysicalPosition<i32>>,
    clipboard: Option<arboard::Clipboard>,

    /// Plugin installer.
    drives: Vec<PspDrive>,
    drives_checked: Instant,
    sticks: VecDeque<PspDrive>,
    sticks_total: usize,
    /// The password prompt for the udev rules is up.
    allowing: bool,

    next_timer: Instant,
    last_poll: Instant,
    /// egui asked to be drawn again then (an animation of its own).
    repaint_at: Option<Instant>,
    started: Instant,
    /// Pictures drawn while streaming.
    shown: u64,
    quit: bool,
    exit_code: i32,
}

fn model_name(model: u32) -> &'static str {
    match model {
        0 => "PSP-1000",
        1 => "PSP-2000",
        2 | 3 | 6 | 8 => "PSP-3000",
        4 => "PSP Go",
        10 => "PSP Street",
        _ => "PSP",
    }
}

/// Where the picture goes in a window of cw x ch pixels: as large as fits, centred.
fn picture_rect(fw: usize, fh: usize, cw: u32, ch: u32, whole_number: bool) -> [f32; 4] {
    let (fw, fh) = if fw > 0 { (fw as f32, fh as f32) } else { (480.0, 272.0) };
    let (cw, ch) = (cw as f32, ch as f32);
    let mut s = (cw / fw).min(ch / fh);
    if whole_number && s >= 1.0 {
        s = s.floor();
    }
    let (w, h) = ((fw * s + 0.5).floor(), (fh * s + 0.5).floor());
    [((cw - w) / 2.0).floor(), ((ch - h) / 2.0).floor(), w, h]
}

/// The window's icon: the app's tile in Raven Suite (tools/make_icon.py draws it).
fn icon() -> Option<winit::window::Icon> {
    let mut reader = png::Decoder::new(std::io::Cursor::new(&include_bytes!("../assets/icon.png")[..])).read_info().ok()?;
    let mut buf = vec![0; reader.output_buffer_size()?];
    let info = reader.next_frame(&mut buf).ok()?;
    if info.color_type != png::ColorType::Rgba || info.bit_depth != png::BitDepth::Eight {
        return None;
    }
    buf.truncate(info.buffer_size());
    winit::window::Icon::from_rgba(buf, info.width, info.height).ok()
}

impl Win {
    fn open(event_loop: &ActiveEventLoop, cfg: &Settings, software: bool) -> Result<Win, String> {
        #[cfg(all(unix, not(target_os = "macos")))]
        let wayland = {
            use winit::platform::wayland::ActiveEventLoopExtWayland;
            event_loop.is_wayland()
        };
        #[cfg(not(all(unix, not(target_os = "macos"))))]
        let wayland = false;

        let monitors: Vec<_> = event_loop.available_monitors().collect();
        // The first time, the picture twice its size; on a screen with two or more pixels to
        // a point, that many times larger, so the window is not a stamp there.
        let (w, h) = if cfg.win_w >= 240 && cfg.win_h >= 136 {
            (cfg.win_w as u32, cfg.win_h as u32)
        } else {
            let dense = event_loop.primary_monitor().or_else(|| monitors.first().cloned()).map_or(1.0, |m| m.scale_factor());
            let k = dense.floor().clamp(1.0, 4.0) as u32;
            (960 * k, 544 * k)
        };
        let mut attributes = Window::default_attributes()
            .with_title(TITLE)
            .with_inner_size(PhysicalSize::new(w, h))
            .with_min_inner_size(LogicalSize::new(360.0, 220.0))
            .with_theme(Some(Theme::Dark))
            .with_window_icon(icon())
            .with_window_level(if cfg.always_on_top { WindowLevel::AlwaysOnTop } else { WindowLevel::Normal });
        // The remembered position, only if it is still on a screen.
        if cfg.win_x != NO_POSITION && cfg.win_y != NO_POSITION {
            let on_a_screen = monitors.iter().any(|m| {
                let (p, s) = (m.position(), m.size());
                cfg.win_x < p.x + s.width as i32 && cfg.win_x + w as i32 > p.x && cfg.win_y < p.y + s.height as i32 && cfg.win_y + h as i32 > p.y
            });
            if on_a_screen {
                attributes = attributes.with_position(PhysicalPosition::new(cfg.win_x, cfg.win_y));
            }
        }
        // The name a desktop knows the window by (its launcher's, its icon's).
        #[cfg(all(unix, not(target_os = "macos")))]
        {
            use winit::platform::wayland::WindowAttributesExtWayland;
            attributes = WindowAttributesExtWayland::with_name(attributes, TITLE, TITLE);
        }
        let window = Arc::new(event_loop.create_window(attributes).map_err(|e| e.to_string())?);

        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_with_display_handle_from_env(Box::new(event_loop.owned_display_handle())));
        let surface = instance.create_surface(window.clone()).map_err(|e| e.to_string())?;
        let gpu = gfx::open(&instance, Some(&surface), software)?;
        let described = gfx::describe(&gpu.adapter);
        crate::log!("gfx: {described}");

        let size = window.inner_size();
        let capabilities = surface.get_capabilities(&gpu.adapter);
        let mut config = surface.get_default_config(&gpu.adapter, size.width.max(1), size.height.max(1)).ok_or("these graphics cannot draw into a window")?;
        // The picture's colours are the PSP's and go to the screen as they are.
        config.format = capabilities.formats.iter().copied().find(|f| !f.is_srgb()).unwrap_or(config.format);
        let format = config.format.remove_srgb_suffix();
        if format != config.format {
            config.view_formats.push(format);
        }
        // Whole pictures only, in step with the screen.
        config.present_mode = wgpu::PresentMode::AutoVsync;
        if capabilities.alpha_modes.contains(&wgpu::CompositeAlphaMode::Opaque) {
            config.alpha_mode = wgpu::CompositeAlphaMode::Opaque;
        }
        let limit = gpu.device.limits().max_texture_dimension_2d;
        config.width = config.width.min(limit);
        config.height = config.height.min(limit);
        surface.configure(&gpu.device, &config);
        crate::log!("gfx: window {} x {}, {:?} shown as {:?}, {:?}", config.width, config.height, config.format, format, config.present_mode);

        let egui = egui::Context::default();
        egui.set_theme(egui::Theme::Dark);
        let input = egui_winit::State::new(egui.clone(), egui::ViewportId::ROOT, &window, Some(window.scale_factor() as f32), Some(Theme::Dark), Some(limit as usize));
        let painter = egui_wgpu::Renderer::new(&gpu.device, format, egui_wgpu::RendererOptions::default());
        let backend = described.split(',').next().unwrap_or("graphics").to_owned();
        Ok(Win { window, surface, config, format, gfx: Gfx::new(&gpu.adapter, gpu.device, gpu.queue), backend, egui, input, painter, wayland })
    }
}

impl App {
    fn new(options: Options, proxy: EventLoopProxy<UserEvent>) -> App {
        let mut cfg = Settings::load();
        // Test switches for how the plugin reads the picture (see README).
        cfg.stream.cached_read = options.cached_read;
        cfg.stream.compare_reads = options.compare_reads;
        let pro = pro::check();
        let mixer = Arc::new(Mixer::new());
        mixer.set_target_ms(cfg.audio_delay_ms);

        let sound = Sound::start(mixer.clone());
        let for_session = proxy.clone();
        let mut session = Session::new(mixer.clone(), options.demo, move |notice| {
            let _ = for_session.send_event(UserEvent::Notice(notice));
        });
        session.set_options(cfg.stream);
        let st = session.status();
        session.start();

        let now = Instant::now();
        let app = App {
            options,
            proxy,
            proto: core::protocol(),
            cfg,
            mixer,
            sound: Some(sound),
            session: Some(session),
            st,
            win: None,
            failed: None,
            frame: Frame::default(),
            pro,
            gfx_dirty: false,
            gfx_off: false,
            pacer: Pacer::new(),
            look: None,
            next_tick: None,
            made_seen: 0,
            made_at: None,
            made_rate: 0.0,
            quiet: 0,
            mouse_in: false,
            last_move: now,
            overlay: 1.0,
            cursor_hidden: false,
            fullscreen: false,
            occluded: false,
            menu_open: false,
            held: false,
            modifiers: ModifiersState::empty(),
            wheel: 0.0,
            toast: None,
            asked: None,
            normal_size: None,
            normal_pos: None,
            clipboard: None,
            drives: Vec::new(),
            drives_checked: now,
            sticks: VecDeque::new(),
            sticks_total: 0,
            allowing: false,
            next_timer: now,
            last_poll: now,
            repaint_at: None,
            started: now,
            shown: 0,
            quit: false,
            exit_code: 0,
        };
        app.apply_audio();
        app
    }

    fn streaming(&self) -> bool {
        self.st.state == LinkState::Streaming
    }

    fn redraw(&self) {
        if let Some(win) = &self.win {
            win.window.request_redraw();
        }
    }

    // ---- Raven Suite Pro: which picture ---------------------------------------------------------

    /// The picture the settings ask for, as far as this computer may show it.
    fn picture_filter(&self) -> Filter {
        if self.pro.upscaling && !self.gfx_off && self.cfg.upscale == 1 {
            Filter::Upscaled
        } else if self.pro.upscaling && !self.gfx_off && self.cfg.upscale == 2 {
            Filter::PixelArt
        } else if self.cfg.sharp {
            Filter::Sharp
        } else {
            Filter::Smooth
        }
    }

    fn frame_gen_on(&self) -> bool {
        self.pro.frame_generation && self.cfg.frame_gen && !self.gfx_off
    }

    /// After a change of the settings, or of what Pro allows on this computer.
    fn apply_picture(&mut self) {
        // Graphics that cannot draw what is asked for show the plain picture, and say so.
        if !self.gfx_off {
            let (filter, generate) = (self.picture_filter(), self.frame_gen_on());
            let cannot = self.win.as_mut().is_some_and(|win| !win.gfx.can_filter(filter, win.format) || (generate && !win.gfx.can_generate()));
            if cannot {
                crate::log!("gfx: off (these graphics cannot draw {filter:?}{})", if generate { " with pictures in between" } else { "" });
                self.gfx_off = true;
                self.toast = Some(("This computer's graphics cannot draw that picture: the plain one is shown".into(), Instant::now() + Duration::from_millis(6000)));
            }
        }
        let generate = self.frame_gen_on();
        if generate && self.next_tick.is_none() {
            self.next_tick = Some(Instant::now() + TICK);
        } else if !generate {
            self.next_tick = None;
        }
        if let Some(win) = &mut self.win {
            win.gfx.set_motion(generate);
        }
        self.pacer.reset();
        self.look = None;
        self.made_seen = 0;
        self.made_rate = 0.0;
        self.mixer.set_target_ms(self.cfg.audio_delay_ms + if generate { FRAME_GEN_SOUND_MS } else { 0 });
        self.redraw();
    }

    /// Hands the newest frame to the graphics card.
    fn feed_gfx(&mut self, gfx: &mut Gfx) {
        if !self.gfx_dirty || self.frame.pixels.is_empty() || self.frame.width == 0 {
            return;
        }
        self.gfx_dirty = false;
        let generate = self.frame_gen_on();
        let mut follows = false;
        if generate {
            // A cut to another scene has nothing in between.
            let look = Look::of(&self.frame.pixels, self.frame.width, self.frame.height);
            follows = self.look.as_ref().is_some_and(|before| before.followed_by(&look));
            self.look = Some(look);
        }
        gfx.push_frame(&self.frame.pixels, self.frame.width, self.frame.height, follows);
        if generate {
            self.pacer.on_frame(self.frame.psp_us, gfx.can_interpolate());
        }
    }

    // ---- status texts ---------------------------------------------------------------------------

    fn stick(&self) -> Option<&PspDrive> {
        self.drives.first()
    }

    /// Title, explanation and optional button for the screen shown instead of (or over) the
    /// picture. None when the picture needs no cover.
    fn state_card(&self) -> Option<Card> {
        let age = self.st.state_since.elapsed().as_millis();
        let card = |title: &str, body: &str, action: Option<&'static str>| Some(Card { title: title.into(), body: body.into(), action });
        match self.st.state {
            LinkState::NoDevice => card("Waiting for your PSP", "Connect the PSP to this computer with a USB cable and start a game.\nThe picture appears here on its own.", None),
            LinkState::StorageMode => {
                let (body, action) = match self.stick() {
                    None => ("Leave USB mode on the PSP and start a game to begin streaming.", None),
                    Some(d) if d.ready() => ("The PSP-Projector plugin is installed on this PSP.\nLeave USB mode on the PSP and start a game.", None),
                    Some(d) if d.plugin_present && !d.plugin_current => ("This PSP has a different version of the PSP-Projector plugin.", Some("Update plugin")),
                    Some(d) if d.plugin_current => ("The plugin is on this PSP but is switched off.", Some("Switch plugin on")),
                    Some(_) => ("The PSP-Projector plugin is not on this PSP yet.", Some("Install plugin")),
                };
                card("PSP is in USB mode", body, action)
            }
            LinkState::NoAccess if self.allowing => card("Allowing the PSP…", "Enter the administrator's password when the system asks for it.", None),
            LinkState::NoAccess => card(
                "PSP found, but Linux does not let PSP-Projector use it yet",
                "Linux lets only the administrator talk to the PSP over USB. Allow it once for the\nperson at this computer: the system asks for the administrator's password.",
                Some("Allow it"),
            ),
            LinkState::Opening => card(
                "Connecting…",
                if age > 4000 { "The system shows the PSP but it cannot be opened. Close other programs\nthat use it (PSPLink), or replug the cable." } else { "" },
                None,
            ),
            LinkState::WaitingPlugin => card(
                "PSP connected",
                if age > 6000 {
                    "The PSP is not answering. Make sure the PSP-Projector plugin is the only\nscreen-streaming plugin switched on, then restart the game."
                } else {
                    "Starting the stream…"
                },
                None,
            ),
            LinkState::BadVersion => card("The plugin on the PSP needs updating", "Put the PSP in USB mode (Settings > USB Connection) and this window\nwill offer to update it.", None),
            LinkState::Streaming => {
                if self.st.info.is_some_and(|i| i.video_state == self.proto.video_nomem) {
                    return card(
                        "The PSP has no memory to spare for video",
                        if self.cfg.stream.use_game_memory {
                            "This game leaves too little free memory. Sound is still streamed."
                        } else {
                            "Sound is still streamed. To try video anyway, open the menu and turn on\nAdvanced > Let the plugin use game memory."
                        },
                        None,
                    );
                }
                if self.frame.width == 0 && age > 1500 {
                    return card("", "Waiting for the first picture…", None);
                }
                None
            }
        }
    }

    fn bar_text(&self) -> String {
        match self.st.state {
            LinkState::Streaming => {
                let info = self.st.info;
                let mut s = info.map_or("PSP", |i| model_name(i.model)).to_owned();
                if self.frame.width > 0 {
                    s += &format!("   ·   {}×{}", self.frame.width, self.frame.height);
                }
                if self.st.fps > 0.0 {
                    s += &format!("   ·   {:.0} fps", self.st.fps);
                }
                if info.is_some_and(|i| i.video_state == self.proto.video_half) {
                    s += "   ·   half size (PSP low on memory)";
                }
                if info.is_some_and(|i| i.audio_state != self.proto.audio_on) {
                    s += "   ·   no sound";
                }
                // An older plugin streams too, but copies more than it has to.
                if info.is_some_and(|i| i.plugin_version < self.proto.plugin_version) {
                    s += "   ·   plugin update ready (put the PSP in USB mode)";
                }
                s
            }
            LinkState::StorageMode => "PSP in USB mode".into(),
            LinkState::NoAccess => if self.allowing { "Allowing the PSP" } else { "PSP not allowed yet" }.into(),
            LinkState::Opening => "Connecting".into(),
            LinkState::WaitingPlugin => "PSP connected".into(),
            LinkState::BadVersion => "Plugin needs updating".into(),
            LinkState::NoDevice => "No PSP".into(),
        }
    }

    fn stats_text(&self, backend: &str) -> String {
        let s = &self.st;
        let a = self.mixer.stats();
        let mut t = format!("picture  {:.1} fps   {:.2} MB/s   {}×{}\n", s.fps, s.mbps, self.frame.width, self.frame.height);
        let filter = match self.picture_filter() {
            Filter::Upscaled => "upscaled",
            Filter::PixelArt => "pixel art",
            Filter::Sharp => "sharp",
            Filter::Smooth => "smooth",
        };
        t += &format!("window   {backend}   {filter}");
        if self.frame_gen_on() {
            // The pictures in between are timed by this computer's clock, not the screen's.
            t += &format!("   {:.0} pictures a second made in between (own clock)   left out {}", self.made_rate, self.pacer.skipped());
        }
        t += "\n";
        if let Some(st) = &s.stats {
            t += &format!(
                "psp      grab {:.1} ms   send {:.1} ms   skipped {}   priority {}{}\n",
                f64::from(st.capture_us) / 1000.0,
                f64::from(st.send_us) / 1000.0,
                st.video_torn,
                s.capture_priority,
                if s.held_back { " (ahead of the game it slowed the game)" } else { "" }
            );
            if s.game_fps >= 0.0 {
                t += &format!("game     {:.0} pictures a second   nothing new to copy {} times\n", s.game_fps, st.video_same);
            }
            if st.have_more != 0 {
                t += &format!(
                    "threads  game's busiest: priority {} ({}%), {} ({}%)   copying {}%\n",
                    st.busy_prio[0], st.busy_share[0], st.busy_prio[1], st.busy_share[1], st.capture_share
                );
            }
        }
        t += &format!(
            "sound    margin {:.0} ms   speed {:+.2}%   late {}   jumps {}   psp-dropped {}\n",
            a.slack_ms,
            (a.ratio - 1.0) * 100.0,
            a.late_frames,
            a.resyncs,
            s.stats.map_or(0, |st| st.audio_dropped)
        );
        t += &format!("link     lost {}   bad bytes {}   broken frames {}   {}", s.lost_packets, s.bad_bytes, s.broken_frames, s.backend);
        if let Some(info) = &s.info {
            t += &format!("   usb speed {}\n", info.usb_speed);
            t += &format!(
                "memory   video in partition {}   sound in {}   free: kernel {} K  game {} K  spare {} K",
                info.video_partition,
                info.audio_partition,
                info.free_kernel / 1024,
                info.free_user / 1024,
                info.free_ext / 1024
            );
        }
        t
    }

    // ---- painting -------------------------------------------------------------------------------

    fn paint(&mut self) {
        let Some(mut win) = self.win.take() else { return };
        let actions = self.paint_on(&mut win);
        self.win = Some(win);
        for action in actions {
            self.on_action(action);
        }
    }

    fn paint_on(&mut self, win: &mut Win) -> Vec<Action> {
        let mut actions = Vec::new();
        if self.occluded || win.config.width == 0 || win.config.height == 0 {
            return actions;
        }
        let (frame, stale) = match win.surface.get_current_texture() {
            wgpu::CurrentSurfaceTexture::Success(frame) => (frame, false),
            wgpu::CurrentSurfaceTexture::Suboptimal(frame) => (frame, true),
            // Not on the screen right now: nothing to draw on.
            wgpu::CurrentSurfaceTexture::Timeout | wgpu::CurrentSurfaceTexture::Occluded => return actions,
            // The window changed under it (its size, the screen it is on): once more.
            wgpu::CurrentSurfaceTexture::Outdated | wgpu::CurrentSurfaceTexture::Lost => {
                win.surface.configure(win.gfx.device(), &win.config);
                win.window.request_redraw();
                return actions;
            }
            wgpu::CurrentSurfaceTexture::Validation => {
                crate::log!("gfx: the window's picture could not be had");
                return actions;
            }
        };
        let view = frame.texture.create_view(&wgpu::TextureViewDescriptor { format: Some(win.format), ..Default::default() });
        let target = Target { view: &view, format: win.format };
        let mut encoder = win.gfx.device().create_command_encoder(&wgpu::CommandEncoderDescriptor::default());

        let streaming = self.streaming();
        let have = self.frame.width > 0;
        let behind = if streaming && have { [0.0; 3] } else { [0.035, 0.035, 0.043] };
        let card = self.state_card();
        win.gfx.begin(&mut encoder, target, behind);
        // While disconnected, the last picture stays faintly visible.
        if have {
            self.feed_gfx(&mut win.gfx);
            let [x, y, w, h] = picture_rect(self.frame.width, self.frame.height, win.config.width, win.config.height, self.cfg.whole_number);
            let t = if self.frame_gen_on() && streaming { self.pacer.t() } else { 1.0 };
            let picture = Picture { x, y, w, h, filter: self.picture_filter(), opacity: if card.is_some() { 0.18 } else { 1.0 }, behind, t };
            if win.gfx.draw(&mut encoder, target, &picture) && streaming {
                self.shown += 1;
            }
        }

        // Everything over the picture.
        let (dot, now) = (
            match self.st.state {
                LinkState::Streaming => [0.30, 0.85, 0.45],
                LinkState::NoDevice => [0.60, 0.60, 0.62],
                _ => [0.98, 0.75, 0.25],
            },
            Instant::now(),
        );
        let view_of_it = ui::View {
            cfg: &self.cfg,
            pro: self.pro,
            filter: self.picture_filter(),
            frame_gen: self.frame_gen_on(),
            fullscreen: self.fullscreen,
            can_top: !win.wayland,
            overlay: self.overlay,
            dot,
            bar_text: self.bar_text(),
            card,
            stats: (self.cfg.show_stats && streaming).then(|| self.stats_text(&win.backend)),
            toast: self.toast.as_ref().filter(|(_, until)| now < *until).map(|(text, _)| text.as_str()),
            dialog: self.asked.as_ref().map(|(dialog, _)| dialog),
            hide_cursor: self.cursor_hidden,
        };
        let mut seen = ui::Seen::default();
        let raw = win.input.take_egui_input(&win.window);
        let out = win.egui.run_ui(raw, |ui| seen = ui::draw(ui, &view_of_it, &mut actions));
        drop(view_of_it);
        win.input.handle_platform_output(&win.window, out.platform_output);
        let jobs = win.egui.tessellate(out.shapes, out.pixels_per_point);
        let screen = egui_wgpu::ScreenDescriptor { size_in_pixels: [win.config.width, win.config.height], pixels_per_point: out.pixels_per_point };
        // egui's own textures (its fonts): new and changed ones before drawing, gone ones after.
        let mut textures = out.textures_delta;
        for (id, deltas) in textures.set.drain() {
            for delta in &deltas {
                win.painter.update_texture(win.gfx.device(), win.gfx.queue(), id, delta);
            }
        }
        let mut buffers = win.painter.update_buffers(win.gfx.device(), win.gfx.queue(), &mut encoder, &jobs, &screen);
        {
            let mut pass = encoder
                .begin_render_pass(&wgpu::RenderPassDescriptor {
                    label: None,
                    color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                        view: &view,
                        depth_slice: None,
                        resolve_target: None,
                        ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
                    })],
                    depth_stencil_attachment: None,
                    timestamp_writes: None,
                    occlusion_query_set: None,
                    multiview_mask: None,
                })
                .forget_lifetime();
            win.painter.render(&mut pass, &jobs, &screen);
        }
        for id in textures.free.drain() {
            win.painter.free_texture(&id);
        }
        win.gfx.flush();
        buffers.push(encoder.finish());
        win.gfx.queue().submit(buffers);
        win.gfx.queue().present(frame);
        if stale {
            win.surface.configure(win.gfx.device(), &win.config);
        }

        // An animation of egui's own (a menu that opens) asks for its next picture.
        if let Some(delay) = out.viewport_output.get(&egui::ViewportId::ROOT).map(|v| v.repaint_delay) {
            if delay.is_zero() {
                win.window.request_redraw();
            } else if delay < Duration::from_secs(3600) {
                self.repaint_at = Some(now + delay);
            }
        }
        // Pro may have come or gone since the window opened: looked at when the menu opens.
        if seen.menu_open && !self.menu_open {
            actions.insert(0, Action::MenuOpened);
        }
        self.menu_open = seen.menu_open;
        self.held = seen.held;
        actions
    }

    fn show_toast(&mut self, text: impl Into<String>) {
        self.toast = Some((text.into(), Instant::now() + TOAST));
        self.redraw();
    }

    fn say(&mut self, title: &str, text: impl Into<String>, after: After) {
        self.asked = Some((Dialog { title: title.into(), text: text.into(), question: false }, after));
        self.redraw();
    }

    // ---- actions --------------------------------------------------------------------------------

    fn apply_audio(&self) {
        if let Some(sound) = &self.sound {
            sound.set_volume(self.cfg.volume as f32 / 100.0);
            sound.set_muted(self.cfg.muted);
        }
    }

    fn apply_stream(&mut self) {
        if let Some(session) = &self.session {
            session.set_options(self.cfg.stream);
        }
        self.cfg.save();
    }

    fn set_fullscreen(&mut self, on: bool) {
        if on == self.fullscreen {
            return;
        }
        if let Some(win) = &self.win {
            win.window.set_fullscreen(on.then_some(Fullscreen::Borderless(None)));
        }
        self.fullscreen = on;
        self.redraw();
    }

    /// Resize the window so the picture is shown at a whole multiple.
    fn set_window_scale(&mut self, k: i32) {
        self.set_fullscreen(false);
        if let Some(win) = &self.win {
            if win.window.is_maximized() {
                win.window.set_maximized(false);
            }
            let now = win.window.request_inner_size(PhysicalSize::new(480 * k as u32, 272 * k as u32));
            // Windows and X11 answer later, with a resize like any other. Wayland takes the
            // size at once and says nothing more about it.
            if let Some(size) = now {
                self.resized(size);
            }
        }
    }

    fn save_screenshot(&mut self) {
        if self.frame.pixels.is_empty() || self.frame.width == 0 {
            self.show_toast("Nothing to capture yet");
            return;
        }
        let saved = paths::screenshot_dir().and_then(|dir| screenshot::save_in(&dir, &self.frame.pixels, self.frame.width, self.frame.height, &screenshot::local_time()));
        match saved {
            Some(_) => self.show_toast(format!("Saved to {}", paths::screenshot_dir_name())),
            None => self.show_toast("Could not save the screenshot"),
        }
    }

    fn copy_screenshot(&mut self) {
        if self.frame.pixels.is_empty() || self.frame.width == 0 {
            self.show_toast("Nothing to copy yet");
            return;
        }
        let ok = screenshot::copy(&mut self.clipboard, &self.frame.pixels, self.frame.width, self.frame.height);
        self.show_toast(if ok { "Screenshot copied" } else { "Could not use the clipboard" });
    }

    fn refresh_drives(&mut self) {
        self.drives = installer::find_psp_drives(installer::PLUGIN);
        self.drives_checked = Instant::now();
    }

    fn install_flow(&mut self) {
        self.refresh_drives();
        if self.drives.is_empty() {
            self.say(
                TITLE,
                "No PSP memory stick was found.\n\nOn the PSP, quit the game, go to Settings > USB Connection, wait until the memory stick shows up on this computer, then try again.",
                After::Nothing,
            );
            return;
        }
        self.sticks = self.drives.iter().cloned().collect();
        self.sticks_total = self.sticks.len();
        self.next_stick();
    }

    /// The next memory stick that was found: a question for one that needs the plugin.
    fn next_stick(&mut self) {
        while let Some(d) = self.sticks.pop_front() {
            let name = d.name();
            if d.ready() {
                if self.sticks_total == 1 {
                    self.say(TITLE, format!("The plugin on the memory stick ({name}) is already installed and up to date.\n\nLeave USB mode on the PSP and start a game."), After::NextStick);
                    return;
                }
                continue;
            }
            let sep = std::path::MAIN_SEPARATOR;
            let text = format!(
                "Install the PSP-Projector plugin on the PSP memory stick ({name})?\n\n\
                 This copies one file, SEPLUGINS{sep}psp-projector.prx, and adds up to two lines to SEPLUGINS{sep}PLUGINS.TXT so that the custom firmware (ARK-4) loads it with games (UMD and ISO) and with homebrew. \
                 Nothing else on the memory stick is changed, and a copy of the old PLUGINS.TXT is kept next to it."
            );
            self.asked = Some((Dialog { title: TITLE.into(), text, question: true }, After::Install(d)));
            self.redraw();
            return;
        }
        self.refresh_drives();
        self.redraw();
    }

    /// A message was answered.
    fn answered(&mut self, ok: bool) {
        let Some((_, after)) = self.asked.take() else { return };
        match after {
            After::Nothing => {}
            After::NextStick => self.next_stick(),
            After::Install(d) if ok => match installer::install_plugin(&d, installer::PLUGIN) {
                Ok(()) => self.say(TITLE, "The plugin is installed.\n\nLeave USB mode on the PSP and start a game. The picture appears in this window.", After::NextStick),
                Err(why) => self.say(TITLE, why, After::NextStick),
            },
            After::Install(_) => self.next_stick(),
        }
        self.redraw();
    }

    /// Linux: installs the rules that let this user open the PSP. The system asks for the
    /// administrator's password, so it waits on a thread of its own.
    fn allow(&mut self) {
        if self.allowing {
            return;
        }
        self.allowing = true;
        let proxy = self.proxy.clone();
        let started = std::thread::Builder::new().name("allow".into()).spawn(move || {
            let _ = proxy.send_event(UserEvent::Allowed(access::allow()));
        });
        if started.is_err() {
            self.allowing = false;
        }
        self.redraw();
    }

    fn show_about(&mut self) {
        let text = format!(
            "PSP-Projector {}\n\n\
             Shows the screen of a PSP running custom firmware (ARK-4) and plays its sound, over the USB cable.\n\n\
             F11  fullscreen          F12  save screenshot\n\
             Ctrl+C  copy screenshot  M  mute\n\
             1–4  window size         Mouse wheel  volume\n\n\
             To share on Discord, share this window. The controls only appear while the mouse is over it.\n\n\
             The “Upscaled” picture uses AMD FidelityFX Super Resolution 1 (© 2021 Advanced Micro Devices, Inc., MIT licence).",
            env!("PPJ_APP_VERSION")
        );
        self.say("About PSP-Projector", text, After::Nothing);
    }

    /// Looks at Raven Suite Pro again: the entitlement may be minutes old.
    fn check_pro(&mut self) {
        let now = pro::check();
        if now != self.pro {
            self.pro = now;
            self.apply_picture();
        }
    }

    /// A Pro feature was asked for. Says what to do when this computer has none.
    fn pro_allows(&mut self, feature: fn(&Pro) -> bool, what: &str) -> bool {
        self.check_pro();
        if feature(&self.pro) {
            return true;
        }
        let mut text = format!("{what} is part of Raven Suite Pro, the thank-you for people who support the project.\n\n");
        text += if self.pro.expired {
            "Raven Suite has not been able to check this computer's licence key for 30 days, so Pro is paused. Open Raven Suite once while the computer is online, then choose this again."
        } else if self.pro.found {
            "Raven Suite's Pro on this computer could not be confirmed. Open Raven Suite, look at its Pro page, then choose this again."
        } else {
            "Supporters switch it on in Raven Suite, the app that installs PSP-Projector: open its Pro page and enter the key. PSP-Projector then finds it by itself.\n\nMore at raven-suite.com"
        };
        self.say("Raven Suite Pro", text, After::Nothing);
        false
    }

    fn on_command(&mut self, cmd: Cmd) {
        match cmd {
            Cmd::Fps(div) => {
                self.cfg.stream.fps_div = div;
                self.apply_stream();
            }
            Cmd::FullColour(on) => {
                self.cfg.stream.full_color = on;
                self.apply_stream();
            }
            Cmd::Sharp | Cmd::Smooth => {
                self.cfg.sharp = cmd == Cmd::Sharp;
                self.cfg.upscale = 0;
                self.apply_picture();
            }
            Cmd::Upscaled | Cmd::PixelArt => {
                if !self.pro_allows(|p| p.upscaling, if cmd == Cmd::Upscaled { "The upscaled picture" } else { "The pixel-art picture" }) {
                    return;
                }
                self.cfg.upscale = if cmd == Cmd::Upscaled { 1 } else { 2 };
                self.gfx_off = false; // asked for again: tried again
                self.apply_picture();
            }
            Cmd::FrameGen => {
                if !self.pro_allows(|p| p.frame_generation, "Frame generation") {
                    return;
                }
                self.cfg.frame_gen = !self.cfg.frame_gen;
                self.gfx_off = false;
                self.apply_picture();
                if self.frame_gen_on() {
                    self.show_toast("Frame generation on: pictures are made between the game's own");
                }
            }
            Cmd::WholeNumber => self.cfg.whole_number = !self.cfg.whole_number,
            Cmd::Priority(priority) => {
                self.cfg.stream.priority = priority;
                self.apply_stream();
            }
            Cmd::Delay(ms) => {
                self.cfg.audio_delay_ms = ms;
                self.mixer.set_target_ms(ms + if self.frame_gen_on() { FRAME_GEN_SOUND_MS } else { 0 });
            }
            Cmd::Size(k) => self.set_window_scale(k),
            Cmd::Topmost => {
                self.cfg.always_on_top = !self.cfg.always_on_top;
                if let Some(win) = &self.win {
                    win.window.set_window_level(if self.cfg.always_on_top { WindowLevel::AlwaysOnTop } else { WindowLevel::Normal });
                }
            }
            Cmd::Stats => self.cfg.show_stats = !self.cfg.show_stats,
            Cmd::Fullscreen => self.set_fullscreen(!self.fullscreen),
            Cmd::Mute => {
                self.cfg.muted = !self.cfg.muted;
                self.apply_audio();
            }
            Cmd::ShotSave => self.save_screenshot(),
            Cmd::ShotCopy => self.copy_screenshot(),
            Cmd::ShotFolder => {
                if let Some(dir) = paths::screenshot_dir() {
                    screenshot::open_folder(&dir);
                }
            }
            Cmd::GameMemory => {
                self.cfg.stream.use_game_memory = !self.cfg.stream.use_game_memory;
                self.apply_stream();
            }
            Cmd::Install => self.install_flow(),
            Cmd::About => self.show_about(),
        }
        self.cfg.save();
        self.redraw();
    }

    fn on_action(&mut self, action: Action) {
        match action {
            Action::Cmd(cmd) => self.on_command(cmd),
            Action::Volume(volume) => {
                if volume != self.cfg.volume || self.cfg.muted {
                    self.cfg.volume = volume;
                    self.cfg.muted = false;
                    self.apply_audio();
                    self.redraw();
                }
            }
            Action::VolumeDone => self.cfg.save(),
            Action::Card => {
                if self.st.state == LinkState::NoAccess {
                    self.allow();
                } else {
                    self.install_flow();
                }
            }
            Action::DoubleClick => self.set_fullscreen(!self.fullscreen),
            Action::MenuOpened => self.check_pro(),
            Action::Answer(ok) => self.answered(ok),
        }
    }

    // ---- the window's events --------------------------------------------------------------------

    fn pull_status(&mut self) {
        let before = self.st.state;
        if let Some(session) = &self.session {
            self.st = session.status();
        }
        if before != self.st.state {
            // Another stream: its first frame follows nothing.
            self.pacer.reset();
            self.look = None;
        }
        if self.st.state == LinkState::StorageMode && (before != self.st.state || self.drives_checked.elapsed() > Duration::from_millis(2000)) {
            self.refresh_drives();
        }
    }

    fn on_timer(&mut self) {
        let now = Instant::now();
        let mut dirty = false;

        // The bar shows while the mouse moves over the window, and always while there is no
        // picture (so the settings are easy to find).
        let want = !self.streaming() || self.held || self.menu_open || self.asked.is_some() || (self.mouse_in && now.duration_since(self.last_move) < OVERLAY_HOLD);
        let target = if want { 1.0 } else { 0.0 };
        if self.overlay != target {
            self.overlay = if want { (self.overlay + 0.34).min(1.0) } else { (self.overlay - 0.12).max(0.0) };
            dirty = true;
        }
        let hide = self.streaming() && self.mouse_in && !want;
        if hide != self.cursor_hidden {
            self.cursor_hidden = hide;
            dirty = true;
        }
        if self.toast.as_ref().is_some_and(|(_, until)| now >= *until) {
            self.toast = None;
            dirty = true;
        }
        if self.repaint_at.is_some_and(|at| now >= at) {
            self.repaint_at = None;
            dirty = true;
        }
        // Status screens contain text that changes with time.
        if now.duration_since(self.last_poll) > Duration::from_millis(500) {
            self.last_poll = now;
            if self.next_tick.is_some() {
                let made = self.pacer.made();
                if let Some(at) = self.made_at {
                    let ms = now.duration_since(at).as_millis() as f32;
                    if made >= self.made_seen && ms > 0.0 {
                        self.made_rate = (made - self.made_seen) as f32 * 1000.0 / ms;
                    }
                }
                self.made_seen = made;
                self.made_at = Some(now);
                self.quiet += 1;
                if self.quiet % 4 == 0 {
                    crate::log!("framegen: {:.0} pictures a second made in between, {} left out, steps {}, own clock", self.made_rate, self.pacer.skipped(), self.pacer.steps());
                }
            }
            if !self.streaming() || self.cfg.show_stats {
                self.pull_status();
                dirty = true;
            }
        }
        if self.options.quit_after.is_some_and(|after| self.started.elapsed().as_secs_f64() >= after) {
            self.end_of_trial();
        }
        if dirty {
            self.redraw();
        }
    }

    /// "--quit-after": says what was drawn and played, and ends. The exit code tells whether a
    /// picture got into the window.
    fn end_of_trial(&mut self) {
        let records = self.mixer.stats().records;
        let (backend, size) = self.win.as_ref().map_or(("no window".to_owned(), (0, 0)), |w| (w.backend.clone(), (w.config.width, w.config.height)));
        println!(
            "PSP-Projector {}: {} pictures of {} x {} drawn in a window of {} x {} ({backend}), {} in between; {} sound records, sound device {}",
            env!("PPJ_APP_VERSION"),
            self.shown,
            self.frame.width,
            self.frame.height,
            size.0,
            size.1,
            self.pacer.made(),
            records,
            if self.sound.as_ref().is_some_and(Sound::device_ok) { "open" } else { "not there" }
        );
        self.exit_code = if self.shown > 0 && records > 0 { 0 } else { 1 };
        self.quit = true;
    }

    fn on_frame(&mut self) {
        let Some(session) = &self.session else { return };
        if !session.get_frame(&mut self.frame) {
            return;
        }
        self.gfx_dirty = true;
        if self.next_tick.is_some() && self.streaming() {
            // Shown when its turn comes (on_tick).
            if let Some(mut win) = self.win.take() {
                self.feed_gfx(&mut win.gfx);
                self.win = Some(win);
            }
        } else {
            self.redraw();
        }
    }

    fn on_wheel(&mut self, delta: MouseScrollDelta) {
        if self.menu_open || self.asked.is_some() {
            return;
        }
        self.wheel += match delta {
            MouseScrollDelta::LineDelta(_, y) => y,
            // A touchpad tells pixels: 40 of them count as one notch.
            MouseScrollDelta::PixelDelta(p) => p.y as f32 / 40.0,
        };
        let steps = self.wheel.trunc() as i32;
        if steps != 0 {
            self.wheel -= steps as f32;
            self.cfg.volume = (self.cfg.volume + steps * 5).clamp(0, 100);
            self.cfg.muted = false;
            self.apply_audio();
            self.cfg.save();
            self.last_move = Instant::now();
            self.show_toast(format!("Volume {}%", self.cfg.volume));
        }
    }

    fn on_key(&mut self, event: &KeyEvent) {
        // A message or the menu has the keys while it is up (egui hands them on).
        if event.state != ElementState::Pressed || event.repeat || self.asked.is_some() || self.menu_open {
            return;
        }
        let letter = |c: &str| matches!(event.logical_key.as_ref(), Key::Character(k) if k.eq_ignore_ascii_case(c));
        // The keys of the digit row, whatever the keyboard's layout prints on them.
        let digit = match event.physical_key {
            PhysicalKey::Code(KeyCode::Digit1 | KeyCode::Numpad1) => 1,
            PhysicalKey::Code(KeyCode::Digit2 | KeyCode::Numpad2) => 2,
            PhysicalKey::Code(KeyCode::Digit3 | KeyCode::Numpad3) => 3,
            PhysicalKey::Code(KeyCode::Digit4 | KeyCode::Numpad4) => 4,
            _ => (1..=4).find(|k| letter(&k.to_string())).unwrap_or(0),
        };
        match event.logical_key.as_ref() {
            Key::Named(NamedKey::F11) => self.set_fullscreen(!self.fullscreen),
            Key::Named(NamedKey::Escape) => self.set_fullscreen(false),
            Key::Named(NamedKey::F12) => self.save_screenshot(),
            _ if letter("m") => self.on_command(Cmd::Mute),
            // (Command+C on a Mac.)
            _ if letter("c") && (self.modifiers.control_key() || self.modifiers.super_key()) => self.copy_screenshot(),
            _ if digit != 0 => self.set_window_scale(digit),
            _ => {}
        }
    }

    /// Remembers the window's size and place while it is an ordinary window.
    fn note_place(&mut self) {
        let Some(win) = &self.win else { return };
        self.fullscreen = win.window.fullscreen().is_some();
        if self.fullscreen || win.window.is_maximized() || win.window.is_minimized() == Some(true) {
            return;
        }
        let size = win.window.inner_size();
        if size.width > 0 && size.height > 0 {
            self.normal_size = Some(size);
        }
        // (A Wayland compositor does not tell where a window is.)
        if let Ok(pos) = win.window.outer_position() {
            if !win.wayland {
                self.normal_pos = Some(pos);
            }
        }
    }

    fn resized(&mut self, size: PhysicalSize<u32>) {
        if let Some(win) = &mut self.win {
            let limit = win.gfx.max_size();
            win.config.width = size.width.min(limit);
            win.config.height = size.height.min(limit);
            if size.width > 0 && size.height > 0 {
                win.surface.configure(win.gfx.device(), &win.config);
            }
        }
        self.note_place();
        self.redraw();
    }

    fn save_window_pos(&mut self) {
        if let Some(size) = self.normal_size {
            self.cfg.win_w = size.width as i32;
            self.cfg.win_h = size.height as i32;
        }
        if let Some(pos) = self.normal_pos {
            self.cfg.win_x = pos.x;
            self.cfg.win_y = pos.y;
        }
    }

    fn on_tick(&mut self) {
        if self.win.is_some() && self.streaming() && self.pacer.tick() {
            self.redraw();
        }
    }
}

impl ApplicationHandler<UserEvent> for App {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.win.is_some() || self.failed.is_some() {
            return;
        }
        match Win::open(event_loop, &self.cfg, self.options.software) {
            Ok(win) => {
                self.win = Some(win);
                self.note_place();
                self.apply_picture();
            }
            Err(why) => {
                crate::log!("no window: {why}");
                self.failed = Some(why);
                event_loop.exit();
            }
        }
    }

    fn window_event(&mut self, event_loop: &ActiveEventLoop, _: WindowId, event: WindowEvent) {
        if event == WindowEvent::RedrawRequested {
            self.paint();
            return;
        }
        if let Some(win) = &mut self.win {
            // egui sees everything first: its menu and messages live on what the mouse does.
            if win.input.on_window_event(&win.window, &event).repaint {
                win.window.request_redraw();
            }
        }
        match event {
            WindowEvent::CloseRequested => {
                self.save_window_pos();
                self.cfg.save();
                event_loop.exit();
            }
            WindowEvent::Resized(size) => self.resized(size),
            WindowEvent::Moved(_) => self.note_place(),
            WindowEvent::ScaleFactorChanged { .. } => self.redraw(),
            WindowEvent::Occluded(occluded) => {
                self.occluded = occluded;
                self.redraw();
            }
            WindowEvent::CursorMoved { .. } | WindowEvent::CursorEntered { .. } => {
                self.mouse_in = true;
                self.last_move = Instant::now();
            }
            WindowEvent::CursorLeft { .. } => {
                self.mouse_in = false;
                self.redraw();
            }
            WindowEvent::MouseWheel { delta, .. } => self.on_wheel(delta),
            WindowEvent::ModifiersChanged(modifiers) => self.modifiers = modifiers.state(),
            WindowEvent::KeyboardInput { event, .. } => self.on_key(&event),
            _ => {}
        }
    }

    fn user_event(&mut self, _: &ActiveEventLoop, event: UserEvent) {
        match event {
            UserEvent::Notice(Notice::Frame) => self.on_frame(),
            UserEvent::Notice(Notice::Status) => {
                self.pull_status();
                self.redraw();
            }
            UserEvent::Raise => {
                if let Some(win) = &self.win {
                    win.window.set_minimized(false);
                    win.window.focus_window();
                    // Where a program may not take the front by itself, its entry lights up.
                    win.window.request_user_attention(Some(winit::window::UserAttentionType::Informational));
                }
            }
            UserEvent::Allowed(result) => {
                self.allowing = false;
                match result {
                    Ok(text) => self.show_toast(text),
                    Err(text) => self.say(TITLE, text, After::Nothing),
                }
            }
        }
    }

    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        let now = Instant::now();
        if now >= self.next_timer {
            self.next_timer = now + TIMER;
            self.on_timer();
        }
        if let Some(at) = self.next_tick {
            if now >= at {
                // Kept to the 60 a second on average; after a long stop, from now.
                self.next_tick = Some(if at + TICK > now { at + TICK } else { now + TICK });
                self.on_tick();
            }
        }
        if self.quit {
            event_loop.exit();
            return;
        }
        let wake = self.next_tick.map_or(self.next_timer, |tick| tick.min(self.next_timer));
        event_loop.set_control_flow(ControlFlow::WaitUntil(wake));
    }
}

/// Runs the app until its window is closed. The exit code.
pub fn run(options: Options, instance: Option<Instance>) -> i32 {
    let event_loop = match EventLoop::<UserEvent>::with_user_event().build() {
        Ok(event_loop) => event_loop,
        Err(e) => {
            eprintln!("PSP-Projector could not start its window ({e}).");
            return 1;
        }
    };
    let proxy = event_loop.create_proxy();
    if let Some(instance) = &instance {
        let raise = proxy.clone();
        instance.listen(move || {
            let _ = raise.send_event(UserEvent::Raise);
        });
    }
    let mut app = App::new(options, proxy);
    let ran = event_loop.run_app(&mut app);

    if let Some(mut session) = app.session.take() {
        session.stop();
    }
    app.sound = None;
    if let Some(why) = &app.failed {
        eprintln!("PSP-Projector could not start its window ({why}).");
        return 1;
    }
    if let Err(e) = ran {
        eprintln!("PSP-Projector ended: {e}.");
        return 1;
    }
    app.exit_code
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_picture_fills_the_window_and_keeps_its_shape() {
        // A window of exactly twice the picture.
        assert_eq!(picture_rect(480, 272, 960, 544, false), [0.0, 0.0, 960.0, 544.0]);
        // Wider than the picture: bars left and right.
        assert_eq!(picture_rect(480, 272, 1920, 1080, false), [7.0, 0.0, 1906.0, 1080.0]);
        // Whole-number sizes only: three times, centred.
        assert_eq!(picture_rect(480, 272, 1920, 1080, true), [240.0, 132.0, 1440.0, 816.0]);
        // Smaller than the picture: whole numbers do not apply.
        assert_eq!(picture_rect(480, 272, 240, 200, true), [0.0, 32.0, 240.0, 136.0]);
        // No frame yet: where a PSP's picture would go.
        assert_eq!(picture_rect(0, 0, 960, 544, false), [0.0, 0.0, 960.0, 544.0]);
    }

    #[test]
    fn a_tick_is_one_refresh_of_the_psps_screen() {
        assert_eq!(TICK.as_micros() as i64, core::psp_vblank_us());
    }

    #[test]
    fn the_window_has_its_icon_and_every_psp_its_name() {
        assert!(icon().is_some());
        assert_eq!([model_name(0), model_name(1), model_name(3), model_name(4), model_name(10), model_name(7)], ["PSP-1000", "PSP-2000", "PSP-3000", "PSP Go", "PSP Street", "PSP"]);
    }
}
