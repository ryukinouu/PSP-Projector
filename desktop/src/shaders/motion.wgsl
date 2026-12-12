// Frame generation: where did everything move between frame A and frame B? Answered for a grid
// of points (one every 4 pixels of a level), from the smallest copy of the frames to the full
// one: each level starts from twice the answer of the level before and looks a little around
// it. The motion v of a point is measured at the picture half way between the frames: what is
// at p there was at p - v/2 in A and is at p + v/2 in B. So every point of the in-between
// picture has its motion, with no holes.
//
// RADIUS is the search around the prediction, in pixels of the level (gfx.rs sets it: 3 for
// the smallest copy, 2 for the others).

struct C {
    lvl: vec4<f32>,             // the level's w, h, 1/w, 1/h
    prm: vec4<f32>,             // mip level, has a coarser answer, weight of the distance from
                                // the prediction, weight of the motion's size
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var luma_a: texture_2d<f32>;
@group(0) @binding(4) var luma_b: texture_2d<f32>;
@group(0) @binding(5) var coarse: texture_2d<f32>;

// How unlike the 8 x 8 pixels around `at` are, along motion v: 16 lookups, each the mean of
// 2 x 2 pixels.
fn cost(at: vec2<f32>, v: vec2<f32>) -> f32 {
    var s = 0.0;
    for (var y = 0; y < 4; y++) {
        for (var x = 0; x < 4; x++) {
            let p = at + (vec2<f32>(f32(x), f32(y)) - 1.5) * 2.0;
            let a = textureSampleLevel(luma_a, lin, (p - 0.5 * v) * c.lvl.zw, c.prm.x).r;
            let b = textureSampleLevel(luma_b, lin, (p + 0.5 * v) * c.lvl.zw, c.prm.x).r;
            s += abs(a - b);
        }
    }
    return s;
}

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let at = i.uv * c.lvl.xy;
    var v0 = vec2<f32>(0.0);
    if (c.prm.y > 0.5) {
        v0 = 2.0 * textureSampleLevel(coarse, lin, i.uv, 0.0).rg;
    }

    var best = 1e9;
    var bv = v0;
    for (var dy = -RADIUS; dy <= RADIUS; dy++) {
        for (var dx = -RADIUS; dx <= RADIUS; dx++) {
            let v = v0 + vec2<f32>(f32(dx), f32(dy));
            let e = cost(at, v) + c.prm.z * f32(abs(dx) + abs(dy)) + c.prm.w * (abs(v.x) + abs(v.y));
            if (e < best) {
                best = e;
                bv = v;
            }
        }
    }
    // Standing still is always worth a look: backgrounds behind moving things.
    let e0 = cost(at, vec2<f32>(0.0));
    if (e0 <= best) {
        best = e0;
        bv = vec2<f32>(0.0);
    }
    return vec4<f32>(bv, best, 0.0);
}
