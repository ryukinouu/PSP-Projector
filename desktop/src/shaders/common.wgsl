// The shaders of the picture (gfx.rs): the same as the Windows app's (pc/src/shaders.h), in
// WGSL. Everything works on the picture as the PSP sent it: 480 x 272 (or half that), in gamma
// space, one texel a pixel.

// A triangle that covers the viewport; uv runs 0..1 across it.
struct VsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs_main(@builtin(vertex_index) id: u32) -> VsOut {
    let p = vec2<f32>(f32((id << 1u) & 2u), f32(id & 2u));
    var o: VsOut;
    o.uv = p;
    o.pos = vec4<f32>(p * vec2<f32>(2.0, -2.0) + vec2<f32>(-1.0, 1.0), 0.0, 1.0);
    return o;
}

@group(0) @binding(1) var lin: sampler;
@group(0) @binding(2) var pnt: sampler;

fn max3(v: vec3<f32>) -> f32 {
    return max(v.x, max(v.y, v.z));
}
