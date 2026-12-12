//! The picture, drawn on the graphics card (Vulkan or OpenGL on Linux, Metal on macOS): the
//! plain enlargements ("Sharp pixels", "Smooth"), the filters of Raven Suite Pro ("Upscaled",
//! "Pixel art") and the pictures made in between two frames (frame generation).
//!
//! This is the Windows app's Direct3D picture (pc/src/gfx.cpp) pass for pass, with its shaders
//! (pc/src/shaders.h) written out in WGSL (src/shaders). "--render-test" (render_test.rs)
//! draws the same made-up pictures as the Windows app's test, to compare the two.

use std::collections::HashMap;

use wgpu::TextureFormat as Format;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Filter {
    /// Whole pixels, the last fraction smoothed (the default).
    Sharp,
    /// Bilinear.
    Smooth,
    /// AMD FSR 1: edges followed, then sharpened.
    Upscaled,
    /// Blocks with their diagonals cut straight.
    PixelArt,
}

/// What to draw, and where.
#[derive(Debug, Clone, Copy)]
pub struct Picture {
    /// Where, in the target's pixels.
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub filter: Filter,
    /// Over `behind`.
    pub opacity: f32,
    pub behind: [f32; 3],
    /// 1: the newest frame; below 1: that far from the frame before towards it.
    pub t: f32,
}

impl Default for Picture {
    fn default() -> Self {
        Picture { x: 0.0, y: 0.0, w: 0.0, h: 0.0, filter: Filter::Sharp, opacity: 1.0, behind: [0.0; 3], t: 1.0 }
    }
}

/// Tuning of the in-between pictures.
#[derive(Debug, Clone, Copy)]
pub struct Tuning {
    /// Cost of leaving the prediction.
    pub near_weight: f32,
    /// Cost of motion as such.
    pub size_weight: f32,
    /// Below: the pixel did not change.
    pub same: f32,
    /// Unchanged this long: it does not move.
    pub still_frames: i32,
    pub agree: f32,
    pub disagree: f32,
    /// The vector median.
    pub smooth: bool,
}

impl Default for Tuning {
    fn default() -> Self {
        Tuning { near_weight: 0.020, size_weight: 0.004, same: 0.006, still_frames: 3, agree: 0.08, disagree: 0.25, smooth: true }
    }
}

/// Where a pass draws to.
#[derive(Clone, Copy)]
pub struct Target<'a> {
    pub view: &'a wgpu::TextureView,
    pub format: Format,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum Shader {
    Scale,
    Easu,
    Rcas,
    PixelArt,
    Luma,
    Half,
    MotionWide,
    Motion,
    MotionSmooth,
    Still,
    Between,
}

const COMMON: &str = include_str!("shaders/common.wgsl");

impl Shader {
    #[cfg(test)]
    const ALL: [Shader; 11] = [
        Shader::Scale,
        Shader::Easu,
        Shader::Rcas,
        Shader::PixelArt,
        Shader::Luma,
        Shader::Half,
        Shader::MotionWide,
        Shader::Motion,
        Shader::MotionSmooth,
        Shader::Still,
        Shader::Between,
    ];

    fn name(self) -> &'static str {
        match self {
            Shader::Scale => "scale",
            Shader::Easu => "fsr-easu",
            Shader::Rcas => "fsr-rcas",
            Shader::PixelArt => "pixel-art",
            Shader::Luma => "luma",
            Shader::Half => "half",
            Shader::MotionWide => "motion-wide",
            Shader::Motion => "motion",
            Shader::MotionSmooth => "motion-smooth",
            Shader::Still => "still",
            Shader::Between => "between",
        }
    }

    /// How many textures it reads.
    fn textures(self) -> usize {
        match self {
            Shader::MotionWide | Shader::Motion | Shader::Still => 3,
            Shader::Between => 4,
            _ => 1,
        }
    }

    fn source(self) -> String {
        let body = match self {
            Shader::Scale => include_str!("shaders/scale.wgsl"),
            Shader::Easu => include_str!("shaders/easu.wgsl"),
            Shader::Rcas => include_str!("shaders/rcas.wgsl"),
            Shader::PixelArt => include_str!("shaders/pixelart.wgsl"),
            Shader::Luma => include_str!("shaders/luma.wgsl"),
            Shader::Half => include_str!("shaders/half.wgsl"),
            Shader::MotionWide | Shader::Motion => include_str!("shaders/motion.wgsl"),
            Shader::MotionSmooth => include_str!("shaders/motion_smooth.wgsl"),
            Shader::Still => include_str!("shaders/still.wgsl"),
            Shader::Between => include_str!("shaders/between.wgsl"),
        };
        let radius = match self {
            Shader::MotionWide => "const RADIUS: i32 = 3;\n",
            Shader::Motion => "const RADIUS: i32 = 2;\n",
            _ => "",
        };
        format!("{COMMON}\n{radius}{body}")
    }
}

/// A texture with the views it is used through.
struct Tex {
    texture: wgpu::Texture,
    /// All of it.
    view: wgpu::TextureView,
    /// Each mip level alone.
    mips: Vec<wgpu::TextureView>,
    w: u32,
    h: u32,
}

