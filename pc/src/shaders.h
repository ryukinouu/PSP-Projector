/*
 * The shaders of the Direct3D picture (gfx.cpp), compiled when the app
 * first needs them.
 *
 * Everything works on the picture as the PSP sent it: 480 x 272 (or half
 * that), in gamma space, one texel a pixel.
 */
#pragma once

namespace ppj {
namespace hlsl {

/* A triangle that covers the viewport; uv runs 0..1 across it. */
const char kCommon[] = R"(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut vs_main(uint id : SV_VertexID)
{
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

SamplerState lin : register(s0);
SamplerState pnt : register(s1);

float max3(float3 v) { return max(v.x, max(v.y, v.z)); }
)";

/*
 * Plain enlargement, as the app always did it. "Sharp": every pixel is first
 * multiplied by a whole number k without blending, and only the last
 * fraction is smoothed; in one pass that is a bilinear lookup whose position
 * moves only near a pixel's edge. Also the last pass of every other filter
 * (k = 1 is plain bilinear).
 */
const char kScale[] = R"(
cbuffer C : register(b0)
{
    float4 src_size;        /* w, h, 1/w, 1/h                               */
    float4 clear_opacity;   /* what is behind the picture, and its opacity  */
    float4 misc;            /* k, 0, 0, 0                                   */
};
Texture2D t0 : register(t0);

float4 ps_main(VSOut i) : SV_Target
{
    float k = max(misc.x, 1.0);
    float2 texel = i.uv * src_size.xy;
    float2 base = floor(texel);
    float2 f = texel - base - 0.5;
    float region = 0.5 - 0.5 / k;
    f = (f - clamp(f, -region, region)) * k + 0.5;
    float3 c = t0.SampleLevel(lin, (base + f) * src_size.zw, 0).rgb;
    return float4(lerp(clear_opacity.rgb, c, clear_opacity.a), 1);
}
)";

/*
 * "Upscaled": AMD FidelityFX Super Resolution 1 (MIT licence, see
 * res/ffx-license.txt). EASU enlarges along the edges it finds, RCAS
 * sharpens what that left soft. Their code is AMD's own, unchanged
 * (ffx_a.h, ffx_fsr1.h).
 */
const char kEasu[] = R"(
#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

cbuffer C : register(b0)
{
    AU4 con0;
    AU4 con1;
    AU4 con2;
    AU4 con3;
};
Texture2D t0 : register(t0);

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return t0.GatherRed(lin, p, int2(0, 0)); }
AF4 FsrEasuGF(AF2 p) { return t0.GatherGreen(lin, p, int2(0, 0)); }
AF4 FsrEasuBF(AF2 p) { return t0.GatherBlue(lin, p, int2(0, 0)); }
#include "ffx_fsr1.h"

float4 ps_main(VSOut i) : SV_Target
{
    AF3 c;
    FsrEasuF(c, AU2(i.pos.xy), con0, con1, con2, con3);
    return float4(c, 1);
}
)";

const char kRcas[] = R"(
#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

cbuffer C : register(b0)
{
    AU4 con;
    float4 clear_opacity;
    float4 origin;          /* where the picture starts in the target, pixels */
};
Texture2D t0 : register(t0);

#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return t0.Load(int3(p, 0)); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "ffx_fsr1.h"

float4 ps_main(VSOut i) : SV_Target
{
    AF3 c;
    FsrRcasF(c.r, c.g, c.b, AU2(i.pos.xy - origin.xy), con);
    return float4(lerp(clear_opacity.rgb, saturate(c), clear_opacity.a), 1);
}
)";

/*
 * "Pixel art": for pictures drawn pixel by pixel. Each pixel of the PSP's
 * picture becomes a block, and where two neighbouring blocks of one colour
 * meet across a corner, the corner between them is cut along the diagonal
 * instead of being left as a stair (the idea of the EPX / Scale2x family,
 * worked out for any size: the cut is a straight line through the pixel, so
 * it stays sharp at every enlargement). Pixels that take part in no such
 * diagonal are left exactly as they are.
 */
const char kPixelArt[] = R"(
cbuffer C : register(b0)
{
    float4 src_size;        /* w, h, 1/w, 1/h                               */
    float4 clear_opacity;
    float4 misc;            /* output pixels for one source pixel, 0, 0, 0  */
};
Texture2D t0 : register(t0);

float3 px(int2 p)
{
    return t0.Load(int3(clamp(p, int2(0, 0), int2(src_size.xy) - 1), 0)).rgb;
}

