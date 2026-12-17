//! What is drawn over the picture: the bar with its buttons, the screens shown instead of the
//! picture ("Waiting for your PSP"), the statistics, short notes, the menu and the messages.
//! Sizes, colours and texts are the Windows app's (pc/src/app.cpp); the drawing is egui's.
//!
//! Nothing here changes anything: what the person did comes back as a list of `Action`s.

use egui::{pos2, vec2, Align2, Color32, FontId, Id, Pos2, Rect, Response, Sense, Stroke, Ui};

use crate::gfx::Filter;
use crate::pro::Pro;
use crate::settings::Settings;

/// A choice in the menu, a key or a button.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Cmd {
    /// 1 = 60 fps, 2 = 30, 3 = 20, 4 = 15
    Fps(i32),
    FullColour(bool),
    Sharp,
    Smooth,
    Upscaled,
    PixelArt,
    WholeNumber,
    FrameGen,
    /// 0 automatic, 1 game first, 2 balanced, 3 stream first
    Priority(i32),
    /// Milliseconds.
    Delay(i32),
    /// The picture this many times its size.
    Size(i32),
    Fullscreen,
    Topmost,
    Stats,
    Mute,
    ShotSave,
    ShotCopy,
    ShotFolder,
    GameMemory,
    Install,
    About,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    Cmd(Cmd),
    /// The volume slider was moved: 0..100.
    Volume(i32),
    /// It was let go.
    VolumeDone,
    /// The button of the screen shown instead of the picture.
    Card,
    /// A double click on the picture.
    DoubleClick,
    /// The menu was opened (the window notes it; `draw` never says so itself).
    MenuOpened,
    /// The message's OK (true), or Cancel, Esc or a click beside it.
    Answer(bool),
}

/// The screen shown instead of (or over) the picture.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Card {
    pub title: String,
    pub body: String,
    pub action: Option<&'static str>,
}

/// A message to answer before anything else.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Dialog {
    pub title: String,
    pub text: String,
    /// OK and Cancel, instead of OK alone.
    pub question: bool,
}

/// What to draw.
pub struct View<'a> {
    pub cfg: &'a Settings,
    pub pro: Pro,
    pub filter: Filter,
    pub frame_gen: bool,
    pub fullscreen: bool,
    /// "Always on top" can be done here (not on Wayland).
    pub can_top: bool,
    /// How much of the bar shows: 0 hidden, 1 all of it.
    pub overlay: f32,
    /// The colour of the bar's dot.
    pub dot: [f32; 3],
    pub bar_text: String,
    pub card: Option<Card>,
    pub stats: Option<String>,
    pub toast: Option<&'a str>,
    pub dialog: Option<&'a Dialog>,
    pub hide_cursor: bool,
}

/// What the drawing found.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Seen {
    pub menu_open: bool,
    /// A button of the bar is held down, or the volume is being dragged.
    pub held: bool,
}

fn white(alpha: f32) -> Color32 {
    Color32::from_white_alpha((alpha.clamp(0.0, 1.0) * 255.0).round() as u8)
}

fn black(alpha: f32) -> Color32 {
    Color32::from_black_alpha((alpha.clamp(0.0, 1.0) * 255.0).round() as u8)
}

fn colour(rgb: [f32; 3], alpha: f32) -> Color32 {
    let part = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u8;
    Color32::from_rgba_unmultiplied(part(rgb[0]), part(rgb[1]), part(rgb[2]), part(alpha))
}

// ---- the bar ------------------------------------------------------------------------------------

#[derive(Clone, Copy)]
enum Icon {
    Volume,
    Mute,
    Camera,
    Full,
    Window,
    Gear,
}