/// Of the motion search.
const MAX_LEVELS: usize = 4;
/// One motion vector every 4 pixels.
const GRID: u32 = 4;
/// The constants of a pass: four vectors of four numbers at most.
const CONSTS: u64 = 64;
/// Passes between two flushes; a frame with everything on takes 13.
const SLOTS: u32 = 64;

const COLOUR: Format = Format::Rgba8Unorm;
const GREY: Format = Format::R8Unorm;
const FIELD: Format = Format::Rgba16Float;

pub struct Gfx {
    device: wgpu::Device,
    queue: wgpu::Queue,
    lin: wgpu::Sampler,
    pnt: wgpu::Sampler,
    /// For passes that read 1, 2, 3 and 4 textures.
    layouts: Vec<wgpu::BindGroupLayout>,
    pipeline_layouts: Vec<wgpu::PipelineLayout>,
    modules: HashMap<Shader, Option<wgpu::ShaderModule>>,
    pipelines: HashMap<(Shader, Format), Option<wgpu::RenderPipeline>>,
    /// The passes' constants, one slot a pass, written to the graphics card by `flush`.
    consts: wgpu::Buffer,
    staged: Vec<u8>,
    slot: u32,
    slot_size: u32,
    max_size: u32,
    /// The motion's textures can be drawn to here.
    can_motion: bool,

    /// Frames: [newest] and the one before.
    frame: [Option<Tex>; 2],
    luma: [Option<Tex>; 2],
    newest: usize,
    frames: usize,
    fw: u32,
    fh: u32,
    follows: bool,
    motion_on: bool,
    motion_ready: bool,
    field: [Option<Tex>; MAX_LEVELS],
    field_smooth: Option<Tex>,
    /// For how long each pixel has not changed: [still_now].
    still: [Option<Tex>; 2],
    still_now: usize,
    levels: usize,
    /// A picture made in between.
    between: Option<Tex>,
    /// The enlarged picture before its last pass.
    big: Option<Tex>,
    tune: Tuning,
    rgba: Vec<u8>,
}

/// Runs something that makes things on the graphics card, and gives what went wrong, if
/// anything did (instead of the panic wgpu answers a mistake with).
fn checked<T>(device: &wgpu::Device, make: impl FnOnce() -> T) -> Result<T, String> {
    let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
    let made = make();
    match pollster::block_on(scope.pop()) {
        None => Ok(made),
        Some(error) => Err(error.to_string()),
    }
}

