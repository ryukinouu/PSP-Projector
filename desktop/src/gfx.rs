//! The picture, drawn on the graphics card (Vulkan or OpenGL on Linux, Metal on macOS): the
//! plain enlargements, "Sharp pixels" and "Smooth".
//!
//! The "Upscaled" and "Pixel art" pictures and frame generation come with Raven Suite Pro:
//! PSP-Projector's Pro version is built with its own file in the place of this one (see
//! README, Licence). What the window asks of them is answered here for a program without
//! them.

use std::collections::HashMap;

use wgpu::TextureFormat as Format;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Filter {
    /// Whole pixels, the last fraction smoothed (the default).
    Sharp,
    /// Bilinear.
    Smooth,
    /// The Pro version's two pictures. Here "Smooth" is drawn in their place.
    Upscaled,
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
    /// 1: the newest frame. (Below 1 is the Pro version's: a picture in between.)
    #[allow(dead_code)]
    pub t: f32,
}

impl Default for Picture {
    fn default() -> Self {
        Picture { x: 0.0, y: 0.0, w: 0.0, h: 0.0, filter: Filter::Sharp, opacity: 1.0, behind: [0.0; 3], t: 1.0 }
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
}

const COMMON: &str = include_str!("shaders/common.wgsl");

impl Shader {
    #[cfg(test)]
    const ALL: [Shader; 1] = [Shader::Scale];

    fn name(self) -> &'static str {
        match self {
            Shader::Scale => "scale",
        }
    }

    /// How many textures it reads.
    fn textures(self) -> usize {
        1
    }

    fn source(self) -> String {
        let body = match self {
            Shader::Scale => include_str!("shaders/scale.wgsl"),
        };
        format!("{COMMON}\n{body}")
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

/// The constants of a pass: four vectors of four numbers at most.
const CONSTS: u64 = 64;
/// Passes between two flushes.
const SLOTS: u32 = 64;

const COLOUR: Format = Format::Rgba8Unorm;

pub struct Gfx {
    device: wgpu::Device,
    queue: wgpu::Queue,
    lin: wgpu::Sampler,
    pnt: wgpu::Sampler,
    /// For passes that read one texture.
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

    /// The newest frame.
    frame: Option<Tex>,
    fw: u32,
    fh: u32,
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
    pub fn new(_adapter: &wgpu::Adapter, device: wgpu::Device, queue: wgpu::Queue) -> Gfx {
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

        let layouts: Vec<wgpu::BindGroupLayout> = (1..=1u32)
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
            frame: None,
            fw: 0,
            fh: 0,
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

    /// True if these graphics can draw `filter` to a target of this format. The Pro version's
    /// pictures are not in this program.
    pub fn can_filter(&mut self, filter: Filter, format: Format) -> bool {
        match filter {
            Filter::Sharp | Filter::Smooth => self.usable(&[Shader::Scale], format),
            Filter::Upscaled | Filter::PixelArt => false,
        }
    }

    /// The Pro version's: these graphics can make pictures in between. Never here.
    pub fn can_generate(&mut self) -> bool {
        false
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

    /// The Pro version's: frame generation is wanted. Nothing to do here.
    pub fn set_motion(&mut self, _on: bool) {}

    #[cfg(test)]
    pub fn has_frame(&self) -> bool {
        self.frame.is_some()
    }

    /// The Pro version's: pictures between the last two frames can be drawn. Never here.
    pub fn can_interpolate(&self) -> bool {
        false
    }

    /// The newest frame (0xFFRRGGBB, top row first).
    pub fn push_frame(&mut self, pixels: &[u32], w: usize, h: usize, _follows: bool) {
        if w == 0 || h == 0 || pixels.len() < w * h {
            return;
        }
        let (w32, h32) = (w as u32, h as u32);
        let mut tex = self.frame.take();
        let made = self.make_tex(&mut tex, w32, h32, COLOUR, false, 1);
        self.frame = tex;
        if !made {
            return;
        }
        self.fw = w32;
        self.fh = h32;
        self.rgba.clear();
        self.rgba.extend(pixels[..w * h].iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8, 0xFF]));
        if let Some(tex) = &self.frame {
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo { texture: &tex.texture, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
                &self.rgba,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w32 * 4), rows_per_image: Some(h32) },
                wgpu::Extent3d { width: w32, height: h32, depth_or_array_layers: 1 },
            );
        }
    }