impl Icon {
    /// Drawn in lines, 16 points across, around `c`.
    fn paint(self, painter: &egui::Painter, c: Pos2, ink: Color32) {
        let stroke = Stroke::new(1.4, ink);
        let at = |x: f32, y: f32| pos2(c.x + x, c.y + y);
        let lines = |points: &[(f32, f32)]| {
            painter.add(egui::Shape::line(points.iter().map(|&(x, y)| at(x, y)).collect(), stroke));
        };
        let speaker = || {
            painter.add(egui::Shape::closed_line(
                [(-7.0, -2.5), (-4.5, -2.5), (-1.0, -6.0), (-1.0, 6.0), (-4.5, 2.5), (-7.0, 2.5)].iter().map(|&(x, y)| at(x, y)).collect(),
                stroke,
            ));
        };
        // Part of a circle around (-1, 0): a sound wave.
        let wave = |radius: f32| {
            let points: Vec<(f32, f32)> = (-4..=4).map(|i| (i as f32 * 0.19).sin_cos()).map(|(s, co)| (-1.0 + radius * co, radius * s)).collect();
            lines(&points);
        };
        match self {
            Icon::Volume => {
                speaker();
                wave(4.0);
                wave(7.5);
            }
            Icon::Mute => {
                speaker();
                lines(&[(2.5, -3.0), (7.5, 3.0)]);
                lines(&[(2.5, 3.0), (7.5, -3.0)]);
            }
            Icon::Camera => {
                painter.rect_stroke(Rect::from_min_max(at(-7.5, -4.0), at(7.5, 6.0)), 2.0, stroke, egui::StrokeKind::Middle);
                painter.circle_stroke(at(0.0, 1.0), 2.8, stroke);
                lines(&[(-3.0, -4.0), (-1.8, -6.2), (1.8, -6.2), (3.0, -4.0)]);
            }
            Icon::Full => {
                for (sx, sy) in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)] {
                    lines(&[(7.0 * sx, 2.5 * sy), (7.0 * sx, 7.0 * sy), (2.5 * sx, 7.0 * sy)]);
                }
            }
            Icon::Window => {
                for (sx, sy) in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)] {
                    lines(&[(7.0 * sx, 3.0 * sy), (3.0 * sx, 3.0 * sy), (3.0 * sx, 7.0 * sy)]);
                }
            }
            Icon::Gear => {
                painter.circle_stroke(c, 2.4, stroke);
                painter.circle_stroke(c, 5.2, stroke);
                for i in 0..8 {
                    let (s, co) = (i as f32 * std::f32::consts::FRAC_PI_4).sin_cos();
                    lines(&[(5.2 * co, 5.2 * s), (7.4 * co, 7.4 * s)]);
                }
            }
        }
    }
}

fn icon_button(ui: &Ui, name: &str, x: f32, y: f32, size: f32, alpha: f32, icon: Icon, seen: &mut Seen) -> Response {
    let rect = Rect::from_min_size(pos2(x, y), vec2(size, size));
    let response = ui.interact(rect, Id::unique(name), Sense::click());
    let down = response.is_pointer_button_down_on();
    seen.held |= down;
    if down || response.hovered() {
        ui.painter().rect_filled(rect, 6.0, white(if down { 0.28 } else { 0.16 } * alpha));
    }
    icon.paint(ui.painter(), rect.center(), white(0.95 * alpha));
    response
}

/// The bar along the top. The menu button's response, to hang the menu on.
fn bar(ui: &Ui, v: &View<'_>, cw: f32, actions: &mut Vec<Action>, seen: &mut Seen) -> Response {
    let (bar_h, btn, gap, margin) = (48.0, 34.0, 4.0, 8.0);
    let alpha = v.overlay;
    let painter = ui.painter();

    // A soft dark fade so the controls read on any picture.
    let bands = 12;
    for i in 0..bands {
        let (t0, t1) = (i as f32 / bands as f32, (i + 1) as f32 / bands as f32);
        let a = 0.72 * (1.0 - t0) * (1.0 - t0);
        painter.rect_filled(Rect::from_min_max(pos2(0.0, t0 * bar_h * 1.5), pos2(cw, t1 * bar_h * 1.5)), 0.0, black(a * alpha));
    }

    let y = (bar_h - btn) / 2.0;
    let mut x = cw - margin - btn;
    let gear = icon_button(ui, "menu", x, y, btn, alpha, Icon::Gear, seen);
    x -= btn + gap;
    if icon_button(ui, "fullscreen", x, y, btn, alpha, if v.fullscreen { Icon::Window } else { Icon::Full }, seen).clicked() {
        actions.push(Action::Cmd(Cmd::Fullscreen));
    }
    x -= btn + gap;
    if icon_button(ui, "screenshot", x, y, btn, alpha, Icon::Camera, seen).clicked() {
        actions.push(Action::Cmd(Cmd::ShotSave));
    }

    // Volume: slider, then the speaker button to its left.
    let slider_w = 84.0;
    x -= slider_w + gap * 3.0;
    let slider = Rect::from_min_size(pos2(x, y), vec2(slider_w, btn));
    let response = ui.interact(slider, Id::unique("volume"), Sense::click_and_drag());
    let (down, let_go) = (response.is_pointer_button_down_on(), response.drag_stopped() || response.clicked());
    seen.held |= down;
    // (A quick click is pressed and let go within one picture.)
    if down || let_go {
        if let Some(p) = response.interact_pointer_pos() {
            let t = (p.x - (slider.left() + 6.0)) / (slider_w - 12.0).max(1.0);
            actions.push(Action::Volume((t.clamp(0.0, 1.0) * 100.0).round() as i32));
        }
    }
    if let_go {
        actions.push(Action::VolumeDone);
    }
    let mid = slider.center().y;
    let volume = if v.cfg.muted { 0.0 } else { v.cfg.volume as f32 / 100.0 };
    let knob_x = slider.left() + 6.0 + volume * (slider_w - 12.0);
    painter.rect_filled(Rect::from_min_max(pos2(slider.left() + 6.0, mid - 1.5), pos2(slider.right() - 6.0, mid + 1.5)), 1.5, white(0.30 * alpha));
    painter.rect_filled(Rect::from_min_max(pos2(slider.left() + 6.0, mid - 1.5), pos2(knob_x, mid + 1.5)), 1.5, white(0.95 * alpha));
    painter.circle_filled(pos2(knob_x, mid), 6.0, white(0.95 * alpha));
    x -= btn + gap;
    let speaker = if v.cfg.muted || v.cfg.volume == 0 { Icon::Mute } else { Icon::Volume };
    if icon_button(ui, "mute", x, y, btn, alpha, speaker, seen).clicked() {
        actions.push(Action::Cmd(Cmd::Mute));
    }

    // Status on the left: a dot and a short line of text.
    let dot_x = margin + 10.0;
    painter.circle_filled(pos2(dot_x, bar_h / 2.0), 4.5, colour(v.dot, alpha));
    let room = Rect::from_min_max(pos2(dot_x + 14.0, 0.0), pos2((dot_x + 14.0).max(x - gap), bar_h));
    painter.with_clip_rect(room).text(pos2(room.left(), bar_h / 2.0), Align2::LEFT_CENTER, &v.bar_text, FontId::proportional(13.0), white(0.95 * alpha));
    gear
}

