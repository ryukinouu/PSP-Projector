// "Upscaled", first pass: EASU of AMD FidelityFX Super Resolution 1, which enlarges along the
// edges it finds. This is FsrEasuF of AMD's ffx_fsr1.h (pc/res, which the Windows app compiles
// as it is) written out in WGSL, step for step and with the same arithmetic. The one change:
// the twelve pixels around a point are fetched one by one with textureLoad where AMD's code
// gathers them four at a time, because not every system this runs on can gather; they are the
// same twelve.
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
    con0: vec4<f32>,            // FsrEasuCon's first: input / output size, and the offset
    src_size: vec4<f32>,        // w, h, 1/w, 1/h
}
@group(0) @binding(0) var<uniform> c: C;
@group(0) @binding(3) var t0: texture_2d<f32>;

// APrxLoRcpF1 and APrxLoRsqF1 of ffx_a.h: quick 1/a and 1/sqrt(a).
fn prx_lo_rcp(a: f32) -> f32 {
    return bitcast<f32>(0x7ef07ebbu - bitcast<u32>(a));
}

fn prx_lo_rsq(a: f32) -> f32 {
    return bitcast<f32>(0x5f347d74u - (bitcast<u32>(a) >> 1u));
}

// A pixel of the frame; beyond its edge, the pixel at the edge (as a gather with a clamping
// sampler gives).
fn tap(p: vec2<i32>) -> vec3<f32> {
    return textureLoad(t0, clamp(p, vec2<i32>(0), vec2<i32>(c.src_size.xy) - vec2<i32>(1)), 0).rgb;
}

// Simplest multi-channel approximate luma possible (luma times 2).
fn luma2(p: vec3<f32>) -> f32 {
    return p.b * 0.5 + (p.r * 0.5 + p.g);
}

struct Tap {
    colour: vec3<f32>,
    weight: f32,
}

// Filtering for a given tap for the scalar (FsrEasuTapF).
fn easu_tap(acc: Tap, off: vec2<f32>, dir: vec2<f32>, len: vec2<f32>, lob: f32, clp: f32, colour: vec3<f32>) -> Tap {
    // Rotate offset by direction.
    var v: vec2<f32>;
    v.x = (off.x * (dir.x)) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    // Anisotropy.
    v *= len;
    // Compute distance^2.
    var d2 = v.x * v.x + v.y * v.y;
    // Limit to the window as at corner, 2 taps can easily be outside.
    d2 = min(d2, clp);
    // Approximation of lancos2 without sin() or rcp(), or sqrt() to get x.
    //  (25/16 * (2/5 * x^2 - 1)^2 - (25/16 - 1)) * (1/4 * x^2 - 1)^2
    var wB = (2.0 / 5.0) * d2 + (-1.0);
    var wA = lob * d2 + (-1.0);
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB + (-(25.0 / 16.0 - 1.0));
    let w = wB * wA;
    // Do weighted average.
    return Tap(acc.colour + colour * w, acc.weight + w);
}

struct Set {
    dir: vec2<f32>,
    len: f32,
}

