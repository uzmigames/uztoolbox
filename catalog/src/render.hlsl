// The mode "render" of the catalogue (owner 2026-12-24: "pra eu ve com iluminacoa e a porra toda, sombra, etc" - so that I see it with lighting, shadows and everything): the model out of
// doors. A sun with a soft shadow; a sky whose light is stopped by what stands in its way, from 32 sides; the light that the ground throws back; the curve of AgX.
// The studio of shaders.hlsl is what the maps are judged by, and stays as it is. This one is for looking. Metres, Y up, linear light.
#include "shaders.hlsl"

static const uint SKY = 32;
cbuffer Day : register(b2) {
    float3 eye;         float sunWidth;    // the tangent of half the angle the sun is wide
    float3 sunWay;      float turn;        // to the sun; which picture of the same view this is
    float3 sunLight;    float skies;       // on a surface that faces it; how many sides of the sky are drawn so far
    float3 zenith;      float ground;      // the height of the ground
    float3 horizon;     float reach;       // half the diagonal of the model
    float3 glare;       float glarePower;  // of the sky around the sun
    float3 earth;       float ownGround;   // the colour of the ground; 1: the scene has a ground of its own, ours lies below it
    float3 openSky;     float exposure;    // what the whole sky throws on level ground
    float3 across;      float middleX;     // of the picture, as long as half of it is wide one metre before the eye; the middle of the model
    float3 upward;      float middleZ;
    float3 ahead;       float glow;        // how bright what shines by itself is
    float4 sunU, sunV, sunD, sunSpan;      // world to the place in the map; metres behind its front. Span: one over its width and height, its depth, one texel, in metres
    float4 skyU[SKY], skyV[SKY], skyD[SKY], skySpan[SKY], skyLight[SKY];
};
Texture2D<float> sunMap : register(t8);
Texture2DArray<float> skyMap : register(t9);
Texture2DMS<float4, 4> drawn : register(t10);
Texture2D<float4> averaged : register(t11);
Texture2D<float4> halo : register(t12);
SamplerState outside : register(s2);       // the nearest texel; beyond the edge nothing stands in the way

float most(float3 c) { return max(c.r, max(c.g, c.b)); }

float3 sky_at(float3 d, float blur) {      // as sky_at of renderer_day.cpp; blur: a rough surface mirrors it softly
    const float power = glarePower / (1 + glarePower * blur * blur);
    const float up = saturate(d.y) * (1 - .3 * blur) + .15 * blur;
    return lerp(horizon, zenith, up * up / (up + .15) * 1.15) + glare * (power + 1) / (glarePower + 1) * pow(saturate(dot(d, sunWay)), power);
}

// Three numbers of 0 to 1 for a pixel, new ones in every picture of the same view. The four pixels of a quad share the range out evenly, and `quad_mean` brings together what they found.
float3 chance(float2 pixel) {
    const float2 quad = floor(pixel / 2);
    const uint2 p = (uint2)pixel & 1;
    const float one = (p.x ^ p.y) * .5 + p.y * .25, two = p.x * .5 + (p.x ^ p.y) * .25;
    const float3 r = float3(dot(quad, float2(.06711056, .00583715)), dot(quad + 47, float2(.00583715, .06711056)), dot(quad + 13, float2(.0357, .0291)));
    return frac(frac(52.9829189 * frac(r)) + float3(one, two, one) + turn * float3(.6180340, .7548777, .5698403));
}
float4 quad_mean(float4 v, float2 pixel) {
    const float2 side = .5 - (float2)((uint2)pixel & 1);
    v += ddx_fine(v) * side.x;
    v += ddy_fine(v) * side.y;
    return v;
}