// ---- the menu -----------------------------------------------------------------------------------

/// An entry with a tick.
fn tick(ui: &mut Ui, on: bool, label: &str) -> bool {
    let mut on = on;
    ui.checkbox(&mut on, label).clicked()
}

/// An entry with the key that does the same.
fn entry(ui: &mut Ui, label: &str, key: &str) -> bool {
    ui.add(egui::Button::new(label).shortcut_text(key)).clicked()
}

/// The menu. It is drawn inside the window, so in a window too low for all of it, it scrolls
/// (with the wheel, or by its bar).
fn menu(ui: &mut Ui, v: &View<'_>, actions: &mut Vec<Action>) {
    let room = (ui.ctx().content_rect().height() - 28.0).max(80.0);
    // (A menu is first given a height of its own, less than a tall window has.)
    ui.set_max_height(room);
    // Its bar beside the entries, not over the keys they name.
    ui.spacing_mut().scroll = egui::style::ScrollStyle::thin();
    egui::ScrollArea::vertical().max_height(room).show(ui, |ui| menu_entries(ui, v, actions));
}

fn menu_entries(ui: &mut Ui, v: &View<'_>, actions: &mut Vec<Action>) {
    let c = v.cfg;
    ui.menu_button("Frame rate", |ui| {
        for (div, label) in [(1, "60 fps"), (2, "30 fps  (recommended)"), (3, "20 fps"), (4, "15 fps")] {
            if ui.radio(c.stream.fps_div == div, label).clicked() {
                actions.push(Action::Cmd(Cmd::Fps(div)));
            }
        }
    });
    ui.menu_button("Picture quality", |ui| {
        if ui.radio(!c.stream.full_color, "Standard  (smoothest)").clicked() {
            actions.push(Action::Cmd(Cmd::FullColour(false)));
        }
        if ui.radio(c.stream.full_color, "Full colour  (twice the data)").clicked() {
            actions.push(Action::Cmd(Cmd::FullColour(true)));
        }
    });
    ui.menu_button("Scaling", |ui| {
        if ui.radio(v.filter == Filter::Sharp, "Sharp pixels").clicked() {
            actions.push(Action::Cmd(Cmd::Sharp));
        }
        if ui.radio(v.filter == Filter::Smooth, "Smooth").clicked() {
            actions.push(Action::Cmd(Cmd::Smooth));
        }
        let upscaled = if v.pro.upscaling { "Upscaled  (finer edges; for 3D games)" } else { "Upscaled  (Pro)" };
        if ui.radio(v.filter == Filter::Upscaled, upscaled).clicked() {
            actions.push(Action::Cmd(Cmd::Upscaled));
        }
        let pixel_art = if v.pro.upscaling { "Pixel art  (rounded pixels; for 2D games)" } else { "Pixel art  (Pro)" };
        if ui.radio(v.filter == Filter::PixelArt, pixel_art).clicked() {
            actions.push(Action::Cmd(Cmd::PixelArt));
        }
        ui.separator();
        if tick(ui, c.whole_number, "Whole-number sizes only") {
            actions.push(Action::Cmd(Cmd::WholeNumber));
        }
    });
    let frame_gen = if v.pro.frame_generation { "Frame generation  (60 pictures a second)" } else { "Frame generation  (Pro)" };
    if tick(ui, v.frame_gen, frame_gen) {
        actions.push(Action::Cmd(Cmd::FrameGen));
    }
    ui.menu_button("Smoothness", |ui| {
        let choices = [(0, "Automatic"), (1, "Game first  (stream may skip frames)"), (2, "Balanced"), (3, "Stream first  (game may slow slightly)")];
        for (priority, label) in choices {
            if ui.radio(c.stream.priority == priority, label).clicked() {
                actions.push(Action::Cmd(Cmd::Priority(priority)));
            }
        }
    });
    ui.menu_button("Sound delay", |ui| {
        let ms = c.audio_delay_ms;
        if ui.radio(ms <= 25, "Short  (may crackle)").clicked() {
            actions.push(Action::Cmd(Cmd::Delay(20)));
        }
        if ui.radio(ms > 25 && ms < 80, "Normal").clicked() {
            actions.push(Action::Cmd(Cmd::Delay(40)));
        }
        if ui.radio(ms >= 80, "Long  (most robust)").clicked() {
            actions.push(Action::Cmd(Cmd::Delay(100)));
        }
    });

    ui.separator();
    ui.menu_button("Window size", |ui| {
        for k in 1..=4 {
            if entry(ui, &format!("{k}×  ({} × {})", 480 * k, 272 * k), &k.to_string()) {
                actions.push(Action::Cmd(Cmd::Size(k)));
            }
        }
    });
    if tick(ui, v.fullscreen, "Fullscreen    F11") {
        actions.push(Action::Cmd(Cmd::Fullscreen));
    }
    if v.can_top {
        if tick(ui, c.always_on_top, "Always on top") {
            actions.push(Action::Cmd(Cmd::Topmost));
        }
    } else {
        // A Wayland compositor decides that itself; a program cannot ask for it.
        let mut off = false;
        ui.add_enabled(false, egui::Checkbox::new(&mut off, "Always on top  (not on Wayland)"));
    }
    if tick(ui, c.show_stats, "Show statistics") {
        actions.push(Action::Cmd(Cmd::Stats));
    }
    if tick(ui, c.muted, "Mute    M") {
        actions.push(Action::Cmd(Cmd::Mute));
    }

    ui.separator();
    if entry(ui, "Save screenshot", "F12") {
        actions.push(Action::Cmd(Cmd::ShotSave));
    }
    if entry(ui, "Copy screenshot", "Ctrl+C") {
        actions.push(Action::Cmd(Cmd::ShotCopy));
    }
    if ui.button("Open screenshot folder").clicked() {
        actions.push(Action::Cmd(Cmd::ShotFolder));
    }

    ui.separator();
    ui.menu_button("Advanced", |ui| {
        if tick(ui, c.stream.use_game_memory, "Let the plugin use game memory  (PSP-1000; may be unstable)") {
            actions.push(Action::Cmd(Cmd::GameMemory));
        }
    });
    if ui.button("Install plugin on PSP…").clicked() {
        actions.push(Action::Cmd(Cmd::Install));
    }
    if ui.button("About PSP-Projector").clicked() {
        actions.push(Action::Cmd(Cmd::About));
    }
}

