// Relief of a surface for each pixel, without a triangle more: where the camera looks along a body, a scale hides the next one and shades it. The method, the names and the numbers are those of UzEngine
// (docs/engine/12-rendering/39-surface-relief.md, runtime/shaders/runtime/material/relief.hlsli), so a depth that is good here is good there: height 1 is the surface itself, lower goes in, `depth` is the way from
// 1 to 0 in centimetres. It needs no tangents, the way over the picture comes from the slopes of place and UV on the screen; a mirrored half is no special case. Places come in metres and are centimetres in here.
#ifndef RELIEF_HLSLI
#define RELIEF_HLSLI
BOUND Texture2D heightMap SLOT(19);
BOUND Texture2D reliefBacks SLOT(27);             // the depth of the nearest back faces of all that has relief, drawn before it with the same camera (Renderer::draw_backs)
static const float RELIEF_EDGE = .45;             // only what is seen flatter than this can be cut away: a fin that is thinner than the relief is deep stays whole
static const float RELIEF_SLOPE = 1. / 16;        // a flatter look than this is not followed, or one step would be a whole scale
static const float RELIEF_SOFT = .01;             // of the depth: the least softness of a shadow
static const uint RELIEF_ROUNDS = 3, RELIEF_SHADE = 16;
static bool relieved = false;                     // the entries with relief set these; for all others they are constants and cost nothing
static float2 uv_dx, uv_dy, uv_flat;              // the slopes before the relief moved the UV: behind a scale the moved one jumps
static float3 relief_normal, relief_u, relief_v;                 // how U and V grow along the surface, for each centimetre
static float2 relief_uv, relief_size;
static float relief_under, relief_lod, relief_deep;

float4 look(Texture2D t, float2 uv) { if (relieved) return t.SampleGrad(aniso, uv, uv_dx, uv_dy); return t.Sample(aniso, uv); }
float2 along_x(float2 uv) { if (relieved) return uv_dx; return ddx(uv); }
float2 along_y(float2 uv) { if (relieved) return uv_dy; return ddy(uv); }
float2 uv_of_mesh(float2 uv) { if (relieved) return uv_flat; return uv; }

float relief_depth(float2 uv, float lod) { return (1 - saturate(heightMap.SampleLevel(aniso, uv, lod)[reliefOf.x & 3])) * relief_deep; }

// How far the look goes from there through the body until it comes out of its back, in centimetres; below 0: nothing says that it comes out. The bend of the surface alone cannot tell it: over a fold
// the smoothed normal turns away at once, and a hollow body would be open there.
float relief_through(float3 at, float3 v, float2 pixel) {
    const int3 p = int3(pixel, 0);
    float back = reliefBacks.Load(p).x, wide = .05;
    if (back >= 1) {      // a pixel that the outline only touches: its middle lies beside the body
        back = min(min(reliefBacks.Load(p, int2(1, 0)).x, reliefBacks.Load(p, int2(-1, 0)).x), min(reliefBacks.Load(p, int2(0, 1)).x, reliefBacks.Load(p, int2(0, -1)).x));
        wide = 1;
    }
    if (back <= 0 || back >= 1) return -1;
    const float4 from = mul(float4(at, 1), viewProj), to = mul(float4(-v, 0), viewProj);
    const float way = (back * from.w - from.z) / (to.z - back * to.w) * 100;
    return way > -wide * relief_deep ? max(way, 1e-3) : -1;
}
// Whether the outline of the body lies no further from here than `reach` pixels: there is no back there. Only so near may a look leave: a normal that is smoothed over the rim of a plate says "outline"
// in the middle of the body too. `place` is this pixel in the picture (-1 to 1), `pixel` how far the next one is.
bool relief_outline(float2 screen, float reach, float2 place, float2 pixel) {
    static const float2 ways[8] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {.7071, .7071}, {-.7071, .7071}, {.7071, -.7071}, {-.7071, -.7071}};
    bool found = false;
    [unroll] for (uint i = 0; i < 8; ++i) {
        const float2 by = round(ways[i] * max(reach, 1));
        found = found || (all(abs(place + by * pixel) < 1) && reliefBacks.Load(int3(screen + by, 0)).x >= 1);      // beside the picture nothing is known
    }
    return found;
}

