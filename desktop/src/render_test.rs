//! "PSP-Projector --render-test FOLDER": draws made-up game pictures through the picture's
//! shaders (gfx.rs) without a window, and writes what came out as PNG files with a report of
//! measurements next to them. With "--software" it uses a renderer that works on the processor
//! instead of the graphics card, where the system has one.
//!
//! The pictures, their names and the report's lines are those of the Windows app's
//! "--render-test" (pc/src/render_test.cpp), so the two folders can be laid side by side; with
//! "--against FOLDER" this program does that itself and writes how far each of its pictures is
//! from the one of the same name there.
//!
//! The pictures between two frames are compared with the true in-between picture, which a
//! made-up scene can simply be asked for.

use std::fmt::Write as _;
use std::path::Path;
use std::time::Instant;

use crate::core::{self, Look};
use crate::gfx::{self, Filter, Gfx, Offscreen, Picture};

const W: usize = 480;
const H: usize = 272;

fn hash2(x: i32, y: i32, seed: u32) -> u32 {
    let mut h = (x as u32).wrapping_mul(374761393).wrapping_add((y as u32).wrapping_mul(668265263)).wrapping_add(seed.wrapping_mul(2246822519));
    h = (h ^ (h >> 13)).wrapping_mul(1274126177);
    h ^ (h >> 16)
}

fn rgb(r: i32, g: i32, b: i32) -> u32 {
    0xFF00_0000 | (r.clamp(0, 255) as u32) << 16 | (g.clamp(0, 255) as u32) << 8 | b.clamp(0, 255) as u32
}

/// The scrolling world: 32-pixel tiles, each with its own colour and drawing.
fn world(x: i32, y: i32) -> u32 {
    let (tx, ty) = ((f64::from(x) / 32.0).floor() as i32, (f64::from(y) / 32.0).floor() as i32);
    let (u, v) = (x - tx * 32, y - ty * 32);
    let h = hash2(tx, ty, 7);
    let (mut r, mut g, mut b) = (60 + (h & 127) as i32, 70 + ((h >> 7) & 127) as i32, 60 + ((h >> 14) & 127) as i32);
    let kind = (h >> 21) & 7;

    if u == 0 || v == 0 {
        return rgb(r / 3, g / 3, b / 3); // the tile's edge
    }
    match kind {
        // stripes
        0 => {
            if ((u + v) & 7) < 2 {
                r += 50;
                g += 50;
                b += 50;
            }
        }
        // dots
        1 => {
            if (u & 7) == 4 && (v & 7) == 4 {
                r -= 60;
                g -= 60;
                b -= 60;
            }
        }
        // a square
        2 => {
            if u > 8 && u < 24 && v > 8 && v < 24 {
                r += 40;
                b -= 30;
            }
        }
        // a disc
        3 => {
            let (dx, dy) = (u - 16, v - 16);
            if dx * dx + dy * dy < 81 {
                g += 60;
                r -= 20;
            }
        }
        // a cross
        4 => {
            if u == v || u == 32 - v {
                r += 70;
                g += 70;
            }
        }
        // a shade
        5 => {
            r += (u * 2) - 32;
            g += (v * 2) - 32;
        }
        // dither
        _ => {
            if hash2(x, y, 3) & 1 != 0 {
                r += 12;
                g += 12;
                b += 12;
            }
        }
    }
    rgb(r, g, b)
}

/// The status display: it never moves.
fn hud(x: i32, y: i32) -> Option<u32> {
    // a life bar
    if (12..132).contains(&x) && (10..22).contains(&y) {
        let edge = x == 12 || x == 131 || y == 10 || y == 21;
        return Some(if edge {
            rgb(255, 255, 255)
        } else if x < 96 {
            rgb(220, 40, 40)
        } else {
            rgb(40, 16, 16)
        });
    }
    // letters: 5 x 7 blocks of dots, white on the picture
    if (248..255).contains(&y) && (300..468).contains(&x) {
        let (cell, u, v) = ((x - 300) / 6, (x - 300) % 6, y - 248);
        if u < 5 && (hash2(cell * 8 + u, v, 99) & 3) != 0 {
            return Some(rgb(255, 255, 255));
        }
    }
    None
}

