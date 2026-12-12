// Frame generation: the picture a part t of the way from frame A to frame B. Each pixel is
// fetched from both frames along its motion and mixed. Where the two do not agree (something
// appeared or vanished there, or the motion was not found), it shows the nearer frame as it is
// rather than a mix of two things. What has kept its colour for some frames (a status display
// over a moving background) is copied, whatever moves around it.

struct C {
    src_size: vec4<f32>,        // w, h, 1/w, 1/h
    prm: vec4<f32>,             // t, still for this many frames (/255) counts as not moving,
                                // agree below this, disagree above this
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var frame_a: texture_2d<f32>;
@group(0) @binding(4) var frame_b: texture_2d<f32>;
@group(0) @binding(5) var motion: texture_2d<f32>;
@group(0) @binding(6) var still: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let t = c.prm.x;
    // The pixel itself, read by its place (the picture made is as large as the frames): OpenGL
    // does not take one texture with two samplers.
    let at = vec2<i32>(i.pos.xy);
    let a0 = textureLoad(frame_a, at, 0).rgb;
    let b0 = textureLoad(frame_b, at, 0).rgb;
    if (textureLoad(still, at, 0).r >= c.prm.y) {
        return vec4<f32>(b0, 1.0);
    }

    let v = textureSampleLevel(motion, lin, i.uv, 0.0).rg * c.src_size.zw;
    let a = textureSampleLevel(frame_a, lin, i.uv - t * v, 0.0).rgb;
    let b = textureSampleLevel(frame_b, lin, i.uv + (1.0 - t) * v, 0.0).rgb;
    let moved = mix(a, b, t);
    let nearer = select(b0, a0, t < 0.5);
    let apart = smoothstep(c.prm.z, c.prm.w, max3(abs(a - b)));
    return vec4<f32>(mix(moved, nearer, apart), 1.0);
}