// ---- over the picture ---------------------------------------------------------------------------

/// A line of the screen's text, broken where the window is too narrow for it, centred.
fn centred(ui: &Ui, text: &str, size: f32, ink: Color32, width: f32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::simple(text.to_owned(), FontId::proportional(size), ink, width);
    job.halign = egui::Align::Center;
    ui.painter().layout_job(job)
}

fn card(ui: &Ui, card: &Card, cw: f32, ch: f32, actions: &mut Vec<Action>) {
    let w = (cw - 32.0).min(620.0).max(1.0);
    let ink = white(0.72);
    let lines: Vec<_> = if card.body.is_empty() { Vec::new() } else { card.body.split('\n').map(|line| centred(ui, line, 15.0, ink, w)).collect() };
    let rows: usize = lines.iter().map(|g| g.rows.len().max(1)).sum();
    let title_h = if card.title.is_empty() { 0.0 } else { 40.0 };
    let body_h = if lines.is_empty() { 0.0 } else { rows as f32 * 22.0 + 6.0 };
    let action_h = if card.action.is_some() { 58.0 } else { 0.0 };
    let mut y = ((ch - (title_h + body_h + action_h)) / 2.0).max(52.0);

    let painter = ui.painter().with_clip_rect(Rect::from_min_max(pos2((cw - w) / 2.0, 0.0), pos2((cw + w) / 2.0, ch)));
    if !card.title.is_empty() {
        painter.text(pos2(cw / 2.0, y), Align2::CENTER_TOP, &card.title, FontId::proportional(24.0), white(0.96));
    }
    y += title_h;
    let mut line_y = y;
    for galley in lines {
        let rows = galley.rows.len().max(1) as f32;
        painter.galley(pos2(cw / 2.0, line_y), galley, ink);
        line_y += rows * 22.0;
    }
    y += body_h;

    if let Some(label) = card.action {
        let rect = Rect::from_min_size(pos2((cw - 190.0) / 2.0, y + 14.0), vec2(190.0, 38.0));
        let response = ui.interact(rect, Id::unique("action"), Sense::click());
        let fill = if response.is_pointer_button_down_on() {
            [0.16, 0.42, 0.86]
        } else if response.hovered() {
            [0.30, 0.58, 1.0]
        } else {
            [0.22, 0.50, 0.96]
        };
        ui.painter().rect_filled(rect, 6.0, colour(fill, 1.0));
        ui.painter().text(rect.center(), Align2::CENTER_CENTER, label, FontId::proportional(14.0), Color32::WHITE);
        if response.clicked() {
            actions.push(Action::Card);
        }
    }
}