    // ---- drawing ------------------------------------------------------------------------------

    /// Fills the target with what is behind the picture.
    pub fn begin(&mut self, encoder: &mut wgpu::CommandEncoder, target: Target<'_>, clear: [f32; 3]) {
        Gfx::clear(encoder, target.view, clear);
    }

    /// Draws the picture. False if nothing could be drawn (no frame yet, or the shader cannot
    /// be made on these graphics).
    pub fn draw(&mut self, encoder: &mut wgpu::CommandEncoder, target: Target<'_>, p: &Picture) -> bool {
        if self.fw == 0 || p.w < 1.0 || p.h < 1.0 {
            return false;
        }
        let Some(src) = self.frame.as_ref().map(|t| t.view.clone()) else { return false };
        let (fw, fh) = (self.fw as f32, self.fh as f32);
        // "Sharp pixels": whole pixels first, then the last fraction smoothed.
        let whole = if p.filter == Filter::Sharp { (p.w / fw - 0.01).ceil().clamp(1.0, 8.0) } else { 1.0 };
        let consts = [fw, fh, 1.0 / fw, 1.0 / fh, p.behind[0], p.behind[1], p.behind[2], p.opacity, whole, 0.0, 0.0, 0.0];
        self.pass(encoder, target, [p.x, p.y, p.w, p.h], Shader::Scale, &[&src], &consts)
    }
}

/// A picture that is drawn to without a window, for the tests.
#[cfg(test)]
pub struct Offscreen {
    texture: wgpu::Texture,
    pub view: wgpu::TextureView,
    pub w: u32,
    pub h: u32,
}

#[cfg(test)]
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

    /// The shader is good WGSL: checked without graphics, so on any computer.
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
    fn gfx_here() -> Option<Gfx> {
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
    fn the_plain_pictures_draw_the_frame_where_it_is_put() {
        let Some(mut gfx) = gfx_here() else {
            eprintln!("no graphics here: not tried");
            return;
        };
        let frame = quarters(480, 272);
        gfx.push_frame(&frame, 480, 272, false);
        assert!(gfx.has_frame() && !gfx.can_interpolate() && !gfx.can_generate());
        let to = Offscreen::new(&gfx, 1100, 640).expect("a target");
        assert!(gfx.can_filter(Filter::Sharp, COLOUR) && gfx.can_filter(Filter::Smooth, COLOUR));
        assert!(!gfx.can_filter(Filter::Upscaled, COLOUR) && !gfx.can_filter(Filter::PixelArt, COLOUR));
        // The Pro version's pictures are asked for by a setting it left: the plain one is drawn.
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
            assert_eq!((at(70, 48), at(1029, 591)), (0xFF0000, 0xFFFFFF), "{filter:?}");
            assert_eq!((at(1030, 591), at(1029, 592)), (0x808080, 0x808080), "{filter:?}");
        }
        // Dimmed, as behind a message: 18 % of white over the grey of the window.
        let p = Picture { x: 70.0, y: 48.0, w: 960.0, h: 544.0, filter: Filter::Smooth, opacity: 0.18, behind: [0.035, 0.035, 0.043], ..Picture::default() };
        let got = drawn(&mut gfx, &to, [0.035, 0.035, 0.043], &p);
        assert_eq!(got[(48 + 444) * 1100 + 70 + 860] & 0xFF_FFFF, 0x353537);
    }
}