// Where the look from `v` meets the relief. false: it leaves the body again before it meets anything, and the pixel belongs to what lies behind.
bool relief_met(float3 at, float3 normal, float3 v, float2 screen, inout float2 uv) {
    const float3 x = ddx(at) * 100, y = ddy(at) * 100, nx = ddx(normal), ny = ddy(normal);
    uv_dx = ddx(uv); uv_dy = ddy(uv); uv_flat = uv;
    const float4 seen = mul(float4(at, 1), viewProj);
    const float2 place = seen.xy / seen.w, next = float2(ddx(place.x), ddy(place.y));
    relief_lod = heightMap.CalculateLevelOfDetail(aniso, uv);
    relief_uv = uv; relief_under = 0; relief_u = relief_v = 0; relief_size = 1; relief_normal = normal;
    const float pixel = min(length(x), length(y));
    relief_deep = relief.x * saturate(relief.x / max(pixel, 1e-6) - 1);      // gone when it is no deeper than a pixel is wide
    const float3 r1 = cross(y, normal), r2 = cross(normal, x);
    const float det = dot(x, r1);
    if (relief_deep <= 0 || abs(det) < 1e-12) return true;
    relief_u = (r1 * uv_dx.x + r2 * uv_dy.x) / det;
    relief_v = (r1 * uv_dx.y + r2 * uv_dy.y) / det;
    const float facing = dot(normal, v), slope = max(facing, RELIEF_SLOPE);
    const float3 aside = v - normal * facing;
    const float2 run = -float2(dot(v, relief_u), dot(v, relief_v));
    // The surface along the look: a round body falls away under it, and the look comes out again where the back of the body is. Where it does not, the bend that is measured here counts only as far as
    // the look still reaches the bottom of the relief.
    const float through = relief_through(at, v, screen);
    const bool leaves = through > 0 && facing < RELIEF_EDGE && through * slope < 4 * relief_deep && relief_outline(screen, relief_deep / pixel, place, next);
    const float bend = leaves ? 2 * slope / through : min(dot(nx * dot(aside, r1) + ny * dot(aside, r2), aside) / det, slope * slope / (2 * relief_deep));
    const float end = leaves ? through : 2 * relief_deep / (slope + sqrt(max(slope * slope - 2 * bend * relief_deep, 0)));
    uint width, height, levels;
    heightMap.GetDimensions(0, width, height, levels);
    relief_size = float2(width, height) * exp2(-relief_lod);
    const float texels = length(run * relief_size) * end, steps = clamp(ceil(texels), relief.y, relief.z), lod = relief_lod + max(log2(max(texels / steps, 1e-6)), 0);
    float t0 = 0, t1 = end, f0 = -relief_depth(uv, lod), f1 = 0;
    bool met = false;
    [loop] for (float i = 1; i <= steps; ++i) {
        t1 = end * i / steps;
        f1 = t1 * (slope - .5 * bend * t1) - relief_depth(uv + run * t1, lod);
        if (f1 >= 0) { met = true; break; }
        t0 = t1; f0 = f1;
    }
    if (!met) {
        if (leaves) return false;
        f1 = 0;
    }
    [unroll] for (uint r = 0; r < RELIEF_ROUNDS; ++r) {
        const float t = lerp(t0, t1, saturate(f0 / min(f0 - f1, -1e-6))), f = t * (slope - .5 * bend * t) - relief_depth(uv + run * t, relief_lod);
        if (f >= 0) { t1 = t; f1 = f; } else { t0 = t; f0 = f; }
    }
    const float t = lerp(t0, t1, saturate(f0 / min(f0 - f1, -1e-6)));
    uv += run * t;
    relief_uv = uv;
    relief_under = t * (slope - .5 * bend * t);
    return !(reliefOf.x & 4) || all(uv == saturate(uv));
}
// How much of a lamp there reaches the place that was met: 1 all of it.
float relief_lit(float3 way) {
    if (!relieved) return 1;
    const float facing = dot(relief_normal, way), under = min(relief_under, relief_depth(relief_uv, relief_lod));      // on a steep wall the place that was met lies a hair inside it, and would shade itself
    [branch] if (facing <= 0 || under <= 0 || relief.w <= 0) return 1;
    const float2 run = float2(dot(way, relief_u), dot(way, relief_v)) * (under / max(facing, RELIEF_SLOPE));
    const float texels = length(run * relief_size), square = 1. / (RELIEF_SHADE * RELIEF_SHADE);
    float dark = 0;
    [loop] for (uint k = 1; k < RELIEF_SHADE; ++k) {      // close together near the place, where the edge of a scale throws its own shadow
        const float part = k * k * square, wide = (2. * k - 1) * square;
        const float over = under * (1 - part) - relief_depth(relief_uv + run * part, relief_lod + max(log2(max(texels * wide, 1e-6)), 0));
        dark = max(dark, over / max(under * wide, max(RELIEF_SOFT * relief_deep, 1e-6)));
    }
    return 1 - saturate(dark) * relief.w;
}
#endif
