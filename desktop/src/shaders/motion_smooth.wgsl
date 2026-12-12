// Frame generation: a point whose motion is unlike all around it takes the most typical motion
// of its neighbourhood (a vector median).

struct C {
    fld: vec4<f32>,             // the grid's w, h, 1/w, 1/h
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var t0: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let ip = vec2<i32>(i.pos.xy);
    let hi = vec2<i32>(c.fld.xy) - vec2<i32>(1);
    var v: array<vec2<f32>, 9>;
    var n = 0;
    for (var dy = -1; dy <= 1; dy++) {
        for (var dx = -1; dx <= 1; dx++) {
            v[n] = textureLoad(t0, clamp(ip + vec2<i32>(dx, dy), vec2<i32>(0), hi), 0).rg;
            n++;
        }
    }

    var best = 1e9;
    var bv = v[4];
    for (var a = 0; a < 9; a++) {
        var s = 0.0;
        for (var b = 0; b < 9; b++) {
            s += length(v[a] - v[b]);
        }
        if (s < best) {
            best = s;
            bv = v[a];
        }
    }
    return vec4<f32>(bv, 0.0, 0.0);
}