/* How alike two colours look: 0 = the same. Weighted like the eye (YCbCr). */
float diff(float3 a, float3 b)
{
    float3 d = a - b;
    float y = dot(d, float3(0.299, 0.587, 0.114));
    float u = dot(d, float3(-0.169, -0.331, 0.5));
    float v = dot(d, float3(0.5, -0.419, -0.081));
    return abs(y) + 0.5 * abs(u) + 0.5 * abs(v);
}
bool alike(float3 a, float3 b) { return diff(a, b) < 0.06; }

float4 ps_main(VSOut i) : SV_Target
{
    float2 texel = i.uv * src_size.xy;
    int2 ip = int2(floor(texel));
    float2 f = texel - ip - 0.5;                /* -0.5 .. 0.5 inside the pixel */
    int2 s = int2(f.x < 0 ? -1 : 1, f.y < 0 ? -1 : 1);    /* the corner's side  */
    float2 q = abs(f);                          /* 0 at the centre .. 0.5       */

    float3 e = px(ip);                          /* this pixel                   */
    float3 h = px(ip + int2(s.x, 0));           /* its neighbour towards the corner, sideways */
    float3 v = px(ip + int2(0, s.y));           /* and up or down               */
    float3 d = px(ip + s);                      /* the pixel across the corner  */
    float3 c = e;

    /*
     * The corner belongs to a diagonal when the two neighbours are alike,
     * this pixel is unlike them, and the line they form really goes on: at
     * least one of them has its own neighbour of the same colour further
     * along, or the pixel across the corner is of their colour too. That
     * keeps single dots, checkerboards and dithering as they are.
     */
    if (alike(h, v) && !alike(e, h) && !alike(e, v)) {
        float3 h2 = px(ip + int2(s.x, -s.y));   /* beyond h, away from the corner */
        float3 v2 = px(ip + int2(-s.x, s.y));
        float3 hh = px(ip + int2(2 * s.x, 0));
        float3 vv = px(ip + int2(0, 2 * s.y));
        bool shallow_h = alike(v2, e) && alike(hh, h);     /* a flat line going sideways */
        bool shallow_v = alike(h2, e) && alike(vv, v);     /* a steep line               */
        bool goes_on = alike(d, h) || !alike(h2, h) || !alike(v2, v);
        if (goes_on && !alike(e, d)) {
            /* The cut: a line through the pixel. A 45 degree corner takes
               the triangle beyond q.x + q.y = 0.5; a flatter line takes less
               on one side, so long slopes come out even. */
            float edge = q.x + q.y - 0.5;
            if (shallow_h && !shallow_v)
                edge = 0.5 * q.x + q.y - 0.5;
            else if (shallow_v && !shallow_h)
                edge = q.x + 0.5 * q.y - 0.5;
            float soft = 0.5 / max(misc.x, 1.0);            /* half an output pixel */
            float w = smoothstep(-soft, soft, edge);
            c = lerp(e, lerp(h, v, 0.5), w);
        }
    }
    return float4(lerp(clear_opacity.rgb, c, clear_opacity.a), 1);
}
)";

/* ---- frame generation ------------------------------------------------------------ */

/* The brightness of a frame; its smaller copies are the texture's mip levels. */
const char kLuma[] = R"(
Texture2D t0 : register(t0);

float4 ps_main(VSOut i) : SV_Target
{
    return dot(t0.SampleLevel(pnt, i.uv, 0).rgb, float3(0.299, 0.587, 0.114)).xxxx;
}
)";

/*
 * Where did everything move between frame A and frame B? Answered for a
 * grid of points (one every 4 pixels of a level), from the smallest copy of
 * the frames to the full one: each level starts from twice the answer of the
 * level before and looks a little around it. The motion v of a point is
 * measured at the picture half way between the frames: what is at p there
 * was at p - v/2 in A and is at p + v/2 in B. So every point of the in-between
 * picture has its motion, with no holes.
 *
 * RADIUS is the search around the prediction, in pixels of the level.
 */
const char kMotion[] = R"(
cbuffer C : register(b0)
{
    float4 lvl;             /* the level's w, h, 1/w, 1/h                   */
    float4 prm;             /* mip level, has a coarser answer, weight of
                               the distance from the prediction, weight of
                               the motion's size                            */
};
Texture2D luma_a : register(t0);
Texture2D luma_b : register(t1);
Texture2D coarse : register(t2);

/* How unlike the 8 x 8 pixels around c are, along motion v: 16 lookups,
   each the mean of 2 x 2 pixels. */
float cost(float2 c, float2 v)
{
    float s = 0;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            float2 p = c + (float2(x, y) - 1.5) * 2.0;
            float a = luma_a.SampleLevel(lin, (p - 0.5 * v) * lvl.zw, prm.x).r;
            float b = luma_b.SampleLevel(lin, (p + 0.5 * v) * lvl.zw, prm.x).r;
            s += abs(a - b);
        }
    }
    return s;
}