// How much of the sun is seen: first what is in the way and how far, then as wide a look as that makes the edge soft.
float sun_seen(float3 at, float3 flat_, float around) {
    const float facing = dot(flat_, sunWay), texel = sunSpan.w;
    if (facing <= 0) return 0;
    const float4 from = float4(at + flat_ * texel * 1.5, 1);
    const float2 uv = float2(dot(sunU, from), dot(sunV, from));
    const float deep = dot(sunD, from);
    const float2 rise = -float2(dot(sunU.xyz, flat_) / sunSpan.x, dot(sunV.xyz, flat_) / sunSpan.y) / max(facing, .1);   // of the surface itself, a metre to the side
    const float widest = clamp(sunWidth * sunSpan.z, 2 * texel, 160 * texel);
    float height = 0, found = 0;
    [loop] for (uint k = 0; k < 10; ++k) {
        float2 o;
        sincos(k * 2.3999632 + around * 2 * PI, o.y, o.x);
        o *= pow((k + .5) / 10, .8) * widest;
        const float d = sunMap.SampleLevel(outside, uv + o * sunSpan.xy, 0), h = deep - d * sunSpan.z;
        if (d < 1 && h > max(0, dot(rise, o)) + texel && h * sunWidth * 1.4 + 2 * texel >= length(o)) { height += h; ++found; }
    }
    if (found == 0) return 1;
    const float wide = max(sunWidth * height / found, 2 * texel);   // never so sharp that the texels of the map are seen
    float shut = 0;
    [loop] for (uint j = 0; j < 16; ++j) {
        float2 o;
        sincos(j * 2.3999632 + around * 2 * PI, o.y, o.x);
        o *= sqrt((j + .5) / 16) * wide;
        const float d = sunMap.SampleLevel(outside, uv + o * sunSpan.xy, 0);
        shut += d < 1 && deep - d * sunSpan.z > max(0, dot(rise, o)) + texel;
    }
    return 1 - shut / 16;
}

// Whether one side of the sky is seen, along a way that is nearly its own: the way climbs in four stretches, each six times as long as the one before, and in each it looks once
// whether something lies there. So what stands close shuts it sharply, and what is far softly, as wide as the 32nd part of the sky is.
float sky_seen(uint i, float3 at, float3 flat_, float3 u) {
    const float4 span = skySpan[i];
    const float4 from = float4(at + flat_ * span.w * 1.5, 1);
    const float2 uv = float2(dot(skyU[i], from), dot(skyV[i], from));
    const float deep = dot(skyD[i], from), stretch = pow(6, u.z);
    float2 way;
    sincos(u.x * 2 * PI, way.y, way.x);
    way *= sqrt(u.y) * .27 * span.xy;
    float low = span.w, seen = 1;
    [unroll] for (uint s = 0; s < 4; ++s) {
        const float d = skyMap.SampleLevel(outside, float3(uv + way * low * stretch, i), 0), h = deep - d * span.z;
        if (d < 1 && h >= low && (s == 3 || h < low * 6)) seen = 0;
        low *= 6;
    }
    return seen;
}

struct Seen { float3 sky; float mirror; };   // parts of the open sky: on the matt surface; where a mirror looks
Seen sky_around(float3 at, float3 flat_, float3 n, float3 r, float rough, float3 u) {
    const float tight = lerp(9, 1.5, rough);
    float3 known = 1e-5, got = 1e-5;
    float mirrorKnown = 1e-4, mirrorGot = 1e-4;
    [loop] for (uint i = 0; i < (uint)skies; ++i) {
        const float3 l = -skyD[i].xyz;
        const float nl = saturate(dot(n, l)), m = pow(saturate(dot(r, l)), tight);
        if (nl + m < .02) continue;
        const float seen = dot(flat_, l) > 0 ? sky_seen(i, at, flat_, frac(u + i * float3(.6180340, .7548777, .5698403))) : 0;
        const float3 light = skyLight[i].rgb * nl;
        known += light; got += light * seen;
        mirrorKnown += m; mirrorGot += m * seen;
    }
    Seen o;
    o.sky = got / known;
    o.mirror = mirrorGot / mirrorKnown;
    return o;
}
float3 open_sky(float3 n) {
    float3 sum = 0;
    [unroll] for (uint i = 0; i < SKY; ++i) sum += skyLight[i].rgb * saturate(dot(n, -skyD[i].xyz));
    return sum;
}

