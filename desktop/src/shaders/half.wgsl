// A picture at half its size, every pixel the mean of 2 x 2: the next mip level of the
// brightness, which Direct3D makes by itself in the Windows app (GenerateMips).
//
// The mean is worked out in whole numbers and a mean that ends in a half goes up, so every
// graphics card makes the same smaller copies. That is what Windows' software renderer does
// too; a graphics card's own driver may round such a half either way.

@group(0) @binding(3) var t0: texture_2d<f32>;

@fragment
fn fs_main(i: VsOut) -> @location(0) vec4<f32> {
    let at = vec2<i32>(i.pos.xy) * 2;
    var sum = 0u;
    for (var k = 0; k < 4; k++) {
        sum += u32(textureLoad(t0, at + vec2<i32>(k & 1, k >> 1), 0).r * 255.0 + 0.5);
    }
    return vec4<f32>(f32((sum + 2u) / 4u) / 255.0);
}