float4 ps_main(VSOut i) : SV_Target
{
    float2 c = i.uv * lvl.xy;
    float2 v0 = float2(0, 0);
    if (prm.y > 0.5)
        v0 = 2.0 * coarse.SampleLevel(lin, i.uv, 0).rg;

    float best = 1e9;
    float2 bv = v0;
    for (int dy = -RADIUS; dy <= RADIUS; dy++) {
        for (int dx = -RADIUS; dx <= RADIUS; dx++) {
            float2 v = v0 + float2(dx, dy);
            float e = cost(c, v) + prm.z * (abs(dx) + abs(dy)) + prm.w * (abs(v.x) + abs(v.y));
            if (e < best) {
                best = e;
                bv = v;
            }
        }
    }
    /* Standing still is always worth a look: backgrounds behind moving things. */
    float e0 = cost(c, float2(0, 0));
    if (e0 <= best) {
        best = e0;
        bv = float2(0, 0);
    }
    return float4(bv, best, 0);
}
)";

/* A point whose motion is unlike all around it takes the most typical motion
   of its neighbourhood (a vector median). */
const char kMotionSmooth[] = R"(
cbuffer C : register(b0)
{
    float4 fld;             /* the grid's w, h, 1/w, 1/h                    */
};
Texture2D t0 : register(t0);

float4 ps_main(VSOut i) : SV_Target
{
    int2 ip = int2(i.pos.xy);
    int2 hi = int2(fld.xy) - 1;
    float2 v[9];
    int n = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            v[n++] = t0.Load(int3(clamp(ip + int2(dx, dy), int2(0, 0), hi), 0)).rg;

    float best = 1e9;
    float2 bv = v[4];
    for (int a = 0; a < 9; a++) {
        float s = 0;
        for (int b = 0; b < 9; b++)
            s += length(v[a] - v[b]);
        if (s < best) {
            best = s;
            bv = v[a];
        }
    }
    return float4(bv, 0, 0);
}
)";

/*
 * For how many frames in a row each pixel has kept its colour (255 at most).
 * A status display stays as it is while the game moves behind it; a pixel of
 * something that moves can keep its colour from one frame to the next by
 * chance (a plain area passing by), but hardly three times in a row.
 */
const char kStill[] = R"(
cbuffer C : register(b0)
{
    float4 prm;             /* "the same" below this                        */
};
Texture2D frame_a : register(t0);
Texture2D frame_b : register(t1);
Texture2D before : register(t2);

float4 ps_main(VSOut i) : SV_Target
{
    float3 a = frame_a.SampleLevel(pnt, i.uv, 0).rgb;
    float3 b = frame_b.SampleLevel(pnt, i.uv, 0).rgb;
    if (max3(abs(a - b)) >= prm.x)
        return float4(0, 0, 0, 0);
    return min(before.SampleLevel(pnt, i.uv, 0).r + 1.0 / 255.0, 1.0).xxxx;
}
)";

/*
 * The picture a part t of the way from frame A to frame B. Each pixel is
 * fetched from both frames along its motion and mixed. Where the two do not
 * agree (something appeared or vanished there, or the motion was not found),
 * it shows the nearer frame as it is rather than a mix of two things. What
 * has kept its colour for some frames (a status display over a moving
 * background) is copied, whatever moves around it.
 */
const char kBetween[] = R"(
cbuffer C : register(b0)
{
    float4 src_size;        /* w, h, 1/w, 1/h                               */
    float4 prm;             /* t, still for this many frames (/255) counts
                               as not moving, agree below this, disagree
                               above this                                   */
};
Texture2D frame_a : register(t0);
Texture2D frame_b : register(t1);
Texture2D motion : register(t2);
Texture2D still : register(t3);

float4 ps_main(VSOut i) : SV_Target
{
    float t = prm.x;
    float3 a0 = frame_a.SampleLevel(pnt, i.uv, 0).rgb;
    float3 b0 = frame_b.SampleLevel(pnt, i.uv, 0).rgb;
    if (still.SampleLevel(pnt, i.uv, 0).r >= prm.y)
        return float4(b0, 1);

    float2 v = motion.SampleLevel(lin, i.uv, 0).rg * src_size.zw;
    float3 a = frame_a.SampleLevel(lin, i.uv - t * v, 0).rgb;
    float3 b = frame_b.SampleLevel(lin, i.uv + (1.0 - t) * v, 0).rgb;
    float3 moved = lerp(a, b, t);
    float3 nearer = t < 0.5 ? a0 : b0;
    float apart = smoothstep(prm.z, prm.w, max3(abs(a - b)));
    return float4(lerp(moved, nearer, apart), 1);
}
)";

}  // namespace hlsl
}  // namespace ppj