// Accumulate direction and length (FsrEasuSetF); `w` is the bilinear weight of this one of the
// four pixels nearest the point.
fn easu_set(acc: Set, w: f32, lA: f32, lB: f32, lC: f32, lD: f32, lE: f32) -> Set {
    var dir = acc.dir;
    var len = acc.len;
    // Direction is the '+' diff.
    //    a
    //  b c d
    //    e
    // Then takes magnitude from abs average of both sides of 'c'.
    // Length converts gradient reversal to 0, smoothly to non-reversal at 1, shaped, then
    // adding horz and vert terms.
    let dc = lD - lC;
    let cb = lC - lB;
    var lenX = max(abs(dc), abs(cb));
    lenX = prx_lo_rcp(lenX);
    let dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;
    // Repeat for the y axis.
    let ec = lE - lC;
    let ca = lC - lA;
    var lenY = max(abs(ec), abs(ca));
    lenY = prx_lo_rcp(lenY);
    let dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
    return Set(dir, len);
}

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    // Integer pixel position in output.
    let ip = vec2<u32>(i.pos.xy);
    // Get position of 'f'.
    var pp = vec2<f32>(ip) * c.con0.xy + c.con0.zw;
    let fp = floor(pp);
    pp -= fp;
    // 12-tap kernel.
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    let at = vec2<i32>(fp);
    let b = tap(at + vec2<i32>(0, -1));
    let cc = tap(at + vec2<i32>(1, -1));
    let e = tap(at + vec2<i32>(-1, 0));
    let f = tap(at);
    let g = tap(at + vec2<i32>(1, 0));
    let h = tap(at + vec2<i32>(2, 0));
    let ii = tap(at + vec2<i32>(-1, 1));
    let j = tap(at + vec2<i32>(0, 1));
    let k = tap(at + vec2<i32>(1, 1));
    let l = tap(at + vec2<i32>(2, 1));
    let n = tap(at + vec2<i32>(0, 2));
    let o = tap(at + vec2<i32>(1, 2));
    let bL = luma2(b);
    let cL = luma2(cc);
    let eL = luma2(e);
    let fL = luma2(f);
    let gL = luma2(g);
    let hL = luma2(h);
    let iL = luma2(ii);
    let jL = luma2(j);
    let kL = luma2(k);
    let lL = luma2(l);
    let nL = luma2(n);
    let oL = luma2(o);
    // Accumulate for bilinear interpolation.
    //  s t
    //  u v
    var found = Set(vec2<f32>(0.0), 0.0);
    found = easu_set(found, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    found = easu_set(found, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    found = easu_set(found, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    found = easu_set(found, pp.x * pp.y, gL, jL, kL, lL, oL);
    var dir = found.dir;
    var len = found.len;
    // Normalize with approximation, and cleanup close to zero.
    let dir2 = dir * dir;
    var dirR = dir2.x + dir2.y;
    let zro = dirR < (1.0 / 32768.0);
    dirR = prx_lo_rsq(dirR);
    dirR = select(dirR, 1.0, zro);
    dir.x = select(dir.x, 1.0, zro);
    dir *= vec2<f32>(dirR);
    // Transform from {0 to 2} to {0 to 1} range, and shape with square.
    len = len * 0.5;
    len *= len;
    // Stretch kernel {1.0 vert|horz, to sqrt(2.0) on diagonal}.
    let stretch = (dir.x * dir.x + dir.y * dir.y) * prx_lo_rcp(max(abs(dir.x), abs(dir.y)));
    // Anisotropic length after rotation,
    //  x := 1.0 lerp to 'stretch' on edges
    //  y := 1.0 lerp to 2x on edges
    let len2 = vec2<f32>(1.0 + (stretch - 1.0) * len, 1.0 + (-0.5) * len);
    // Based on the amount of 'edge',
    // the window shifts from +/-{sqrt(2.0) to slightly beyond 2.0}.
    let lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    // Set distance^2 clipping point to the end of the adjustable window.
    let clp = prx_lo_rcp(lob);
    // Accumulation mixed with min/max of 4 nearest.
    let min4 = min(min(f, min(g, j)), k);
    let max4 = max(max(f, max(g, j)), k);
    // Accumulation.
    var acc = Tap(vec3<f32>(0.0), 0.0);
    acc = easu_tap(acc, vec2<f32>(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    acc = easu_tap(acc, vec2<f32>(1.0, -1.0) - pp, dir, len2, lob, clp, cc);
    acc = easu_tap(acc, vec2<f32>(-1.0, 1.0) - pp, dir, len2, lob, clp, ii);
    acc = easu_tap(acc, vec2<f32>(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    acc = easu_tap(acc, vec2<f32>(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    acc = easu_tap(acc, vec2<f32>(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    acc = easu_tap(acc, vec2<f32>(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    acc = easu_tap(acc, vec2<f32>(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    acc = easu_tap(acc, vec2<f32>(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    acc = easu_tap(acc, vec2<f32>(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    acc = easu_tap(acc, vec2<f32>(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    acc = easu_tap(acc, vec2<f32>(0.0, 2.0) - pp, dir, len2, lob, clp, n);
    // Normalize and dering.
    let pix = min(max4, max(min4, acc.colour * vec3<f32>(1.0 / acc.weight)));
    return vec4<f32>(pix, 1.0);
}