// The light the ground throws back: four ways down from the surface, and whether the sun and the sky reach the ground there. `open`: how much of its surroundings is free.
float3 thrown_back(float3 at, float3 n, float3 u, float open) {
    const float3 lit = earth * (sunLight * sunWay.y + openSky) / PI;
    if (ownGround > 0) return lit * (.5 - .5 * n.y) * lerp(.15, .8, open);   // what lies there is not known: the colour of our own
    float3 sum = 0;
    [loop] for (uint k = 0; k < 4; ++k) {
        const float2 e = frac(u.xy + k * float2(.7548777, .5698403));
        float3 d;
        d.y = 1 - 2 * e.x;
        sincos(e.y * 2 * PI, d.z, d.x);
        d.xz *= sqrt(saturate(1 - d.y * d.y));
        d = normalize(n * 1.001 + d);
        if (d.y > -.02) continue;
        const float4 g = float4((at + d * max(0, at.y - ground) / -d.y).x, ground, (at + d * max(0, at.y - ground) / -d.y).z, 1);
        const float s = sunMap.SampleLevel(outside, float2(dot(sunU, g), dot(sunV, g)), 0);
        const float sunny = s < 1 && dot(sunD, g) - s * sunSpan.z > sunSpan.w * 3 ? 0 : 1;
        float seen = 0, all = 0;
        [unroll] for (uint j = 0; j < 2; ++j) {
            const uint i = (uint)(e.y * 97 + j * 13 + k * 7) % max(1u, (uint)skies);
            const float h = skyMap.SampleLevel(outside, float3(dot(skyU[i], g), dot(skyV[i], g), i), 0);
            all -= skyD[i].y;
            seen -= h < 1 && dot(skyD[i], g) - h * skySpan[i].z > skySpan[i].w * 3 ? 0 : skyD[i].y;
        }
        sum += earth * (sunLight * sunWay.y * sunny + openSky * seen / all) / PI;
    }
    return sum / 4 * lerp(.35, 1, open);
}

// ---- the model

struct Stood {
    float4 clip : SV_Position; float3 at : POSITION0; float3 normal : NORMAL; float4 tangent : TANGENT; float2 uv : TEXCOORD0;
};
Stood VSDay(VertexIn v) {
    Stood o;
    const Bone m = skin(v);
    o.at = place(m, float4(v.pos, 1));
    o.normal = normalize(place(m, float4(v.normal, 0)));
    o.tangent = float4(place(m, float4(v.tangent.xyz, 0)), v.tangent.w);
    o.uv = v.uv;
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
}
void PSDayCut(Stood i) { if (maps & MAP_COLOR) clip(baseMap.Sample(aniso, i.uv).a * baseColor.a - alphaCutoff); }

float4 PSDay(Stood i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;   // the surface: as PSLit reads it
    if (maps & MAP_COLOR) albedo *= baseMap.Sample(aniso, i.uv);
    if (alphaCutoff > 0) clip(albedo.a - alphaCutoff);
    const float side = front ? 1 : -1;
    const float3 smooth_ = normalize(i.normal) * side;
    float3 n = smooth_;
    if (maps & MAP_NORMAL) {
        const float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
        float3 m;
        m.xy = normalMap.Sample(aniso, i.uv).xy * 2 - 1;
        m.z = sqrt(saturate(1 - dot(m.xy, m.xy)));
        n = normalize(t * side * m.x + b * side * m.y + smooth_ * m.z);
    }
    float rough = roughness, metal = metallic, hollow = 1;
    if (maps & MAP_ORM) { const float3 orm = ormMap.Sample(aniso, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) hollow = aoMap.Sample(aniso, i.uv).r;
    const float3 bendX = ddx(n), bendY = ddy(n);   // relief finer than a pixel makes a surface rougher, not full of sparks (Tokuyoshi and Kaplanyan 2019)
    rough = max(rough, .06);
    rough = sqrt(sqrt(saturate(rough * rough * rough * rough + min(.5 * (dot(bendX, bendX) + dot(bendY, bendY)), .18))));

    const float3 v = normalize(eye - i.at), diffuse = albedo.rgb * (1 - metal), f0 = lerp(.04, albedo.rgb, metal);
    const float3 u = chance(i.clip.xy), r = reflect(-v, n);
    const float nv = max(saturate(dot(n, v)), 1e-3), a2 = pow(rough, 4);

    const Seen sky = sky_around(i.at, smooth_, n, r, rough, u);
    const float4 parts = quad_mean(float4(sky.sky, sky.mirror), i.clip.xy);
    const float open = dot(parts.rgb, 1. / 3);
    const float3 back = quad_mean(float4(thrown_back(i.at, n, u.yzx, open), 0), i.clip.xy).rgb;
    float3 light = diffuse * hollow * (open_sky(n) * parts.rgb / PI + back);

    // what a mirror sees: the sky, or the ground below it
    const float4 k = rough * float4(-1, -.0275, -.572, .022) + float4(1, .0425, 1.04, -.04);   // Karis: the reflectance of GGX, scale and offset of f0
    const float2 split = float2(-1.04, 1.04) * (min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y) + k.zw;
    const float edge = .04 + .5 * rough;
    const float3 mirror = lerp(earth * (sunLight * sunWay.y + openSky) / PI * lerp(.2, 1, open), sky_at(r, rough), smoothstep(-edge, edge, r.y));
    light += mirror * (f0 * split.x + split.y) * parts.a * lerp(1, hollow, .7);

    [branch] if (any(sunLight > 0)) {
        const float nl = saturate(dot(n, sunWay)), seen = quad_mean(sun_seen(i.at, smooth_, u.x), i.clip.xy).x;
        const float3 h = normalize(sunWay + v);
        const float nh = saturate(dot(n, h)), vh = saturate(dot(v, h)), q = nh * nh * (a2 - 1) + 1;
        const float D = a2 / (PI * q * q), V = .5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-5);
        const float fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
        light += sunLight * nl * seen * (diffuse / PI + D * V * (f0 * (1 - fresnel) + fresnel));
    }
    float3 shine = emissive * glow;
    if (maps & MAP_EMISSIVE) shine *= emissiveMap.Sample(aniso, i.uv).rgb;
    return float4(min(max(light + shine, 0), 2000), 1);
}