impl Gfx {
    pub fn new(adapter: &wgpu::Adapter, device: wgpu::Device, queue: wgpu::Queue) -> Gfx {
        let sampler = |filter| {
            device.create_sampler(&wgpu::SamplerDescriptor {
                address_mode_u: wgpu::AddressMode::ClampToEdge,
                address_mode_v: wgpu::AddressMode::ClampToEdge,
                address_mode_w: wgpu::AddressMode::ClampToEdge,
                mag_filter: filter,
                min_filter: filter,
                mipmap_filter: wgpu::MipmapFilterMode::Nearest,
                ..Default::default()
            })
        };
        let (lin, pnt) = (sampler(wgpu::FilterMode::Linear), sampler(wgpu::FilterMode::Nearest));

        let layouts: Vec<wgpu::BindGroupLayout> = (1..=4u32)
            .map(|textures| {
                let mut entries = vec![
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: true, min_binding_size: wgpu::BufferSize::new(CONSTS) },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry { binding: 1, visibility: wgpu::ShaderStages::FRAGMENT, ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering), count: None },
                    wgpu::BindGroupLayoutEntry { binding: 2, visibility: wgpu::ShaderStages::FRAGMENT, ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering), count: None },
                ];
                for i in 0..textures {
                    entries.push(wgpu::BindGroupLayoutEntry {
                        binding: 3 + i,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture { sample_type: wgpu::TextureSampleType::Float { filterable: true }, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false },
                        count: None,
                    });
                }
                device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: None, entries: &entries })
            })
            .collect();
        let pipeline_layouts = layouts
            .iter()
            .map(|layout| device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: None, bind_group_layouts: &[Some(layout)], immediate_size: 0 }))
            .collect();

        let limits = device.limits();
        let slot_size = (CONSTS as u32).max(limits.min_uniform_buffer_offset_alignment);
        let consts = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: u64::from(slot_size) * u64::from(SLOTS),
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let draws = |format| adapter.get_texture_format_features(format).allowed_usages.contains(wgpu::TextureUsages::RENDER_ATTACHMENT);
        let can_motion = draws(GREY) && draws(FIELD);
        if !can_motion {
            crate::log!("gfx: these graphics cannot draw to the textures frame generation needs");
        }

        Gfx {
            device,
            queue,
            lin,
            pnt,
            layouts,
            pipeline_layouts,
            modules: HashMap::new(),
            pipelines: HashMap::new(),
            consts,
            staged: vec![0; (slot_size * SLOTS) as usize],
            slot: 0,
            slot_size,
            max_size: limits.max_texture_dimension_2d,
            can_motion,
            frame: [None, None],
            luma: [None, None],
            newest: 0,
            frames: 0,
            fw: 0,
            fh: 0,
            follows: false,
            motion_on: false,
            motion_ready: false,
            field: [None, None, None, None],
            field_smooth: None,
            still: [None, None],
            still_now: 0,
            levels: 0,
            between: None,
            big: None,
            tune: Tuning::default(),
            rgba: Vec::new(),
        }
    }

    pub fn device(&self) -> &wgpu::Device {
        &self.device
    }

    pub fn queue(&self) -> &wgpu::Queue {
        &self.queue
    }

    /// The largest side a texture may have here.
    pub fn max_size(&self) -> u32 {
        self.max_size
    }

    fn pipeline(&mut self, shader: Shader, format: Format) -> Option<wgpu::RenderPipeline> {
        if let Some(known) = self.pipelines.get(&(shader, format)) {
            return known.clone();
        }
        let device = &self.device;
        let module = self
            .modules
            .entry(shader)
            .or_insert_with(|| {
                let source = shader.source();
                match checked(device, || device.create_shader_module(wgpu::ShaderModuleDescriptor { label: Some(shader.name()), source: wgpu::ShaderSource::Wgsl(source.as_str().into()) })) {
                    Ok(module) => Some(module),
                    Err(why) => {
                        crate::log!("gfx: shader {} could not be made: {why}", shader.name());
                        None
                    }
                }
            })
            .clone();
        let made = module.and_then(|module| {
            let layout = &self.pipeline_layouts[shader.textures() - 1];
            let made = checked(device, || {
                device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                    label: Some(shader.name()),
                    layout: Some(layout),
                    vertex: wgpu::VertexState { module: &module, entry_point: Some("vs_main"), compilation_options: Default::default(), buffers: &[] },
                    primitive: wgpu::PrimitiveState::default(),
                    depth_stencil: None,
                    multisample: wgpu::MultisampleState::default(),
                    fragment: Some(wgpu::FragmentState {
                        module: &module,
                        entry_point: Some("fs_main"),
                        compilation_options: Default::default(),
                        targets: &[Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                    }),
                    multiview_mask: None,
                    cache: None,
                })
            });
            match made {
                Ok(pipeline) => Some(pipeline),
                Err(why) => {
                    crate::log!("gfx: shader {} could not be used for {format:?}: {why}", shader.name());
                    None
                }
            }
        });
        self.pipelines.insert((shader, format), made.clone());
        made
    }

    /// True if the shaders can be made here, for a target of this format.
    fn usable(&mut self, shaders: &[Shader], format: Format) -> bool {
        shaders.iter().all(|&shader| self.pipeline(shader, format).is_some())
    }

    /// True if these graphics can draw `filter` to a target of this format. (`draw` shows the
    /// plain picture where they cannot.)
    pub fn can_filter(&mut self, filter: Filter, format: Format) -> bool {
        match filter {
            Filter::Sharp | Filter::Smooth => self.usable(&[Shader::Scale], format),
            Filter::Upscaled => self.usable(&[Shader::Easu], COLOUR) && self.usable(&[Shader::Rcas], format),
            Filter::PixelArt => self.usable(&[Shader::PixelArt], COLOUR) && self.usable(&[Shader::Scale], format),
        }
    }

    /// True if these graphics can make pictures in between.
    pub fn can_generate(&mut self) -> bool {
        self.can_motion
            && self.usable(&[Shader::Luma, Shader::Half, Shader::Still], GREY)
            && self.usable(&[Shader::MotionWide, Shader::Motion, Shader::MotionSmooth], FIELD)
            && self.usable(&[Shader::Between], COLOUR)
    }

    fn make_tex(&self, slot: &mut Option<Tex>, w: u32, h: u32, format: Format, render: bool, mips: u32) -> bool {
        if slot.as_ref().is_some_and(|t| t.w == w && t.h == h && t.mips.len() == mips as usize) {
            return true;
        }
        *slot = None;
        if w == 0 || h == 0 || w > self.max_size || h > self.max_size {
            return false;
        }
        let mut usage = wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST;
        if render {
            usage |= wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC;
        }
        let made = checked(&self.device, || {
            let texture = self.device.create_texture(&wgpu::TextureDescriptor {
                label: None,
                size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
                mip_level_count: mips,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage,
                view_formats: &[],
            });
            let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
            let mips = (0..mips).map(|level| texture.create_view(&wgpu::TextureViewDescriptor { base_mip_level: level, mip_level_count: Some(1), ..Default::default() })).collect();
            Tex { texture, view, mips, w, h }
        });
        match made {
            Ok(tex) => {
                *slot = Some(tex);
                true
            }
            Err(why) => {
                crate::log!("gfx: no texture of {w} x {h}: {why}");
                false
            }
        }
    }

    /// One pass: `shader` over the viewport of `target`, reading `textures`, with `consts`.
    fn pass(&mut self, encoder: &mut wgpu::CommandEncoder, target: Target<'_>, viewport: [f32; 4], shader: Shader, textures: &[&wgpu::TextureView], consts: &[f32]) -> bool {
        let Some(pipeline) = self.pipeline(shader, target.format) else { return false };
        if self.slot >= SLOTS || textures.len() != shader.textures() || viewport[2] < 1.0 || viewport[3] < 1.0 {
            return false;
        }
        let offset = self.slot * self.slot_size;
        self.slot += 1;
        let staged = &mut self.staged[offset as usize..offset as usize + CONSTS as usize];
        staged.fill(0);
        for (bytes, value) in staged.chunks_exact_mut(4).zip(consts) {
            bytes.copy_from_slice(&value.to_ne_bytes());
        }

        let mut entries = vec![
            wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding { buffer: &self.consts, offset: 0, size: wgpu::BufferSize::new(CONSTS) }) },
            wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.lin) },
            wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::Sampler(&self.pnt) },
        ];
        for (i, view) in textures.iter().enumerate() {
            entries.push(wgpu::BindGroupEntry { binding: 3 + i as u32, resource: wgpu::BindingResource::TextureView(view) });
        }
        let group = self.device.create_bind_group(&wgpu::BindGroupDescriptor { label: None, layout: &self.layouts[textures.len() - 1], entries: &entries });

        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some(shader.name()),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target.view,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_viewport(viewport[0], viewport[1], viewport[2], viewport[3], 0.0, 1.0);
        pass.set_pipeline(&pipeline);
        pass.set_bind_group(0, &group, &[offset]);
        pass.draw(0..3, 0..1);
        true
    }

    /// Fills a target with one colour.
    fn clear(encoder: &mut wgpu::CommandEncoder, view: &wgpu::TextureView, colour: [f32; 3]) {
        encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: None,
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color { r: colour[0].into(), g: colour[1].into(), b: colour[2].into(), a: 1.0 }), store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
    }

    /// Hands the constants of the passes made since the last call to the graphics card. To be
    /// called before the encoder those passes are in is submitted.
    pub fn flush(&mut self) {
        if self.slot > 0 {
            self.queue.write_buffer(&self.consts, 0, &self.staged[..(self.slot * self.slot_size) as usize]);
            self.slot = 0;
        }
    }

    // ---- frames -------------------------------------------------------------------------------

    /// Frame generation is wanted: the motion between each two frames is worked out as they
    /// come.
    pub fn set_motion(&mut self, on: bool) {
        self.motion_on = on;
        if !on {
            self.motion_ready = false;
        }
    }

    #[cfg(test)]
    pub fn has_frame(&self) -> bool {
        self.frames > 0
    }

    /// Pictures between the last two frames can be drawn.
    pub fn can_interpolate(&self) -> bool {
        self.motion_ready
    }

    /// The newest frame (0xFFRRGGBB, top row first). `follows` is false when it has nothing to
    /// do with the frame before (the first one, a cut to another scene): then nothing is made
    /// in between.
    pub fn push_frame(&mut self, pixels: &[u32], w: usize, h: usize, mut follows: bool) {
        if w == 0 || h == 0 || pixels.len() < w * h {
            return;
        }
        let (w32, h32) = (w as u32, h as u32);
        if w32 != self.fw || h32 != self.fh {
            // Another size: nothing before it counts.
            self.fw = w32;
            self.fh = h32;
            self.frames = 0;
            follows = false;
        }
        let slot = if self.frames == 0 { 0 } else { 1 - self.newest };
        let mut tex = self.frame[slot].take();
        let made = self.make_tex(&mut tex, w32, h32, COLOUR, false, 1);
        self.frame[slot] = tex;
        if !made {
            return;
        }
        self.rgba.clear();
        self.rgba.extend(pixels[..w * h].iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8, 0xFF]));
        if let Some(tex) = &self.frame[slot] {
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo { texture: &tex.texture, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
                &self.rgba,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w32 * 4), rows_per_image: Some(h32) },
                wgpu::Extent3d { width: w32, height: h32, depth_or_array_layers: 1 },
            );
        }
        self.newest = slot;
        self.frames = (self.frames + 1).min(2);
        self.follows = follows && self.frames == 2;
        self.motion_ready = false;
        if self.motion_on && self.can_motion {
            let mut encoder = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            self.motion_ready = self.work_out_motion(&mut encoder);
            self.flush();
            self.queue.submit([encoder.finish()]);
        }
    }

    /// True when the motion between the last two frames is there.
    fn work_out_motion(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        let all = [Shader::Luma, Shader::Half, Shader::Still];
        let fields = [Shader::MotionWide, Shader::Motion, Shader::MotionSmooth];
        if !self.usable(&all, GREY) || !self.usable(&fields, FIELD) || !self.usable(&[Shader::Between], COLOUR) {
            return false;
        }
        let (fw, fh) = (self.fw, self.fh);
        let (newest, before) = (self.newest, 1 - self.newest);

        // How many times the picture can be halved and still be worth searching.
        let mut levels = 1;
        while levels < MAX_LEVELS && (fw >> levels) >= 32 && (fh >> levels) >= 16 {
            levels += 1;
        }
        self.levels = levels;

        // The newest frame's brightness, with its smaller copies. The frame before has its own
        // from when it was the newest.
        let mut luma = self.luma[newest].take();
        let made = self.make_tex(&mut luma, fw, fh, GREY, true, levels as u32);
        self.luma[newest] = luma;
        let (Some(frame), true) = (self.frame[newest].as_ref().map(|t| t.view.clone()), made) else { return false };
        let Some(mips) = self.luma[newest].as_ref().map(|t| t.mips.clone()) else { return false };
        self.pass(encoder, Target { view: &mips[0], format: GREY }, [0.0, 0.0, fw as f32, fh as f32], Shader::Luma, &[&frame], &[]);
        for level in 1..levels {
            let (lw, lh) = ((fw >> level).max(1), (fh >> level).max(1));
            self.pass(encoder, Target { view: &mips[level], format: GREY }, [0.0, 0.0, lw as f32, lh as f32], Shader::Half, &[&mips[level - 1]], &[]);
        }

        // For how long each pixel has stood still. A cut starts the count again.
        for i in 0..2 {
            let mut still = self.still[i].take();
            let made = self.make_tex(&mut still, fw, fh, GREY, true, 1);
            self.still[i] = still;
            if !made {
                return false;
            }
        }
        let still = [self.still[0].as_ref().map(|t| t.view.clone()), self.still[1].as_ref().map(|t| t.view.clone())];
        let [Some(still0), Some(still1)] = still else { return false };
        let still = [still0, still1];
        let luma_before = self.luma[before].as_ref().filter(|t| t.w == fw && t.h == fh && t.mips.len() == levels).map(|t| t.view.clone());
        let frame_before = self.frame[before].as_ref().map(|t| t.view.clone());
        let (Some(luma_before), Some(frame_before), true, true) = (luma_before, frame_before, self.follows, self.frames == 2) else {
            Gfx::clear(encoder, &still[self.still_now], [0.0; 3]);
            return false;
        };
        let Some(luma_now) = self.luma[newest].as_ref().map(|t| t.view.clone()) else { return false };
        self.pass(
            encoder,
            Target { view: &still[1 - self.still_now], format: GREY },
            [0.0, 0.0, fw as f32, fh as f32],
            Shader::Still,
            &[&frame_before, &frame, &still[self.still_now]],
            &[self.tune.same, 0.0, 0.0, 0.0],
        );
        self.still_now = 1 - self.still_now;

        // From the smallest copy to the full picture.
        for level in (0..levels).rev() {
            let (lw, lh) = ((fw >> level).max(1), (fh >> level).max(1));
            let (gw, gh) = (lw.div_ceil(GRID), lh.div_ceil(GRID));
            let mut field = self.field[level].take();
            let made = self.make_tex(&mut field, gw, gh, FIELD, true, 1);
            self.field[level] = field;
            if !made {
                return false;
            }
            let coarsest = level == levels - 1;
            let consts = [lw as f32, lh as f32, 1.0 / lw as f32, 1.0 / lh as f32, level as f32, if coarsest { 0.0 } else { 1.0 }, self.tune.near_weight, self.tune.size_weight];
            // The smallest copy has no coarser answer; its shader does not look at the third
            // texture.
            let coarse = if coarsest { Some(luma_now.clone()) } else { self.field[level + 1].as_ref().map(|t| t.view.clone()) };
            let (Some(coarse), Some(to)) = (coarse, self.field[level].as_ref().map(|t| t.view.clone())) else { return false };
            let shader = if coarsest { Shader::MotionWide } else { Shader::Motion };
            if !self.pass(encoder, Target { view: &to, format: FIELD }, [0.0, 0.0, gw as f32, gh as f32], shader, &[&luma_before, &luma_now, &coarse], &consts) {
                return false;
            }
        }
        if self.tune.smooth {
            let Some((from, w, h)) = self.field[0].as_ref().map(|t| (t.view.clone(), t.w, t.h)) else { return false };
            let mut smooth = self.field_smooth.take();
            let made = self.make_tex(&mut smooth, w, h, FIELD, true, 1);
            self.field_smooth = smooth;
            let (Some(to), true) = (self.field_smooth.as_ref().map(|t| t.view.clone()), made) else { return false };
            let consts = [w as f32, h as f32, 1.0 / w as f32, 1.0 / h as f32];
            if !self.pass(encoder, Target { view: &to, format: FIELD }, [0.0, 0.0, w as f32, h as f32], Shader::MotionSmooth, &[&from], &consts) {
                return false;
            }
        }
        true
    }

    /// The picture a part t of the way from the frame before to the newest.
    fn picture_between(&mut self, encoder: &mut wgpu::CommandEncoder, t: f32) -> Option<wgpu::TextureView> {
        let (fw, fh) = (self.fw, self.fh);
        let mut between = self.between.take();
        let made = self.make_tex(&mut between, fw, fh, COLOUR, true, 1);
        self.between = between;
        if !self.motion_ready || !made {
            return None;
        }
        let consts = [fw as f32, fh as f32, 1.0 / fw as f32, 1.0 / fh as f32, t, (self.tune.still_frames as f32 - 0.5) / 255.0, self.tune.agree, self.tune.disagree];
        let view = |tex: &Option<Tex>| tex.as_ref().map(|t| t.view.clone());
        let a = view(&self.frame[1 - self.newest])?;
        let b = view(&self.frame[self.newest])?;
        let motion = view(if self.tune.smooth { &self.field_smooth } else { &self.field[0] })?;
        let still = view(&self.still[self.still_now])?;
        let to = view(&self.between)?;
        self.pass(encoder, Target { view: &to, format: COLOUR }, [0.0, 0.0, fw as f32, fh as f32], Shader::Between, &[&a, &b, &motion, &still], &consts).then_some(to)
    }

    // ---- drawing ------------------------------------------------------------------------------

    /// Fills the target with what is behind the picture.
    pub fn begin(&mut self, encoder: &mut wgpu::CommandEncoder, target: Target<'_>, clear: [f32; 3]) {
        Gfx::clear(encoder, target.view, clear);
    }

    /// Draws the picture. False if nothing could be drawn (no frame yet, or the plain shader
    /// cannot be made on these graphics).
    pub fn draw(&mut self, encoder: &mut wgpu::CommandEncoder, target: Target<'_>, p: &Picture) -> bool {
        if self.frames == 0 || p.w < 1.0 || p.h < 1.0 {
            return false;
        }
        let view = |tex: &Option<Tex>| tex.as_ref().map(|t| t.view.clone());
        let Some(mut src) = view(&self.frame[self.newest]) else { return false };
        if p.t < 0.999 && self.frames == 2 {
            let before = view(&self.frame[1 - self.newest]);
            if p.t <= 0.001 {
                src = before.unwrap_or(src);
            } else if self.motion_ready {
                src = self.picture_between(encoder, p.t).unwrap_or(src);
            } else if p.t < 0.5 {
                src = before.unwrap_or(src);
            }
        }
        let (fw, fh) = (self.fw as f32, self.fh as f32);
        let scale = p.w / fw;
        let mut filter = p.filter;

        // Nothing to enlarge, or a filter that could not be made: the plain picture.
        if filter == Filter::Upscaled && (scale <= 1.01 || !self.usable(&[Shader::Easu], COLOUR) || !self.usable(&[Shader::Rcas], target.format)) {
            filter = Filter::Smooth;
        }
        if filter == Filter::PixelArt && (scale <= 1.01 || !self.usable(&[Shader::PixelArt], COLOUR)) {
            filter = Filter::Smooth;
        }

        let behind = [p.behind[0], p.behind[1], p.behind[2], p.opacity];
        let plain = |src_w: f32, src_h: f32, k: f32| [src_w, src_h, 1.0 / src_w, 1.0 / src_h, behind[0], behind[1], behind[2], behind[3], k, 0.0, 0.0, 0.0];
        let whole = (scale - 0.01).ceil().clamp(1.0, 8.0);
        let at = [p.x, p.y, p.w, p.h];

        match filter {
            Filter::Sharp => self.pass(encoder, target, at, Shader::Scale, &[&src], &plain(fw, fh, whole)),
            Filter::Smooth => self.pass(encoder, target, at, Shader::Scale, &[&src], &plain(fw, fh, 1.0)),
            Filter::Upscaled => {
                let (ow, oh) = (p.w as u32, p.h as u32);
                let mut big = self.big.take();
                let made = self.make_tex(&mut big, ow, oh, COLOUR, true, 1);
                self.big = big;
                let (Some(big), true) = (view(&self.big), made) else {
                    return self.pass(encoder, target, at, Shader::Scale, &[&src], &plain(fw, fh, 1.0));
                };
                let (ow, oh) = (ow as f32, oh as f32);
                // EASU's constants (FsrEasuCon in ffx_fsr1.h): the whole frame to ow x oh.
                let easu = [fw / ow, fh / oh, 0.5 * fw / ow - 0.5, 0.5 * fh / oh - 0.5, fw, fh, 1.0 / fw, 1.0 / fh];
                self.pass(encoder, Target { view: &big, format: COLOUR }, [0.0, 0.0, ow, oh], Shader::Easu, &[&src], &easu);
                // RCAS: 0 is the sharpest; AMD suggests 0.2. The picture was enlarged a lot,
                // so a little more is left soft.
                let rcas = [(-0.25f32).exp2(), 0.0, 0.0, 0.0, behind[0], behind[1], behind[2], behind[3], p.x, p.y, 0.0, 0.0];
                self.pass(encoder, target, [p.x, p.y, ow, oh], Shader::Rcas, &[&big], &rcas)
            }
            Filter::PixelArt => {
                // Whole blocks first (so every pixel has the same shape), then the last
                // fraction smoothed, as "Sharp" does.
                let (bw, bh) = (self.fw * whole as u32, self.fh * whole as u32);
                let mut big = self.big.take();
                let made = self.make_tex(&mut big, bw, bh, COLOUR, true, 1);
                self.big = big;
                let (Some(big), true) = (view(&self.big), made) else {
                    return self.pass(encoder, target, at, Shader::Scale, &[&src], &plain(fw, fh, 1.0));
                };
                let (bw, bh) = (bw as f32, bh as f32);
                let art = [fw, fh, 1.0 / fw, 1.0 / fh, 0.0, 0.0, 0.0, 1.0, whole, 0.0, 0.0, 0.0];
                self.pass(encoder, Target { view: &big, format: COLOUR }, [0.0, 0.0, bw, bh], Shader::PixelArt, &[&src], &art);
                self.pass(encoder, target, at, Shader::Scale, &[&big], &plain(bw, bh, 1.0))
            }
        }
    }
}