/// Frame `time` of a scene (in sixtieths of a second). The world scrolls by (vx, vy) pixels a
/// sixtieth; a ball crosses it another way; a square turns.
fn scene(time: f64, vx: f64, vy: f64) -> Vec<u32> {
    let mut out = vec![0u32; W * H];
    let (ox, oy) = (time * vx, time * vy);
    let (bx, by) = (120.0 + time * (vx * 0.2 + 1.5), 150.0 + 40.0 * (time * 0.05).sin());
    let angle = time * 0.02;

    for y in 0..H as i32 {
        for x in 0..W as i32 {
            let at = y as usize * W + x as usize;
            if let Some(c) = hud(x, y) {
                out[at] = c;
                continue;
            }
            // The world, at whole pixels when it moves by whole pixels and smoothed between
            // them otherwise (as a 3D game's picture is).
            let (wx, wy) = (f64::from(x) + ox, f64::from(y) + oy);
            let (ix, iy) = (wx.floor() as i32, wy.floor() as i32);
            let (fx, fy) = (wx - f64::from(ix), wy - f64::from(iy));
            let mut c = if fx < 1e-6 && fy < 1e-6 {
                world(ix, iy)
            } else {
                let mut acc = [0.0f64; 3];
                for k in 0..4 {
                    let p = world(ix + (k & 1), iy + (k >> 1));
                    let w = (if k & 1 != 0 { fx } else { 1.0 - fx }) * (if k >> 1 != 0 { fy } else { 1.0 - fy });
                    acc[0] += w * f64::from((p >> 16) & 255);
                    acc[1] += w * f64::from((p >> 8) & 255);
                    acc[2] += w * f64::from(p & 255);
                }
                rgb((acc[0] + 0.5) as i32, (acc[1] + 0.5) as i32, (acc[2] + 0.5) as i32)
            };
            // The ball: an outline, stripes, a soft edge.
            let (dx, dy) = (f64::from(x) - bx, f64::from(y) - by);
            let dist = (dx * dx + dy * dy).sqrt();
            if dist < 23.0 {
                let ball = if dist > 20.0 {
                    rgb(20, 20, 30)
                } else if ((dx + dy + 64.0) / 6.0).floor() as i32 & 1 != 0 {
                    rgb(250, 210, 60)
                } else {
                    rgb(230, 120, 30)
                };
                let cover = (23.0 - dist).min(1.0);
                let mix = |shift: u32| (f64::from((ball >> shift) & 255) * cover + f64::from((c >> shift) & 255) * (1.0 - cover)) as i32;
                c = rgb(mix(16), mix(8), mix(0));
            }
            // The turning square.
            let (px, py) = (f64::from(x - 380), f64::from(y - 90));
            let sx = px * angle.cos() + py * angle.sin();
            let sy = -px * angle.sin() + py * angle.cos();
            if sx.abs() < 26.0 && sy.abs() < 26.0 {
                c = if sx.abs() > 22.0 || sy.abs() > 22.0 {
                    rgb(255, 255, 255)
                } else if ((sx / 8.0).floor() as i32 + (sy / 8.0).floor() as i32) & 1 != 0 {
                    rgb(40, 90, 200)
                } else {
                    rgb(20, 40, 110)
                };
            }
            out[at] = c;
        }
    }
    out
}

fn psnr(a: &[u32], b: &[u32]) -> f64 {
    let mut sum = 0.0;
    for (pa, pb) in a.iter().zip(b) {
        for s in [0, 8, 16] {
            let d = f64::from((pa >> s) & 255) - f64::from((pb >> s) & 255);
            sum += d * d;
        }
    }
    let mse = sum / (3.0 * a.len() as f64);
    if mse <= 1e-9 {
        99.0
    } else {
        10.0 * (255.0 * 255.0 / mse).log10()
    }
}

