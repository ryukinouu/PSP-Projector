// "Pixel art": for pictures drawn pixel by pixel. Each pixel of the PSP's picture becomes a
// block, and where two neighbouring blocks of one colour meet across a corner, the corner
// between them is cut along the diagonal instead of being left as a stair (the idea of the
// EPX / Scale2x family, worked out for any size: the cut is a straight line through the pixel,
// so it stays sharp at every enlargement). Pixels that take part in no such diagonal are left
// exactly as they are.

struct C {
    src_size: vec4<f32>,        // w, h, 1/w, 1/h
    clear_opacity: vec4<f32>,
    misc: vec4<f32>,            // output pixels for one source pixel, 0, 0, 0
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var t0: texture_2d<f32>;

fn px(p: vec2<i32>) -> vec3<f32> {
    return textureLoad(t0, clamp(p, vec2<i32>(0), vec2<i32>(c.src_size.xy) - vec2<i32>(1)), 0).rgb;
}

// How alike two colours look: 0 = the same. Weighted like the eye (YCbCr).
fn diff(a: vec3<f32>, b: vec3<f32>) -> f32 {
    let d = a - b;
    let y = dot(d, vec3<f32>(0.299, 0.587, 0.114));
    let u = dot(d, vec3<f32>(-0.169, -0.331, 0.5));
    let v = dot(d, vec3<f32>(0.5, -0.419, -0.081));
    return abs(y) + 0.5 * abs(u) + 0.5 * abs(v);
}

fn alike(a: vec3<f32>, b: vec3<f32>) -> bool {
    return diff(a, b) < 0.06;
}

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let texel = i.uv * c.src_size.xy;
    let ip = vec2<i32>(floor(texel));
    let f = texel - vec2<f32>(ip) - 0.5;                    // -0.5 .. 0.5 inside the pixel
    let s = vec2<i32>(select(1, -1, f.x < 0.0), select(1, -1, f.y < 0.0));  // the corner's side
    let q = abs(f);                                         // 0 at the centre .. 0.5

    let e = px(ip);                                         // this pixel
    let h = px(ip + vec2<i32>(s.x, 0));                     // its neighbour towards the corner, sideways
    let v = px(ip + vec2<i32>(0, s.y));                     // and up or down
    let d = px(ip + s);                                     // the pixel across the corner
    var colour = e;

    // The corner belongs to a diagonal when the two neighbours are alike, this pixel is unlike
    // them, and the line they form really goes on: at least one of them has its own neighbour
    // of the same colour further along, or the pixel across the corner is of their colour too.
    // That keeps single dots, checkerboards and dithering as they are.
    if (alike(h, v) && !alike(e, h) && !alike(e, v)) {
        let h2 = px(ip + vec2<i32>(s.x, -s.y));             // beyond h, away from the corner
        let v2 = px(ip + vec2<i32>(-s.x, s.y));
        let hh = px(ip + vec2<i32>(2 * s.x, 0));
        let vv = px(ip + vec2<i32>(0, 2 * s.y));
        let shallow_h = alike(v2, e) && alike(hh, h);       // a flat line going sideways
        let shallow_v = alike(h2, e) && alike(vv, v);       // a steep line
        let goes_on = alike(d, h) || !alike(h2, h) || !alike(v2, v);
        if (goes_on && !alike(e, d)) {
            // The cut: a line through the pixel. A 45 degree corner takes the triangle beyond
            // q.x + q.y = 0.5; a flatter line takes less on one side, so long slopes come out
            // even.
            var edge = q.x + q.y - 0.5;
            if (shallow_h && !shallow_v) {
                edge = 0.5 * q.x + q.y - 0.5;
            } else if (shallow_v && !shallow_h) {
                edge = q.x + 0.5 * q.y - 0.5;
            }
            let soft = 0.5 / max(c.misc.x, 1.0);            // half an output pixel
            let w = smoothstep(-soft, soft, edge);
            colour = mix(e, mix(h, v, 0.5), w);
        }
    }
    return vec4<f32>(mix(c.clear_opacity.rgb, colour, c.clear_opacity.a), 1.0);
}