/// A picture that is drawn to without a window (tests, and "--render-test").
pub struct Offscreen {
    texture: wgpu::Texture,
    pub view: wgpu::TextureView,
    pub w: u32,
    pub h: u32,
}

impl Offscreen {
    pub fn new(gfx: &Gfx, w: u32, h: u32) -> Option<Offscreen> {
        let mut tex = None;
        if !gfx.make_tex(&mut tex, w, h, COLOUR, true, 1) {
            return None;
        }
        let tex = tex?;
        Some(Offscreen { texture: tex.texture, view: tex.view, w, h })
    }

    pub fn target(&self) -> Target<'_> {
        Target { view: &self.view, format: COLOUR }
    }

    /// Its pixels (0xFFRRGGBB, top row first), once everything submitted has been drawn.
    pub fn read(&self, gfx: &Gfx) -> Option<Vec<u32>> {
        let row = (self.w * 4).next_multiple_of(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT);
        let buffer = gfx.device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: u64::from(row) * u64::from(self.h),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = gfx.device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        encoder.copy_texture_to_buffer(
            wgpu::TexelCopyTextureInfo { texture: &self.texture, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
            wgpu::TexelCopyBufferInfo { buffer: &buffer, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(self.h) } },
            wgpu::Extent3d { width: self.w, height: self.h, depth_or_array_layers: 1 },
        );
        gfx.queue.submit([encoder.finish()]);
        let (tell, told) = std::sync::mpsc::channel();
        buffer.slice(..).map_async(wgpu::MapMode::Read, move |result| {
            let _ = tell.send(result.is_ok());
        });
        gfx.device.poll(wgpu::PollType::wait_indefinitely()).ok()?;
        if !told.recv().ok()? {
            return None;
        }
        let data = buffer.slice(..).get_mapped_range().ok()?;
        let mut pixels = Vec::with_capacity((self.w * self.h) as usize);
        for line in data.chunks_exact(row as usize) {
            pixels.extend(line[..(self.w * 4) as usize].chunks_exact(4).map(|p| 0xFF00_0000 | u32::from(p[0]) << 16 | u32::from(p[1]) << 8 | u32::from(p[2])));
        }
        Some(pixels)
    }
}