/// A part of a picture.
fn crop(px: &[u32], w: usize, x0: usize, y0: usize, cw: usize, ch: usize) -> Vec<u32> {
    let mut out = Vec::with_capacity(cw * ch);
    for y in 0..ch {
        out.extend_from_slice(&px[(y0 + y) * w + x0..(y0 + y) * w + x0 + cw]);
    }
    out
}

/// The largest difference of a pixel's three colours.
fn apart(a: u32, b: u32) -> i32 {
    [0, 8, 16].into_iter().map(|s| (((a >> s) & 255) as i32 - ((b >> s) & 255) as i32).abs()).max().unwrap_or(0)
}

/// How unlike two pictures are, shown: black is equal.
fn difference(a: &[u32], b: &[u32]) -> Vec<u32> {
    a.iter()
        .zip(b)
        .map(|(pa, pb)| {
            let d = (apart(*pa, *pb) * 3).min(255);
            rgb(d, d, d)
        })
        .collect()
}

struct Out<'a> {
    dir: &'a Path,
    report: String,
}

impl Out<'_> {
    fn line(&mut self, text: std::fmt::Arguments<'_>) {
        let _ = writeln!(self.report, "{text}");
        // As far as it has come, should the graphics end the program.
        let _ = std::fs::write(self.dir.join("report.txt"), &self.report);
    }

    fn png(&self, name: &str, px: &[u32], w: usize, h: usize) {
        let _ = std::fs::write(self.dir.join(name), core::png_encode(px, w, h));
    }
}

macro_rules! line {
    ($out:expr, $($arg:tt)*) => { $out.line(format_args!($($arg)*)) };
}

/// One picture drawn: the target filled with `clear`, then the picture.
fn draw(gfx: &mut Gfx, to: &Offscreen, clear: [f32; 3], p: &Picture) {
    let mut encoder = gfx.device().create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
    gfx.begin(&mut encoder, to.target(), clear);
    gfx.draw(&mut encoder, to.target(), p);
    gfx.flush();
    gfx.queue().submit([encoder.finish()]);
}

/// A PNG file's pixels (0xFFRRGGBB) and size.
fn read_png(path: &Path) -> Option<(Vec<u32>, usize, usize)> {
    let file = std::io::BufReader::new(std::fs::File::open(path).ok()?);
    let mut reader = png::Decoder::new(file).read_info().ok()?;
    let mut buf = vec![0; reader.output_buffer_size()?];
    let info = reader.next_frame(&mut buf).ok()?;
    if info.bit_depth != png::BitDepth::Eight {
        return None;
    }
    let step = match info.color_type {
        png::ColorType::Rgb => 3,
        png::ColorType::Rgba => 4,
        _ => return None,
    };
    let px = buf[..info.buffer_size()].chunks_exact(step).map(|p| rgb(p[0].into(), p[1].into(), p[2].into())).collect();
    Some((px, info.width as usize, info.height as usize))
}

/// How far each picture in `dir` is from the one of the same name in `other`.
fn compare(out: &mut Out<'_>, other: &Path) {
    let mut names: Vec<String> = std::fs::read_dir(out.dir)
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| n.ends_with(".png") && !n.ends_with("-error.png"))
        .collect();
    names.sort();
    line!(out, "against {}", other.display());
    for name in names {
        let (Some((mine, w, h)), Some((theirs, ow, oh))) = (read_png(&out.dir.join(&name)), read_png(&other.join(&name))) else {
            line!(out, "against {name:<32} not there to compare");
            continue;
        };
        if (w, h) != (ow, oh) {
            line!(out, "against {name:<32} another size: {w} x {h} here, {ow} x {oh} there");
            continue;
        }
        let n = mine.len() as f64;
        let (mut same, mut one, mut worst, mut sum) = (0usize, 0usize, 0, 0i64);
        for (a, b) in mine.iter().zip(&theirs) {
            let d = apart(*a, *b);
            same += (d == 0) as usize;
            one += (d == 1) as usize;
            worst = worst.max(d);
            sum += i64::from(d);
        }
        line!(
            out,
            "against {name:<32} the same {:6.2} %, one step apart {:5.2} %, further {:5.2} %; largest difference {worst} of 255, mean {:.4}, {:.1} dB",
            100.0 * same as f64 / n,
            100.0 * one as f64 / n,
            100.0 * (mine.len() - same - one) as f64 / n,
            sum as f64 / n,
            psnr(&mine, &theirs)
        );
    }
}