fn stats(ui: &Ui, text: &str, cw: f32, ch: f32) {
    let ink = colour([0.85, 0.95, 0.88], 1.0);
    let lines: Vec<_> = text.split('\n').map(|line| ui.painter().layout_no_wrap(line.to_owned(), FontId::monospace(12.0), ink)).collect();
    // As wide as its longest line (this font's letters are wider than the Windows app's).
    let longest = lines.iter().map(|line| line.size().x).fold(0.0, f32::max);
    let (h, w) = (16.0 * lines.len() as f32 + 14.0, (cw - 16.0).min((longest + 20.0).max(640.0)));
    let rect = Rect::from_min_size(pos2(8.0, ch - h - 8.0), vec2(w, h));
    ui.painter().rect_filled(rect, 6.0, black(0.62));
    let painter = ui.painter().with_clip_rect(Rect::from_min_max(pos2(rect.left() + 10.0, rect.top()), pos2(rect.right() - 8.0, rect.bottom())));
    for (i, line) in lines.into_iter().enumerate() {
        painter.galley(pos2(rect.left() + 10.0, rect.top() + 7.0 + 16.0 * i as f32), line, ink);
    }
}

fn toast(ui: &Ui, text: &str, cw: f32, ch: f32) {
    let galley = ui.painter().layout_no_wrap(text.to_owned(), FontId::proportional(14.0), white(0.96));
    let (w, h) = ((cw - 24.0).min(galley.size().x + 36.0), 34.0);
    let rect = Rect::from_min_size(pos2((cw - w) / 2.0, ch - h - 22.0), vec2(w, h));
    ui.painter().rect_filled(rect, h / 2.0, colour([0.08, 0.08, 0.09], 0.88));
    let at = pos2(rect.center().x - galley.size().x / 2.0, rect.center().y - galley.size().y / 2.0);
    ui.painter().with_clip_rect(rect).galley(at, galley, white(0.96));
}

fn dialog(ui: &Ui, d: &Dialog, actions: &mut Vec<Action>) {
    let mut answer = None;
    // (Each message is its own, so that it is given the size of its own text.)
    let shown = egui::Modal::new(Id::unique(("message", &d.text))).show(ui.ctx(), |ui| {
        ui.set_max_width(460.0);
        ui.visuals_mut().override_text_color = Some(white(0.92));
        ui.heading(&d.title);
        ui.add_space(8.0);
        ui.label(&d.text);
        ui.add_space(14.0);
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            if d.question && ui.button("   Cancel   ").clicked() {
                answer = Some(false);
            }
            if ui.button("      OK      ").clicked() || ui.input(|i| i.key_pressed(egui::Key::Enter)) {
                answer = Some(true);
            }
        });
    });
    // Esc, or a click beside the message.
    if answer.is_none() && shown.should_close() {
        answer = Some(false);
    }
    if let Some(ok) = answer {
        actions.push(Action::Answer(ok));
    }
}