/// The graphics card to draw with, and the connection to it.
pub struct Gpu {
    pub adapter: wgpu::Adapter,
    pub device: wgpu::Device,
    pub queue: wgpu::Queue,
}

/// What `open` found, for the log and the statistics: "Vulkan, llvmpipe (LLVM 15.0.7)".
pub fn describe(adapter: &wgpu::Adapter) -> String {
    let info = adapter.get_info();
    let backend = match info.backend {
        wgpu::Backend::Vulkan => "Vulkan",
        wgpu::Backend::Metal => "Metal",
        wgpu::Backend::Dx12 => "Direct3D 12",
        wgpu::Backend::Gl => "OpenGL",
        _ => "graphics",
    };
    format!("{backend}, {}", info.name)
}

/// Opens the graphics: those that can show on `surface`, or any (`software`: one that works
/// everything out on the processor, where there is one, for tests).
pub fn open(instance: &wgpu::Instance, surface: Option<&wgpu::Surface<'_>>, software: bool) -> Result<Gpu, String> {
    let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::None,
        force_fallback_adapter: software,
        compatible_surface: surface,
        ..Default::default()
    }))
    .map_err(|e| format!("no graphics to draw with ({e})"))?;
    // What every system this runs on has (OpenGL ES 3 among them), with textures as large as
    // these graphics take: a window may be larger than the 2048 pixels that is sure to work.
    let limits = wgpu::Limits::downlevel_defaults().using_resolution(adapter.limits());
    let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor { label: None, required_limits: limits, ..Default::default() }))
        .map_err(|e| format!("the graphics could not be opened ({e})"))?;
    Ok(Gpu { adapter, device, queue })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Every shader is good WGSL: checked without graphics, so on any computer.
    #[test]
    fn the_shaders_are_valid() {
        use wgpu::naga;
        for shader in Shader::ALL {
            let source = shader.source();
            let module = naga::front::wgsl::parse_str(&source).unwrap_or_else(|e| panic!("{}: {}", shader.name(), e.emit_to_string(&source)));
            let mut validator = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::empty());
            validator.validate(&module).unwrap_or_else(|e| panic!("{}: {e:?}", shader.name()));
            let entries: Vec<&str> = module.entry_points.iter().map(|e| e.name.as_str()).collect();
            assert_eq!(entries, ["vs_main", "fs_main"], "{}", shader.name());
            // What the shader reads is what gfx.rs hands it.
            let textures = module.global_variables.iter().filter(|(_, v)| matches!(module.types[v.ty].inner, naga::TypeInner::Image { .. })).count();
            assert_eq!(textures, shader.textures(), "{}", shader.name());
        }
    }

    /// The graphics of this computer, if it has any that work without a screen.
    pub fn gfx_here() -> Option<Gfx> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let gpu = open(&instance, None, false).ok()?;
        Some(Gfx::new(&gpu.adapter, gpu.device, gpu.queue))
    }

    fn drawn(gfx: &mut Gfx, to: &Offscreen, clear: [f32; 3], p: &Picture) -> Vec<u32> {
        let mut encoder = gfx.device().create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        gfx.begin(&mut encoder, to.target(), clear);
        gfx.draw(&mut encoder, to.target(), p);
        gfx.flush();
        gfx.queue().submit([encoder.finish()]);
        to.read(gfx).expect("the picture is read back")
    }

    /// A frame of four quarters: red, green, blue, white.
    fn quarters(w: usize, h: usize) -> Vec<u32> {
        (0..w * h)
            .map(|i| match (i % w < w / 2, i / w < h / 2) {
                (true, true) => 0xFFFF_0000,
                (false, true) => 0xFF00_FF00,
                (true, false) => 0xFF00_00FF,
                (false, false) => 0xFFFF_FFFF,
            })
            .collect()
    }

    #[test]
    fn every_filter_draws_the_frame_where_it_is_put() {
        let Some(mut gfx) = gfx_here() else {
            eprintln!("no graphics here: not tried");
            return;
        };
        let frame = quarters(480, 272);
        gfx.push_frame(&frame, 480, 272, false);
        assert!(gfx.has_frame() && !gfx.can_interpolate());
        let to = Offscreen::new(&gfx, 1100, 640).expect("a target");
        // No filter is quietly replaced by the plain picture: its shaders are made here.
        for shader in [Shader::Scale, Shader::Easu, Shader::Rcas, Shader::PixelArt] {
            assert!(gfx.usable(&[shader], COLOUR), "{}", shader.name());
        }
        for filter in [Filter::Sharp, Filter::Smooth, Filter::Upscaled, Filter::PixelArt] {
            // Twice the size, 70 pixels in and 48 down, on grey.
            let p = Picture { x: 70.0, y: 48.0, w: 960.0, h: 544.0, filter, ..Picture::default() };
            let got = drawn(&mut gfx, &to, [0.5, 0.5, 0.5], &p);
            let at = |x: usize, y: usize| got[y * 1100 + x] & 0xFF_FFFF;
            assert_eq!(at(10, 10), 0x808080, "{filter:?}: behind the picture");
            assert_eq!(at(1090, 630), 0x808080, "{filter:?}: behind the picture");
            assert_eq!(at(70 + 100, 48 + 100), 0xFF0000, "{filter:?}: red");
            assert_eq!(at(70 + 860, 48 + 100), 0x00FF00, "{filter:?}: green");
            assert_eq!(at(70 + 100, 48 + 444), 0x0000FF, "{filter:?}: blue");
            assert_eq!(at(70 + 860, 48 + 444), 0xFFFFFF, "{filter:?}: white");
            // The picture's first and last pixel, and the ones just outside.
            assert_eq!((at(69, 48), at(70, 47)), (0x808080, 0x808080), "{filter:?}");
            // (FSR's sharpening works with a quick 1/x that is a little short at the picture's
            // edge, in AMD's code as here: full red and white come out as FE there.)
            let edge = if filter == Filter::Upscaled { (0xFE0000, 0xFEFEFE) } else { (0xFF0000, 0xFFFFFF) };
            assert_eq!((at(70, 48), at(1029, 591)), edge, "{filter:?}");
            assert_eq!((at(1030, 591), at(1029, 592)), (0x808080, 0x808080), "{filter:?}");
        }
        // Dimmed, as behind a message: 18 % of white over the grey of the window.
        let p = Picture { x: 70.0, y: 48.0, w: 960.0, h: 544.0, filter: Filter::Smooth, opacity: 0.18, behind: [0.035, 0.035, 0.043], ..Picture::default() };
        let got = drawn(&mut gfx, &to, [0.035, 0.035, 0.043], &p);
        assert_eq!(got[(48 + 444) * 1100 + 70 + 860] & 0xFF_FFFF, 0x353537);
    }

    #[test]
    fn a_picture_in_between_follows_what_moves() {
        let Some(mut gfx) = gfx_here() else {
            eprintln!("no graphics here: not tried");
            return;
        };
        // A bright block on a dotted ground moves 8 pixels to the right from frame to frame.
        let frame = |shift: usize| -> Vec<u32> {
            (0..480 * 272)
                .map(|i| {
                    let (x, y) = (i % 480, i / 480);
                    let ground = if (x / 4 + y / 4) % 2 == 0 { 0xFF20_3040 } else { 0xFF28_3848 };
                    if (100 + shift..160 + shift).contains(&x) && (100..160).contains(&y) {
                        0xFFF0_E040
                    } else {
                        ground
                    }
                })
                .collect()
        };
        gfx.set_motion(true);
        for (n, shift) in [0, 8, 16, 24].into_iter().enumerate() {
            gfx.push_frame(&frame(shift), 480, 272, n > 0);
        }
        let to = Offscreen::new(&gfx, 480, 272).expect("a target");
        if !gfx.can_motion {
            eprintln!("these graphics cannot do frame generation: not tried");
            return;
        }
        assert!(gfx.can_interpolate(), "the motion between the frames was worked out");
        let p = Picture { w: 480.0, h: 272.0, filter: Filter::Smooth, t: 0.5, ..Picture::default() };
        let got = drawn(&mut gfx, &to, [0.0; 3], &p);
        // Half way between the last two frames the block is at 120..180.
        let block = |x: usize| got[130 * 480 + x] & 0xFF_FFFF == 0xF0E040;
        assert!(block(124) && block(176), "the block is where it is half way");
        assert!(!block(116) && !block(184), "and nowhere else");
        // t = 1 and t = 0 are the frames themselves.
        let last = drawn(&mut gfx, &to, [0.0; 3], &Picture { t: 1.0, ..p });
        assert_eq!(last, frame(24));
        let before = drawn(&mut gfx, &to, [0.0; 3], &Picture { t: 0.0, ..p });
        assert_eq!(before, frame(16));
        // After a cut nothing is made in between.
        gfx.push_frame(&quarters(480, 272), 480, 272, false);
        assert!(!gfx.can_interpolate());
        let after = drawn(&mut gfx, &to, [0.0; 3], &Picture { t: 0.75, ..p });
        assert_eq!(after, quarters(480, 272));
    }
}
