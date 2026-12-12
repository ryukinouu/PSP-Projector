// Frame generation: the brightness of a frame. Its smaller copies (half.wgsl) are the
// texture's mip levels.

@group(0) @binding(3) var t0: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    return vec4<f32>(dot(textureSampleLevel(t0, pnt, i.uv, 0.0).rgb, vec3<f32>(0.299, 0.587, 0.114)));
}