// ---- the ground and the sky behind it

struct Lies { float4 clip : SV_Position; float3 at : POSITION0; };
Lies VSGround(uint id : SV_VertexID) {
    Lies o;
    o.at = float3(middleX + ((id & 1) * 2. - 1) * reach * 150, ground, middleZ + ((id >> 1) * 2. - 1) * reach * 150);
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
}
float speck(float2 p) {   // Dave Hoskins: hash without sine
    float3 q = frac(p.xyx * .1031);
    q += dot(q, q.yzx + 33.33);
    return frac((q.x + q.y) * q.z);
}
float patches(float2 p) {   // smooth, 0 to 1
    const float2 c = floor(p), f = p - c, w = f * f * (3 - 2 * f);
    return lerp(lerp(speck(c), speck(c + float2(1, 0)), w.x), lerp(speck(c + float2(0, 1)), speck(c + 1), w.x), w.y);
}
float bare(float2 p, float pixel) {   // bare earth, about -1 to 1: patches, clods and grains, each kind half as large as the one before; what is finer than a pixel is left out
    float tone = 0, often = 1.3, share = .5;
    [unroll] for (int k = 0; k < 8; ++k) {
        tone += (patches(p * often) * 2 - 1) * share * saturate(1.5 - pixel * often * 2.5);
        p = float2(p.x * .8 - p.y * .6, p.x * .6 + p.y * .8) + 5.3;
        often *= 2.17;
        share *= .8;
    }
    return tone;
}
float4 PSGround(Lies i) : SV_Target {
    const float2 p = i.at.xz / reach;
    const float pixel = max(length(ddx(p)), length(ddy(p))), step_ = max(.004, pixel);
    const float tone = bare(p, pixel), rises = (tone - bare(p + normalize(sunWay.xz) * step_, pixel)) / step_;   // towards the sun: that side is lit
    const float3 colour = earth * (1 + .36 * tone) * lerp(float3(.96, 1, 1.06), float3(1.05, 1, .92), saturate(tone * .8 + .5));
    const float3 up = float3(0, 1, 0), u = chance(i.clip.xy);
    const float4 sky = quad_mean(float4(sky_around(i.at, up, up, up, 1, u).sky, any(sunLight > 0) ? sun_seen(i.at, up, u.x) : 0), i.clip.xy);
    const float3 light = colour / PI * (openSky * sky.rgb + sunLight * max(sunWay.y + clamp(rises * .012, -.22, .22), 0) * sky.a);
    const float3 way = normalize(i.at - eye);
    const float far = length(i.at.xz - float2(middleX, middleZ)) / reach;
    return float4(lerp(light, sky_at(normalize(float3(way.x, 1e-3, way.z)), 0), 1 - exp(-far * far / 90)), 1);   // into the haze of the horizon
}

