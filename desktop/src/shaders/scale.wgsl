// Plain enlargement. "Sharp": every pixel is first multiplied by a whole number k without
// blending, and only the last fraction is smoothed; in one pass that is a bilinear lookup whose
// position moves only near a pixel's edge. Also the last pass of every other filter (k = 1 is
// plain bilinear).

struct C {
    src_size: vec4<f32>,        // w, h, 1/w, 1/h
    clear_opacity: vec4<f32>,   // what is behind the picture, and its opacity
    misc: vec4<f32>,            // k, 0, 0, 0
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var t0: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let k = max(c.misc.x, 1.0);
    let texel = i.uv * c.src_size.xy;
    let base = floor(texel);
    var f = texel - base - 0.5;
    let region = 0.5 - 0.5 / k;
    f = (f - clamp(f, vec2<f32>(-region), vec2<f32>(region))) * k + 0.5;
    let colour = textureSampleLevel(t0, lin, (base + f) * c.src_size.zw, 0.0).rgb;
    return vec4<f32>(mix(c.clear_opacity.rgb, colour, c.clear_opacity.a), 1.0);
}