/// Draws everything over the picture and collects what was done with it.
pub fn draw(ui: &mut Ui, v: &View<'_>, actions: &mut Vec<Action>) -> Seen {
    let mut seen = Seen::default();
    let screen = ui.ctx().content_rect();
    let (cw, ch) = (screen.width(), screen.height());
    if v.hide_cursor {
        ui.ctx().set_cursor_icon(egui::CursorIcon::None);
    }

    // The picture itself: a double click for full screen, the other button for the menu. First,
    // so that everything else is on top of it.
    let picture = ui.interact(screen, Id::unique("picture"), Sense::click());
    if picture.double_clicked() {
        actions.push(Action::DoubleClick);
    }

    if let Some(c) = &v.card {
        card(ui, c, cw, ch, actions);
    }
    if let Some(text) = &v.stats {
        stats(ui, text, cw, ch);
    }
    if let Some(text) = v.toast {
        toast(ui, text, cw, ch);
    }
    if v.overlay > 0.01 {
        let gear = bar(ui, v, cw, actions, &mut seen);
        let menu_at = egui::Popup::menu(&gear);
        seen.menu_open |= menu_at.is_open();
        menu_at.show(|ui| menu(ui, v, actions));
    }
    let context = egui::Popup::context_menu(&picture);
    seen.menu_open |= context.is_open();
    context.show(|ui| menu(ui, v, actions));

    if let Some(d) = v.dialog {
        dialog(ui, d, actions);
    }
    seen
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One pass of the interface at 960 x 544 points, with what the pointer does.
    fn pass(ctx: &egui::Context, v: &View<'_>, events: Vec<egui::Event>) -> (Vec<Action>, Seen) {
        let (actions, seen, _) = pass_and_texts(ctx, v, events);
        (actions, seen)
    }

    /// The same, and every text it drew with the middle of where it is.
    fn pass_and_texts(ctx: &egui::Context, v: &View<'_>, events: Vec<egui::Event>) -> (Vec<Action>, Seen, Vec<(String, Pos2)>) {
        pass_in(ctx, v, events, vec2(960.0, 544.0))
    }

    /// The same in a window of another size. Texts cut away by what they are in do not count.
    fn pass_in(ctx: &egui::Context, v: &View<'_>, events: Vec<egui::Event>, size: egui::Vec2) -> (Vec<Action>, Seen, Vec<(String, Pos2)>) {
        fn collect(shape: &egui::Shape, clip: Rect, into: &mut Vec<(String, Pos2)>) {
            match shape {
                egui::Shape::Vec(shapes) => shapes.iter().for_each(|s| collect(s, clip, into)),
                egui::Shape::Text(text) if clip.contains(text.visual_bounding_rect().center()) => into.push((text.galley.text().to_owned(), text.visual_bounding_rect().center())),
                _ => {}
            }
        }
        let input = egui::RawInput { screen_rect: Some(Rect::from_min_size(Pos2::ZERO, size)), events, ..Default::default() };
        let mut actions = Vec::new();
        let mut seen = Seen::default();
        let mut out = ctx.run_ui(input, |ui| seen = draw(ui, v, &mut actions));
        // (No graphics here to hand the fonts' texture to.)
        out.textures_delta.clear();
        let mut texts = Vec::new();
        out.shapes.iter().for_each(|clipped| collect(&clipped.shape, clipped.clip_rect, &mut texts));
        ctx.tessellate(out.shapes, out.pixels_per_point);
        (actions, seen, texts)
    }

    fn place(texts: &[(String, Pos2)], text: &str) -> Option<Pos2> {
        texts.iter().find(|(t, _)| t == text).map(|(_, at)| *at)
    }

    fn click(at: Pos2) -> Vec<egui::Event> {
        let button = |pressed| egui::Event::PointerButton { pos: at, button: egui::PointerButton::Primary, pressed, modifiers: egui::Modifiers::default() };
        vec![egui::Event::PointerMoved(at), button(true), button(false)]
    }

    fn view(cfg: &Settings) -> View<'_> {
        View {
            cfg,
            pro: Pro::default(),
            filter: Filter::Sharp,
            frame_gen: false,
            fullscreen: false,
            can_top: true,
            overlay: 1.0,
            dot: [0.6, 0.6, 0.62],
            bar_text: "No PSP".into(),
            card: None,
            stats: None,
            toast: None,
            dialog: None,
            hide_cursor: false,
        }
    }

    #[test]
    fn the_bars_buttons_do_what_they_show() {
        let cfg = Settings::default();
        let ctx = egui::Context::default();
        let v = view(&cfg);
        // From the right: menu, full screen, screenshot; then the slider and the speaker.
        let y = 24.0;
        pass(&ctx, &v, Vec::new());
        assert_eq!(pass(&ctx, &v, click(pos2(960.0 - 8.0 - 34.0 - 4.0 - 17.0, y))).0, [Action::Cmd(Cmd::Fullscreen)]);
        assert_eq!(pass(&ctx, &v, click(pos2(960.0 - 8.0 - 34.0 - 4.0 - 34.0 - 4.0 - 17.0, y))).0, [Action::Cmd(Cmd::ShotSave)]);
        let slider_left = 960.0 - 8.0 - 34.0 * 3.0 - 4.0 * 2.0 - 84.0 - 12.0;
        let (actions, _) = pass(&ctx, &v, click(pos2(slider_left + 6.0 + 36.0, y)));
        assert!(actions.contains(&Action::Volume(50)) && actions.contains(&Action::VolumeDone), "{actions:?}");
        assert_eq!(pass(&ctx, &v, click(pos2(slider_left - 4.0 - 17.0, y))).0, [Action::Cmd(Cmd::Mute)]);
        // Hidden, the bar takes no clicks.
        let hidden = View { overlay: 0.0, ..view(&cfg) };
        assert_eq!(pass(&ctx, &hidden, click(pos2(960.0 - 8.0 - 34.0 - 4.0 - 17.0, y))).0, []);
    }

    #[test]
    fn the_menu_opens_from_its_button_and_from_the_other_mouse_button() {
        let cfg = Settings::default();
        let ctx = egui::Context::default();
        let v = view(&cfg);
        pass(&ctx, &v, Vec::new());
        assert!(!pass(&ctx, &v, Vec::new()).1.menu_open);
        pass(&ctx, &v, click(pos2(960.0 - 8.0 - 17.0, 24.0)));
        assert!(pass(&ctx, &v, Vec::new()).1.menu_open, "the menu button opens it");

        let ctx = egui::Context::default();
        pass(&ctx, &v, Vec::new());
        let at = pos2(300.0, 300.0);
        let button = |pressed| egui::Event::PointerButton { pos: at, button: egui::PointerButton::Secondary, pressed, modifiers: egui::Modifiers::default() };
        pass(&ctx, &v, vec![egui::Event::PointerMoved(at), button(true), button(false)]);
        assert!(pass(&ctx, &v, Vec::new()).1.menu_open, "the other mouse button opens it");
    }

    #[test]
    fn the_menu_lists_everything_and_an_entry_does_its_command() {
        let cfg = Settings::default();
        let ctx = egui::Context::default();
        let v = view(&cfg);
        pass(&ctx, &v, Vec::new());
        pass(&ctx, &v, click(pos2(960.0 - 8.0 - 17.0, 24.0)));
        pass(&ctx, &v, Vec::new());
        let (_, seen, texts) = pass_and_texts(&ctx, &v, Vec::new());
        assert!(seen.menu_open);
        let wanted = [
            "Frame rate",
            "Picture quality",
            "Scaling",
            "Frame generation  (Pro)",
            "Smoothness",
            "Sound delay",
            "Window size",
            "Fullscreen    F11",
            "Always on top",
            "Show statistics",
            "Mute    M",
            "Save screenshot",
            "Copy screenshot",
            "Open screenshot folder",
            "Advanced",
            "Install plugin on PSP…",
            "About PSP-Projector",
        ];
        for entry in wanted {
            let at = place(&texts, entry).unwrap_or_else(|| panic!("{entry:?} is not in the menu: {texts:?}"));
            assert!(Rect::from_min_size(Pos2::ZERO, vec2(960.0, 544.0)).contains(at), "{entry:?} is outside the window, at {at:?}");
        }
        // A click on an entry does it and closes the menu.
        let (actions, _) = pass(&ctx, &v, click(place(&texts, "Show statistics").unwrap()));
        assert_eq!(actions, [Action::Cmd(Cmd::Stats)]);
        pass(&ctx, &v, Vec::new());
        assert!(!pass(&ctx, &v, Vec::new()).1.menu_open);

        // A sub-menu opens under the pointer; with Pro its entries say what they are for.
        let with_pro = View { pro: Pro { upscaling: true, frame_generation: true, found: true, expired: false }, ..view(&cfg) };
        pass(&ctx, &with_pro, click(pos2(960.0 - 8.0 - 17.0, 24.0)));
        let (_, _, texts) = pass_and_texts(&ctx, &with_pro, Vec::new());
        assert!(place(&texts, "Frame generation  (60 pictures a second)").is_some());
        let scaling = place(&texts, "Scaling").unwrap();
        pass(&ctx, &with_pro, click(scaling));
        pass(&ctx, &with_pro, vec![egui::Event::PointerMoved(scaling)]);
        let (_, _, texts) = pass_and_texts(&ctx, &with_pro, vec![egui::Event::PointerMoved(scaling)]);
        let upscaled = place(&texts, "Upscaled  (finer edges; for 3D games)").unwrap_or_else(|| panic!("no sub-menu: {texts:?}"));
        assert!(place(&texts, "Pixel art  (rounded pixels; for 2D games)").is_some() && place(&texts, "Whole-number sizes only").is_some());
        assert_eq!(pass(&ctx, &with_pro, click(upscaled)).0, [Action::Cmd(Cmd::Upscaled)]);
    }

    /// In the smallest window (1x is 480 x 272) the menu is taller than the window: its last
    /// entries are reached by scrolling.
    #[test]
    fn in_a_low_window_the_menu_scrolls_to_its_last_entry() {
        let cfg = Settings::default();
        let ctx = egui::Context::default();
        let v = view(&cfg);
        let size = vec2(480.0, 272.0);
        let window = Rect::from_min_size(Pos2::ZERO, size);
        pass_in(&ctx, &v, Vec::new(), size);
        pass_in(&ctx, &v, click(pos2(480.0 - 8.0 - 17.0, 24.0)), size);
        pass_in(&ctx, &v, Vec::new(), size);
        let (_, seen, texts) = pass_in(&ctx, &v, Vec::new(), size);
        assert!(seen.menu_open);
        let first = place(&texts, "Frame rate").expect("the menu's first entry");
        assert!(window.contains(first));
        assert!(place(&texts, "About PSP-Projector").is_none(), "the window is too low for the whole menu: {texts:?}");
        // The wheel over the menu, as far as it goes.
        let wheel = egui::Event::MouseWheel {
            unit: egui::MouseWheelUnit::Point,
            delta: vec2(0.0, -2000.0),
            phase: egui::TouchPhase::Move,
            source: egui::MouseWheelSource::Unknown,
            modifiers: egui::Modifiers::default(),
        };
        pass_in(&ctx, &v, vec![egui::Event::PointerMoved(first), wheel], size);
        // (The scrolling is eased over a few passes.)
        let mut texts = Vec::new();
        for _ in 0..60 {
            texts = pass_in(&ctx, &v, Vec::new(), size).2;
        }
        let about = place(&texts, "About PSP-Projector").unwrap_or_else(|| panic!("not reached by scrolling: {texts:?}"));
        assert!(window.contains(about), "{about:?}");
        assert_eq!(pass_in(&ctx, &v, click(about), size).0, [Action::Cmd(Cmd::About)]);
    }

    #[test]
    fn the_screen_instead_of_the_picture_has_its_button_and_a_message_its_answer() {
        let cfg = Settings::default();
        let ctx = egui::Context::default();
        let with_card = View { card: Some(Card { title: "PSP is in USB mode".into(), body: "The PSP-Projector plugin is not on this PSP yet.".into(), action: Some("Install plugin") }), ..view(&cfg) };
        pass(&ctx, &with_card, Vec::new());
        // Title 40, one line of 22 + 6, the button 14 below: centred in 544.
        let top = (544.0 - (40.0 + 28.0 + 58.0)) / 2.0;
        assert_eq!(pass(&ctx, &with_card, click(pos2(480.0, top + 68.0 + 14.0 + 19.0))).0, [Action::Card]);

        let ctx = egui::Context::default();
        let d = Dialog { title: "PSP-Projector".into(), text: "Install the PSP-Projector plugin on the PSP memory stick?".into(), question: true };
        let asking = View { dialog: Some(&d), ..view(&cfg) };
        pass(&ctx, &asking, Vec::new());
        let enter = egui::Event::Key { key: egui::Key::Enter, physical_key: None, pressed: true, repeat: false, modifiers: egui::Modifiers::default() };
        assert_eq!(pass(&ctx, &asking, vec![enter]).0, [Action::Answer(true)]);
        let escape = egui::Event::Key { key: egui::Key::Escape, physical_key: None, pressed: true, repeat: false, modifiers: egui::Modifiers::default() };
        assert_eq!(pass(&ctx, &asking, vec![escape]).0, [Action::Answer(false)]);
    }

    /// The characters of the window's texts that are not plain letters are in the fonts that
    /// come with egui (no font of the system is used). They have no arrow, which is why the
    /// texts here say "Settings > USB Connection" where the Windows app has one.
    #[test]
    fn every_character_of_the_texts_can_be_drawn() {
        let ctx = egui::Context::default();
        ctx.run_ui(egui::RawInput::default(), |_| {}).drop_without_applying_deltas();
        for (font, text) in [(FontId::proportional(15.0), "a A 1 × · … – “ ” © % + > ( ) : ; , . ' ’"), (FontId::monospace(12.0), "a 1 × % + ( ) : ,")] {
            for c in text.chars().filter(|c| !c.is_whitespace()) {
                assert!(ctx.fonts_mut(|f| f.has_glyph(&font, c)), "{c:?} in {font:?}");
            }
        }
        assert!(!ctx.fonts_mut(|f| f.has_glyph(&FontId::proportional(15.0), '→')));
    }

    /// No source text asks for a character the fonts lack.
    #[test]
    fn no_text_has_an_arrow() {
        for source in [include_str!("app.rs"), include_str!("access.rs"), include_str!("installer.rs")] {
            assert!(!source.lines().filter(|l| !l.trim_start().starts_with("//")).any(|l| l.contains('\u{2192}')));
        }
    }
}