struct Behind { float4 clip : SV_Position; float2 at : TEXCOORD0; };
Behind VSSky(uint id : SV_VertexID) {
    Behind o;
    o.at = float2((id << 1) & 2, id & 2) * 2 - 1;
    o.clip = float4(o.at, 1, 1);   // behind everything
    return o;
}
float4 PSSky(Behind i) : SV_Target {
    const float3 d = normalize(ahead + across * i.at.x + upward * i.at.y);
    float3 c = sky_at(float3(d.x, max(d.y, 0), d.z), 0) * (d.y < 0 ? 1 / (1 - 1.2 * d.y) : 1);
    const float off = length(cross(d, sunWay));
    if (dot(d, sunWay) > 0) c += sunLight * 6 * smoothstep(sunWidth * 1.15, sunWidth * .85, off);
    return float4(c, 1);
}

// ---- from the light to the picture

float4 PSAverage(Flat i) : SV_Target {   // the samples of a pixel, a bright one held back so that its edge stays smooth
    float3 sum = 0;
    [unroll] for (int s = 0; s < 4; ++s) { const float3 c = drawn.Load((int2)i.clip.xy, s).rgb; sum += c / (1 + most(c)); }
    return float4(sum / 4, 1);
}
float3 light_of(float3 held) { return held / max(1 - most(held), 5e-4); }

float4 PSGlare(Flat i) : SV_Target {   // what is brighter than white, at a quarter of the size; lineColor: the size of the picture that is read
    const int2 at = (int2)i.clip.xy * 4, end = (int2)lineColor.xy - 1;
    float3 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y) [unroll] for (int x = 0; x < 4; ++x) sum += averaged.Load(int3(min(at + int2(x, y), end), 0)).rgb;
    const float3 c = light_of(sum / 16);
    return float4(c * saturate((most(c) - 1) / 3), 1);
}
float4 PSGlareWide(Flat i) : SV_Target {   // lineColor: one step, and the last pixel that belongs to the picture
    float3 sum = 0;
    float all = 0;
    [unroll] for (int k = -10; k <= 10; ++k) {
        const float w = exp(-k * k / 32.);
        sum += halo.Load(int3(clamp((int2)i.clip.xy + int2(lineColor.xy) * k, 0, (int2)lineColor.zw), 0)).rgb * w;
        all += w;
    }
    return float4(sum / all, 1);
}

// AgX, the small version by Benjamin Wrensch (https://iolite-engine.com/blog_posts/minimal_agx_implementation), with a little more contrast and colour.
float3 developed(float3 c) {
    static const float3x3 into = {.842479062253094, .0423282422610123, .0423756549057051, .0784335999999992, .878468636469772, .0784336, .0792237451477643, .0791661274605434, .879142973793104};
    static const float3x3 back = {1.19687900512017, -.0528968517574562, -.0529716355144438, -.0980208811401368, 1.15190312990417, -.0980434501171241, -.0990297440797205, -.0989611768448433, 1.15107367264116};
    c = saturate((log2(max(mul(c, into), 1e-10)) + 12.47393) / (4.026069 + 12.47393));
    const float3 c2 = c * c, c4 = c2 * c2;
    c = 15.5 * c4 * c2 - 40.14 * c4 * c + 31.96 * c4 - 6.868 * c2 * c + .4298 * c2 + .1191 * c - .00232;
    c = pow(max(c, 0), 1.35);
    const float grey = dot(c, float3(.2126, .7152, .0722));
    return saturate(mul(grey + 1.25 * (c - grey), back));
}
float4 PSDevelop(Flat i) : SV_Target {   // lineColor: the size of this picture in that of the glare, and its last pixel there
    float3 c = light_of(averaged.Load(int3(i.clip.xy, 0)).rgb);
    c += .10 * halo.SampleLevel(bilinear, min(i.uv * lineColor.xy, lineColor.zw), 0).rgb;
    const float grain = frac(52.9829189 * frac(dot(i.clip.xy, float2(.06711056, .00583715)))) - .5;   // no steps in the sky
    return float4(developed(c * exposure) + grain / 255, 1);
}
