// Frame generation: for how many frames in a row each pixel has kept its colour (255 at most).
// A status display stays as it is while the game moves behind it; a pixel of something that
// moves can keep its colour from one frame to the next by chance (a plain area passing by), but
// hardly three times in a row.

struct C {
    prm: vec4<f32>,             // "the same" below this
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var frame_a: texture_2d<f32>;
@group(0) @binding(4) var frame_b: texture_2d<f32>;
@group(0) @binding(5) var before: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let a = textureSampleLevel(frame_a, pnt, i.uv, 0.0).rgb;
    let b = textureSampleLevel(frame_b, pnt, i.uv, 0.0).rgb;
    if (max3(abs(a - b)) >= c.prm.x) {
        return vec4<f32>(0.0);
    }
    return vec4<f32>(min(textureSampleLevel(before, pnt, i.uv, 0.0).r + 1.0 / 255.0, 1.0));
}
