// A model of very many triangles in a portrait (renderer_dots.cpp): they are drawn once, into dots - four to a pixel - and each dot keeps its normal, its depth and what it is made of. The lamps then light the dots and
// need no triangle any more. The formulas are those of PSMany (in motion) and PSLit (at rest), for what has no map of its relief, is no skin, eye, hair or cloth, and does not glow.
#include "many.hlsl"

cbuffer Dots : BLOCK(3) {
    row_major float4x4 back;    // from the picture to the world
    float4 dots_size;           // the picture, in pixels
};
BOUND Texture2DMS<uint4, 4> dots SLOT(7);

struct Dot { float3 n, at, albedo; float rough, metal, occlusion, side; };

uint2 octant(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    const float2 o = n.z >= 0 ? n.xy : (1 - abs(n.yx)) * (n.xy >= 0 ? 1 : -1);
    return uint2(round(saturate(o * .5 + .5) * 65535));
}
float3 from_octant(uint2 u) {
    const float2 o = u / 65535. * 2 - 1;
    float3 n = float3(o, 1 - abs(o.x) - abs(o.y));
    if (n.z < 0) n.xy = (1 - abs(n.yx)) * (n.xy >= 0 ? 1 : -1);
    return normalize(n);
}

uint4 PSDot(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float3 albedo = baseColor.rgb;
    if (maps & MAP_COLOR) albedo *= look(baseMap, i.uv).rgb;
    const float3 n = normalize(i.normal) * (front ? 1 : -1);
    float rough = roughness, metal = metallic, occlusion = 1;
    if (maps & MAP_ORM) { const float3 orm = look(ormMap, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) occlusion = look(aoMap, i.uv).r;
    const float3 bend = max(abs(ddx(n)), abs(ddy(n)));
    rough = min(max(rough, 0.0525) + max(bend.x, max(bend.y, bend.z)), 1);
    const uint2 o = octant(n);
    const uint3 c = uint3(round(sqrt(saturate(albedo)) * 1023));
    return uint4(o.x | o.y << 16, asuint(i.clip.z), c.r | c.g << 10 | c.b << 20,
                 1 | (front ? 2 : 0) | (uint)round(saturate(occlusion) * 1023) << 2 | (uint)round(saturate(metal) * 255) << 12 | (uint)round(rough * 4095) << 20);
}

Dot dot_of(uint4 d, float2 pixel) {   // pixel: its middle; the depth was taken there
    Dot o;
    o.n = from_octant(uint2(d.x & 0xffff, d.x >> 16));
    const float4 at = mul(float4(pixel.x / dots_size.x * 2 - 1, 1 - pixel.y / dots_size.y * 2, asfloat(d.y), 1), back);
    o.at = at.xyz;
    const float3 c = uint3(d.z & 1023, d.z >> 10 & 1023, d.z >> 20 & 1023) / 1023.;
    o.albedo = c * c;
    o.side = d.w & 2 ? 1 : -1;
    o.occlusion = (d.w >> 2 & 1023) / 1023.;
    o.metal = (d.w >> 12 & 255) / 255.;
    o.rough = (d.w >> 20) / 4095.;
    return o;
}
float3 dot_lit(Dot d, float3 way, float a2, float nl, float shine) {   // what a lamp gives, without its strength
    const float3 h = normalize(way + viewDir), f0 = lerp(0.04, d.albedo, d.metal);
    const float nv = saturate(dot(d.n, viewDir)), nh = saturate(dot(d.n, h)), vh = saturate(dot(viewDir, h)), q = nh * nh * (a2 - 1) + 1, D = a2 / (PI * q * q);
    const float V = 0.5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-6), fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
    return nl * lerp(1, d.occlusion, .6) * (d.albedo * (1 - d.metal) / PI + D * V * (f0 * (1 - fresnel) + fresnel) * shine);
}

// In motion all lamps in one go. The four dots of a pixel take the places that the four pixels of a square take in looks_at(), so a pixel has seen them all by itself.
float4 PSDotsMoving(float4 clip : SV_Position, uint s : SV_SampleIndex) : SV_Target {
    const int2 pixel = int2(clip.xy);
    const uint4 packed = dots.Load(pixel, s);
    [branch] if (!(packed.w & 1)) return 0;
    const Dot d = dot_of(packed, pixel + .5);
    const float2 own = pixel * 2 + float2(s & 1, s >> 1);
    float3 color = lerp(around.x, around.y, d.n.y * .5 + .5) * d.albedo * (1 - d.metal) * d.occlusion;
    const float fourth = d.rough * d.rough * d.rough * d.rough;
    [loop] for (int k = 0; k < (int)many.x; ++k) {
        const Panel l = panels[k];
        const float nl = dot(d.n, l.way);
        [branch] if (l.rest <= 0 || nl <= 0) continue;
        color += l.power * l.rest * l.colour * seen_from(l, d.at, d.n, own, 6) * dot_lit(d, l.way, fourth + l.blunt, nl, l.shine);
    }
    return float4(color, 1);
}

// At rest one lamp, or the light from everywhere, in its colour and with its share (lineColor), the four dots of a pixel together.
float4 PSDotsStill(float4 clip : SV_Position) : SV_Target {
    float4 sum = 0;
    [loop] for (int s = 0; s < 4; ++s) {
        const uint4 packed = dots.Load(int2(clip.xy), s);
        [branch] if (!(packed.w & 1)) continue;
        const Dot d = dot_of(packed, clip.xy);
        const float nl = saturate(dot(d.n, keyDir));
        float3 color = lerp(floorFill, sky, d.n.y * .5 + .5) * d.albedo * (1 - d.metal) * d.occlusion;
        [branch] if (keyIrradiance * nl > 0) color += keyIrradiance * keyShadow(mul(float4(d.at + d.n * d.side * normalBias, 1), lightViewProj)) * dot_lit(d, keyDir, d.rough * d.rough * d.rough * d.rough + gather.z, nl, gather.w);
        sum += float4(max(color, 0), 1);
    }
    return sum / 4 * lineColor;
}

// The places alone, for the shadow maps.
float4 VSPlace(float3 pos : POSITION) : SV_Position { return mul(float4(place(bones[boneBase], float4(pos, 1)), 1), viewProj); }
