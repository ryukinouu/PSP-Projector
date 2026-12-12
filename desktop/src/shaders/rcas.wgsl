// "Upscaled", second pass: RCAS of AMD FidelityFX Super Resolution 1, which sharpens what EASU
// left soft. This is FsrRcasF of AMD's ffx_fsr1.h (pc/res) written out in WGSL, step for step
// and with the same arithmetic. Two things Direct3D does by itself are spelled out, so that
// every system gives the Windows app's picture: a pixel beyond the picture's edge reads as
// black, and where a division by zero meets a zero (a neighbourhood all black or all white),
// the limit that came out of it does not count.
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

struct C {
    con: vec4<f32>,             // the sharpness (FsrRcasCon), 0, 0, 0
    clear_opacity: vec4<f32>,   // what is behind the picture, and its opacity
    origin: vec4<f32>,          // where the picture starts in the target, pixels
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var t0: texture_2d<f32>;

// This is set at the limit of providing unnatural results for sharpening (FSR_RCAS_LIMIT).
const LIMIT: f32 = 0.25 - (1.0 / 16.0);

// APrxMedRcpF1 of ffx_a.h: a quick 1/a, a little better than the quickest.
fn prx_med_rcp(a: f32) -> f32 {
    let b = bitcast<f32>(0x7ef19fffu - bitcast<u32>(a));
    return b * (-b * a + 2.0);
}

fn load(p: vec2<i32>) -> vec3<f32> {
    let size = vec2<i32>(textureDimensions(t0));
    if (p.x < 0 || p.y < 0 || p.x >= size.x || p.y >= size.y) {
        return vec3<f32>(0.0);
    }
    return textureLoad(t0, p, 0).rgb;
}

// The limiter of one channel: max(-hitMin, hitMax) of FsrRcasF, where
//   hitMin = min(mn4, e) / (4 mx4)   and   hitMax = (1 - max(mx4, e)) / (4 mn4 - 4).
// With mx4 = 0 the first is 0 times infinity, with mn4 = 1 the second: not a number, which
// Direct3D's max() passes over for the other one.
fn lobe_of(mn4: f32, mx4: f32, e: f32) -> f32 {
    let no_min = mx4 <= 0.0;
    let no_max = mn4 >= 1.0;
    let hit_min = min(mn4, e) * (1.0 / select(4.0 * mx4, 1.0, no_min));
    let hit_max = (1.0 - max(mx4, e)) * (1.0 / select(4.0 * mn4 - 4.0, 1.0, no_max));
    return select(select(max(-hit_min, hit_max), hit_max, no_min), -hit_min, no_max);
}

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    // Integer pixel position in the picture.
    let sp = vec2<i32>(vec2<u32>(i.pos.xy - c.origin.xy));
    // Algorithm uses minimal 3x3 pixel neighborhood.
    //    b
    //  d e f
    //    h
    let b = load(sp + vec2<i32>(0, -1));
    let d = load(sp + vec2<i32>(-1, 0));
    let e = load(sp);
    let f = load(sp + vec2<i32>(1, 0));
    let h = load(sp + vec2<i32>(0, 1));
    // Min and max of ring.
    let mn4 = min(min(b, min(d, f)), h);
    let mx4 = max(max(b, max(d, f)), h);
    // Limiters.
    let lobeR = lobe_of(mn4.r, mx4.r, e.r);
    let lobeG = lobe_of(mn4.g, mx4.g, e.g);
    let lobeB = lobe_of(mn4.b, mx4.b, e.b);
    let lobe = max(-LIMIT, min(max(lobeR, max(lobeG, lobeB)), 0.0)) * c.con.x;
    // Resolve, which needs the medium precision rcp approximation to avoid visible tonality
    // changes.
    let rcpL = prx_med_rcp(4.0 * lobe + 1.0);
    let pix = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;
    return vec4<f32>(mix(c.clear_opacity.rgb, clamp(pix, vec3<f32>(0.0), vec3<f32>(1.0)), c.clear_opacity.a), 1.0);
}