/// 0: done; 1: no graphics; 2: the folder cannot be written.
pub fn run(dir: &Path, against: Option<&Path>, software: bool) -> i32 {
    if std::fs::create_dir_all(dir).is_err() || std::fs::write(dir.join("report.txt"), "").is_err() {
        return 2;
    }
    let mut out = Out { dir, report: String::new() };
    let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
    let gpu = match gfx::open(&instance, None, software) {
        Ok(gpu) => gpu,
        Err(why) => {
            line!(out, "no picture: {why}");
            return 1;
        }
    };
    line!(out, "renderer: {}", gfx::describe(&gpu.adapter));
    let mut gfx = Gfx::new(&gpu.adapter, gpu.device, gpu.queue);
    let black = [0.0f32; 3];
    let ms = |since: Instant| since.elapsed().as_secs_f64() * 1000.0;

    // ---- enlarging ----
    let f0 = scene(0.0, 0.5, 0.25);
    out.png("source.png", &f0, W, H);
    let filters = [(Filter::Sharp, "scale-sharp", "sharp"), (Filter::Smooth, "scale-smooth", "smooth"), (Filter::Upscaled, "scale-upscaled", "upscaled"), (Filter::PixelArt, "scale-pixelart", "pixel art")];
    for k in [4usize, 3] {
        let (ow, oh) = (W * k, H * k);
        let Some(to) = Offscreen::new(&gfx, ow as u32, oh as u32) else {
            line!(out, "no target of {ow} x {oh}");
            continue;
        };
        gfx.push_frame(&f0, W, H, false);
        for (filter, name, label) in filters {
            let p = Picture { w: ow as f32, h: oh as f32, filter, ..Picture::default() };
            let t0 = Instant::now();
            let rounds = 20;
            for _ in 0..rounds {
                draw(&mut gfx, &to, black, &p);
            }
            let got = to.read(&gfx);
            let each = ms(t0) / f64::from(rounds);
            line!(out, "enlarge x{k} {label:<10} {}  {each:.2} ms a picture", if got.is_some() { "ok" } else { "FAILED" });
            let Some(got) = got else { continue };
            if k == 4 {
                // The ball and the letters, at full size.
                out.png(&format!("{name}-ball.png"), &crop(&got, ow, 90 * k, 110 * k, 160 * k, 90 * k), 160 * k, 90 * k);
                out.png(&format!("{name}-text.png"), &crop(&got, ow, 300 * k, 182 * k, 160 * k, 90 * k), 160 * k, 90 * k);
            }
            if k == 3 && filter == Filter::Upscaled {
                out.png("scale-upscaled-whole-x3.png", &got, ow, oh);
            }
        }
    }
    // A size that is no whole multiple, with the picture not at the corner and dimmed: what
    // the window does.
    if let Some(to) = Offscreen::new(&gfx, 1300, 800) {
        let grey = [0.035f32, 0.035, 0.043];
        for (filter, _, label) in filters {
            let p = Picture { x: 32.0, y: 50.0, w: 1235.0, h: 700.0, filter, opacity: if filter == Filter::Smooth { 0.18 } else { 1.0 }, behind: grey, ..Picture::default() };
            draw(&mut gfx, &to, grey, &p);
            if let Some(got) = to.read(&gfx) {
                let (corner, inside) = (got[0], got[400 * 1300 + 650]);
                line!(out, "window  {label:<10} corner {:06x}, middle {:06x}", corner & 0xFF_FFFF, inside & 0xFF_FFFF);
                if filter == Filter::PixelArt {
                    out.png("window-pixelart.png", &got, 1300, 800);
                }
            }
        }
    }

    // ---- pictures in between ----
    let Some(to) = Offscreen::new(&gfx, W as u32, H as u32) else {
        line!(out, "no target of {W} x {H}");
        return 1;
    };
    gfx.set_motion(true);
    let between = Picture { w: W as f32, h: H as f32, filter: Filter::Smooth, ..Picture::default() };
    let moves = [
        (0.0, 0.0, "world still, ball and square move", "between-still"),
        (2.0, 0.0, "scroll 4 px a frame", "between-scroll4"),
        (4.0, 1.0, "scroll 8 px a frame, slanted", "between-scroll8"),
        (8.0, 0.0, "scroll 16 px a frame", "between-scroll16"),
        (1.3, 0.4, "slow drift between pixels", "between-drift"),
        (14.0, 3.0, "scroll 28 px a frame", "between-scroll28"),
    ];
    for (vx, vy, label, name) in moves {
        // A 30 fps stream: frames at times 2, 4, .. 12; the truth for the picture between the
        // last two is the scene at 11.
        for time in [2, 4, 6, 8] {
            gfx.push_frame(&scene(f64::from(time), vx, vy), W, H, time != 2);
        }
        let (f0, f1, f2) = (scene(10.0, vx, vy), scene(11.0, vx, vy), scene(12.0, vx, vy));
        gfx.push_frame(&f0, W, H, true);
        let t0 = Instant::now();
        gfx.push_frame(&f2, W, H, true);
        draw(&mut gfx, &to, black, &Picture { t: 0.5, ..between });
        let got = to.read(&gfx).filter(|_| gfx.can_interpolate());
        let took = ms(t0);

        let part = |a: u32, b: u32, s: u32| (((a >> s) & 255) + ((b >> s) & 255) + 1) as i32 / 2;
        let mixed: Vec<u32> = f0.iter().zip(&f2).map(|(a, b)| rgb(part(*a, *b, 16), part(*a, *b, 8), part(*a, *b, 0))).collect();
        let made = got.as_ref().map_or(0.0, |got| psnr(got, &f1));
        line!(
            out,
            "between {label:<36} {}  made {made:.1} dB, a plain mix {:.1} dB, the frame repeated {:.1} dB  ({took:.1} ms)",
            if got.is_some() { "ok" } else { "FAILED" },
            psnr(&mixed, &f1),
            psnr(&f0, &f1)
        );
        if let Some(got) = &got {
            out.png(&format!("{name}.png"), got, W, H);
            out.png(&format!("{name}-error.png"), &difference(got, &f1), W, H);
        }
        if vx == 4.0 {
            out.png("between-scroll8-truth.png", &f1, W, H);
        }
    }
    // A 20 fps game: two pictures in between, a third and two thirds of the way.
    {
        for time in [18, 21, 24, 27] {
            gfx.push_frame(&scene(f64::from(time), 2.0, 0.0), W, H, time != 18);
        }
        let (f0, f2) = (scene(30.0, 2.0, 0.0), scene(33.0, 2.0, 0.0));
        gfx.push_frame(&f0, W, H, true);
        gfx.push_frame(&f2, W, H, true);
        for i in 1..=2 {
            let truth = scene(f64::from(30 + i), 2.0, 0.0);
            draw(&mut gfx, &to, black, &Picture { t: i as f32 / 3.0, ..between });
            if let Some(got) = to.read(&gfx) {
                line!(out, "between 20 fps, picture {i} of 2: made {:.1} dB, the nearer frame {:.1} dB", psnr(&got, &truth), psnr(if i == 1 { &f0 } else { &f2 }, &truth));
            }
        }
    }
    // A cut to another scene: nothing is made in between.
    {
        let f0 = scene(0.0, 0.0, 0.0);
        let other: Vec<u32> = (0..W * H).map(|i| rgb((hash2((i % W) as i32 / 16, (i / W) as i32 / 16, 5) & 255) as i32, 30, 120)).collect();
        let f1 = scene(2.0, 2.0, 0.0);
        let (a, b, c) = (Look::of(&f0, W, H), Look::of(&other, W, H), Look::of(&f1, W, H));
        line!(
            out,
            "cut     another scene: {} ({}); the same scene moved on: {} ({}); the same frame: {} ({})",
            if a.followed_by(&b) { "follows (WRONG)" } else { "a cut" },
            a.apart(&b),
            if a.followed_by(&c) { "follows" } else { "a cut (WRONG)" },
            a.apart(&c),
            if a.followed_by(&a) { "follows" } else { "a cut (WRONG)" },
            a.apart(&a)
        );
        gfx.push_frame(&f0, W, H, false);
        gfx.push_frame(&other, W, H, a.followed_by(&b));
        line!(out, "cut     pictures in between after a cut: {}", if gfx.can_interpolate() { "made (WRONG)" } else { "none" });
    }
    // Speed of the whole of it at a real size.
    if let Some(to) = Offscreen::new(&gfx, 1920, 1088) {
        let (f0, f2) = (scene(50.0, 3.0, 1.0), scene(52.0, 3.0, 1.0));
        gfx.push_frame(&f0, W, H, false);
        let rounds = 30;
        let t0 = Instant::now();
        for i in 0..rounds {
            gfx.push_frame(if i & 1 != 0 { &f0 } else { &f2 }, W, H, true);
            for t in [0.5, 1.0] {
                draw(&mut gfx, &to, black, &Picture { w: 1920.0, h: 1088.0, filter: Filter::Upscaled, t, ..Picture::default() });
            }
        }
        let read = to.read(&gfx).is_some();
        line!(
            out,
            "speed   a frame with its motion, a picture in between and both enlarged to 1920 x 1088: {:.2} ms{}",
            ms(t0) / f64::from(rounds),
            if read { "" } else { "  (FAILED)" }
        );
    }
    if let Some(other) = against {
        compare(&mut out, other);
    }
    line!(out, "done");
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The made-up scene is the Windows app's, pixel for pixel: a sum over all pixels of some
    /// frames, worked out from the pictures its "--render-test" writes.
    #[test]
    fn the_scene_is_the_windows_apps() {
        let sum = |px: &[u32]| px.iter().fold(0u64, |s, p| s.wrapping_mul(31).wrapping_add(u64::from(*p & 0xFF_FFFF)));
        assert_eq!(scene(0.0, 0.5, 0.25).len(), W * H);
        // The status display stays, whatever moves.
        let (a, b) = (scene(0.0, 0.5, 0.25), scene(11.0, 4.0, 1.0));
        assert_eq!((a[11 * W + 50], b[11 * W + 50]), (0xFFDC2828, 0xFFDC2828));
        assert_eq!((a[10 * W + 12], b[21 * W + 131]), (0xFFFFFFFF, 0xFFFFFFFF));
        assert_ne!(sum(&a), sum(&b));
        // A frame is the same every time it is asked for.
        assert_eq!(sum(&scene(11.0, 4.0, 1.0)), sum(&b));
    }

    #[test]
    fn measurements_measure() {
        let a = vec![rgb(10, 20, 30); 100];
        let mut b = a.clone();
        assert_eq!(psnr(&a, &b), 99.0);
        b[0] = rgb(10, 20, 31);
        assert!(psnr(&a, &b) > 60.0 && psnr(&a, &b) < 99.0);
        assert_eq!(apart(rgb(10, 20, 30), rgb(13, 20, 28)), 3);
        assert_eq!(difference(&a, &b)[0], rgb(3, 3, 3));
        assert_eq!(crop(&[1, 2, 3, 4, 5, 6, 7, 8, 9], 3, 1, 1, 2, 2), [5, 6, 8, 9]);
    }

    #[test]
    fn a_picture_written_is_read_back() {
        let dir = crate::testkit::scratch("png");
        let px = scene(3.0, 1.0, 0.0);
        std::fs::write(dir.join("a.png"), core::png_encode(&px, W, H)).unwrap();
        let (back, w, h) = read_png(&dir.join("a.png")).expect("the picture");
        assert_eq!((w, h), (W, H));
        assert_eq!(back, px);
        std::fs::remove_dir_all(dir).unwrap();
    }
}
