// The mode "render" of a scene that is lit like a photograph (asset.extras.photo, model.hpp; owner 2026-12-24: "vai renderiar essa em tempo real com qualidade pica" - it will render this in real
// time with kick-ass quality). The measure is the 4K photograph of the same place by Cycles (Environments/Farm/Project/foliage/photograph.py): sun, sky, clouds, air, leaves, earth, lens and film are
// worked out from the same numbers as there. What a path tracer finds with rays is found here with maps of depth:
//   the sun      three maps, from the grass before the eye to the whole country; at rest each picture has one of them drawn from another point of its disc
//   the sky      32 sides, each with a map of the near and one of the wide; at rest one of them moves on with every picture, so that in the end the light has come from everywhere
//   the rest     the light that goes from leaf to leaf and from the ground up: a grid of cells over the scene through which it is followed, there before the first picture
// At rest the pictures are brought together: edges, leaves, shadows, lens and air get their samples from picture to picture, never from noise. Metres, Y up, linear light in the units of Cycles.
#include "shaders.hlsl"

struct Map { float4 u, v, d, span; };   // world to the place in the map, metres behind its front; span: one over its width and height, its depth, one texel, in metres
static const uint SIDES = 32;
cbuffer Scene : register(b2) {
    float3 eye;       float before;      // pictures of this view so far
    float3 sunWay;    float resting;     // 1: the maps of the sun are drawn from points of its disc, a new one for one of them in each picture
    float3 sunLight;  float sunWide;     // on a surface that faces it; the tangent of half the angle it is wide
    float3 fillWay;   float fillLight;   // a wide white sheet behind the visitor, 30 degrees to all sides: its radiance
    float3 skyTint;   float shown;       // times the table of the sky; how much of the sky the lens takes
    float3 sunTint;   float cloudLight;  // the colour of the sun alone; what the numbers of the clouds are multiplied by
    float cloudEdge;  float drift;       float exposure; float corners;
    float airThick;   float airForward;  float airTop;   float saturation;
    float2 size;      float2 planes;     // of the picture; the nearest and farthest that is drawn
    float3 ahead;     float sharper;     // how many levels finer than one picture alone could bear the textures are read
    float3 across;    float glow;
    float3 upward;
    Map sunNear, sunMid, sunFar;
    Map sideNear[SIDES], sideFar[SIDES];
    float3 cellsAt;   float cell;        // where the grid of the light begins; one of its cells, metres
    float3 cellsMany; float slab;        // how many; the first layer that is worked on now
    Map freshNear, freshWide;            // at rest: the side of the sky that is new in this picture, once more and much finer
    float4 freshSide;                    // which it is; 1: there is one
    float4 film;                         // of the cube of colours: the stops where it begins and that it spans, its side; 0: there is none
};
Texture2D<float> nearMap : register(t8);
Texture2D<float> midMap : register(t9);
Texture2D<float> farMap : register(t10);
Texture2DArray<float> nearSides : register(t11);
Texture2DArray<float> farSides : register(t12);
Texture2D<float4> airTable : register(t13);    // across: 0 to 180 degrees round from the sun; down: the root of the height
Texture2D<float4> panorama : register(t14);    // the whole sky with its clouds: once round, and the root of the height
Texture3D<float4> thrownR : register(t15);     // light that something has thrown: the mean from all sides, and three times the mean of light times way
Texture3D<float4> thrownG : register(t16);
Texture3D<float4> thrownB : register(t17);
Texture3D<float4> wholeR : register(t18);      // the same with the sky
Texture3D<float4> wholeG : register(t19);
Texture3D<float4> wholeB : register(t20);
Texture2D throughMap : register(t22);          // the colour of the light that has gone through a leaf
StructuredBuffer<uint> standing : register(t23);   // which places of a mesh are in the picture
Texture2DMS<float4, 4> drawn : register(t24);
Texture2DMS<float, 4> depthSeen : register(t25);
Texture2D<float4> averaged : register(t26);
Texture2D<float4> halo : register(t27);
Texture2D<float4> sideLight : register(t21);    // the light of each side of the sky
Texture3D<float4> developed : register(t28);
Texture2DArray<float> fresh : register(t31);    // the near and the wide
SamplerState outside : register(s2);
SamplerComparisonState nearer : register(s3);  // 1 where nothing stands in the way; so it is beyond the edge
SamplerState bilinearWrap : register(s4);
static const uint MAP_LEAF = 512, MAP_EARTH = 1024, MAP_THROUGH = 2048;
#define FIRST lineColor.y                      // of a mesh: where its places begin in `standing`; lineColor.x: how much goes through a leaf; .z: how high the stones of an earth stand

// ---- the noise of Blender, so that clouds and patches of earth lie where the photograph has them

uint turned(uint x, uint k) { return (x << k) | (x >> (32 - k)); }
uint hash3(int3 p) {
    uint a = 0xdeadbeef + 12 + 13, b = a, c = a;
    c += (uint)p.z; b += (uint)p.y; a += (uint)p.x;
    c ^= b; c -= turned(b, 14); a ^= c; a -= turned(c, 11); b ^= a; b -= turned(a, 25); c ^= b; c -= turned(b, 16); a ^= c; a -= turned(c, 4); b ^= a; b -= turned(a, 14); c ^= b; c -= turned(b, 24);
    return c;
}
float slope(int3 p, float3 f) {
    const uint h = hash3(p) & 15;
    const float u = h < 8 ? f.x : f.y, w = h == 12 || h == 14 ? f.x : f.z, v = h < 4 ? f.y : w;
    return (h & 1 ? -u : u) + (h & 2 ? -v : v);
}
float perlin(float3 p) {
    const float3 at = floor(p), f = p - at, w = f * f * f * (f * (f * 6 - 15) + 10);
    const int3 i = (int3)at;
    const float4 x0 = float4(slope(i, f), slope(i + int3(0, 1, 0), f - float3(0, 1, 0)), slope(i + int3(0, 0, 1), f - float3(0, 0, 1)), slope(i + int3(0, 1, 1), f - float3(0, 1, 1)));
    const float4 x1 = float4(slope(i + int3(1, 0, 0), f - float3(1, 0, 0)), slope(i + int3(1, 1, 0), f - float3(1, 1, 0)), slope(i + int3(1, 0, 1), f - float3(1, 0, 1)), slope(i + 1, f - 1));
    const float4 x = lerp(x0, x1, w.x);
    const float2 y = lerp(x.xz, x.yw, w.y);
    return lerp(y.x, y.y, w.z) * .982;
}
float heaps(float3 p, uint often, float rough) {
    float sum = 0, all = 0, share = 1;
    [loop] for (uint k = 0; k < often; ++k) { sum += perlin(p) * share; all += share; share *= rough; p *= 2; }
    return .5 * sum / all + .5;
}
float span(float x, float lo, float hi) { return smoothstep(0, 1, saturate((x - lo) / (hi - lo))); }

// ---- the sky

float2 table_at(float3 d) {
    const float2 flat_ = d.xz / max(length(d.xz), 1e-4), sun = sunWay.xz / max(length(sunWay.xz), 1e-4);
    return (float2(acos(clamp(dot(flat_, sun), -.9999, .9999)) / PI, sqrt(saturate(d.y))) * float2(127, 63) + .5) / float2(128, 64);
}
float puff(float3 b, float2 off) {   // b: the way as Blender has it, Z up
    const float bent = 1 / (max(b.z, 0) + .20);   // the clouds lie on a sheet that bends down to the horizon
    const float3 at = float3(b.x * bent + off.x + drift, b.y * bent + off.y, 3.7);
    return heaps(at * 3.6, 10, .60) * .42 + heaps(at * 1.25, 3, .5) * .68;
}
float3 sky_drawn(float3 d) {   // with every cloud, worked out
    d.y = max(d.y, .012);
    float3 c = airTable.SampleLevel(bilinear, table_at(d), 0).rgb * skyTint;
    if (cloudLight > 0) {
        const float3 b = float3(d.x, -d.z, d.y);
        const float2 toward = float2(sunWay.x, -sunWay.z) * .10;
        const float here = puff(b, 0), there = puff(b, toward);
        const float thick = span(here, cloudEdge, cloudEdge + .085) * span(b.z, 0, .07);
        const float lit = lerp(.4, 1, span(here - there, -.055, .08)) * lerp(.55, 1, 1 - span(here, cloudEdge + .02, cloudEdge + .20));
        const float rim = span(dot(d, sunWay), .6, 1) * (1 - span(here, cloudEdge, cloudEdge + .14));   // thin cloud before the sun glows
        c = lerp(c, ((sunTint * .2 + .8) * (rim * 5 + lit * 8) + float3(2.9, 3.05, 3.3)) * cloudLight, thick);
    }
    return c;
}
float2 panorama_at(float3 d) { return float2(atan2(d.x, d.z) / (2 * PI), sqrt(saturate(d.y))); }
float3 sky_from(float3 d, float level) {   // the light of a part of the sky
    const float2 at = panorama_at(d);
    return panorama.SampleLevel(aniso, float2(at.x, clamp(at.y, .02, .98)), level).rgb + fillLight * step(.866, dot(d, fillWay));
}

// ---- what stands in the way

bool inside(Map m, float3 at, out float3 place) {
    const float4 p = float4(at, 1);
    place = float3(dot(m.u, p), dot(m.v, p), dot(m.d, p) * (1 / m.span.z));
    return all(place > float3(.004, .004, 0)) && all(place < float3(.996, .996, 1));
}
float dice(float2 pixel) { return frac(52.9829189 * frac(dot(pixel, float2(.06711056, .00583715)))); }
// How far before a surface its own place in a map may lie, in texels: the more it slants to the light, the farther.
float lean(float c) { return .3 + min(sqrt(saturate(1 - c * c)) / max(abs(c), .05), 3.5); }
float sun_through(Texture2D<float> map, Map m, float3 place, float2 pixel, float before_) {
    const float deep = place.z - m.span.w * before_ / m.span.z;
    float open = map.SampleCmpLevelZero(nearer, place.xy, deep);
    [branch] if (resting == 0) {   // one picture alone: first what is in the way and how far, then as wide a look as the disc of the sun makes the edge there
        const float turn = dice(pixel) * 2 * PI, widest = clamp(sunWide * m.span.z * .3, 2 * m.span.w, 60 * m.span.w);
        float height = 0, found = 0;
        [unroll] for (uint k = 0; k < 6; ++k) {
            float2 o;
            sincos(k * 2.3999632 + turn, o.y, o.x);
            const float d = map.SampleLevel(outside, place.xy + o * sqrt((k + .3) / 6) * widest * m.span.xy, 0);
            if (d < deep) { height += deep - d; ++found; }
        }
        [branch] if (found > 0) {
            const float wide = clamp(sunWide * height / found * m.span.z, .8 * m.span.w, widest);
            open = 0;
            [unroll] for (uint j = 0; j < 8; ++j) {
                float2 o;
                sincos(j * 2.3999632 + turn, o.y, o.x);
                open += map.SampleCmpLevelZero(nearer, place.xy + o * sqrt((j + .5) / 8) * wide * m.span.xy, deep) / 8;
            }
        }
    }
    return open;
}
float sun_seen(float3 at, float3 off, float2 pixel, float before_) {   // off: away from the surface, one texel long; before_: texels, as from lean()
    float3 place;
    float open = 1;
    float known = 0;   // metres before the point that a finer map has seen already
    [branch] if (inside(sunNear, at + off * sunNear.span.w, place)) { open = sun_through(nearMap, sunNear, place, pixel, before_); known = 1; }
    else [branch] if (inside(sunMid, at + off * sunMid.span.w, place)) { open = sun_through(midMap, sunMid, place, pixel, before_); known = 1; }
    [branch] if (open > 0 && inside(sunFar, at + off * sunFar.span.w + sunWay * known, place)) open *= sun_through(farMap, sunFar, place, pixel, 1.5);
    return open;
}

struct Fallen { float3 front, back; float open, ahead; };   // on the side of the normal and on the other, divided by pi; how much of the sky is seen, in all and along `mirror`
Fallen from_the_sky(float3 at, float3 n, float3 off, float3 mirror) {
    Fallen o = (Fallen)0;
    float all_ = 0, low = 0;
    const float3 plain = normalize(cross(ddx(at), ddy(at)));   // of the surface itself, without any bend
    [loop] for (uint i = 0; i < SIDES; ++i) {
        const float3 way = -sideFar[i].d.xyz;
        const float c = dot(n, way);
        float3 place;
        float open = 1;
        float known = 0;
        if (inside(sideNear[i], at + off * sideNear[i].span.w * .7, place)) { open = nearSides.SampleCmpLevelZero(nearer, float3(place.xy, i), place.z - sideNear[i].span.w * .7 / sideNear[i].span.z); known = 1; }
        if (open > 0 && inside(sideFar[i], at + off * sideFar[i].span.w * .7 + way * known, place)) open *= farSides.SampleCmpLevelZero(nearer, float3(place.xy, i), place.z - sideFar[i].span.w / sideFar[i].span.z);
        if (i == (uint)freshSide.x) low = open;
        const float3 e = sideLight.Load(int3(i, 0, 0)).rgb * (open * abs(c));
        if (c > 0) o.front += e; else o.back += e;
        o.open += open;
        const float w = exp2(9 * (dot(way, mirror) - 1));
        o.ahead += open * w;
        all_ += w;
    }
    [branch] if (freshSide.y > 0) {   // one of them was looked at more closely: what that changes counts for all
        const uint i = (uint)freshSide.x;
        const float3 way = -sideFar[i].d.xyz;
        const float c = dot(n, way), before_ = lean(dot(plain, way));
        float3 place;
        float open = 1, known = 0;
        bool seen = false;
        if (inside(freshNear, at + off * freshNear.span.w, place)) { open = fresh.SampleCmpLevelZero(nearer, float3(place.xy, 0), place.z - freshNear.span.w * before_ / freshNear.span.z); known = 1; seen = true; }
        if (inside(freshWide, at + off * freshWide.span.w + way * known, place)) { open *= fresh.SampleCmpLevelZero(nearer, float3(place.xy, 1), place.z - freshWide.span.w * (seen ? 1 : before_) / freshWide.span.z); known = 1; seen = true; }
        if (inside(sideFar[i], at + off * sideFar[i].span.w * .7 + way * known, place)) open *= farSides.SampleCmpLevelZero(nearer, float3(place.xy, i), place.z - sideFar[i].span.w / sideFar[i].span.z);
        const float more = seen ? (open - low) * SIDES : 0;
        const float3 e = sideLight.Load(int3(i, 0, 0)).rgb * (more * abs(c));
        if (c > 0) o.front += e; else o.back += e;
        o.open += more;
        o.ahead += more * exp2(9 * (dot(way, mirror) - 1));
    }
    o.front *= 2. / SIDES;
    o.back *= 2. / SIDES;
    o.open /= SIDES;
    o.ahead /= max(all_, 1e-3);
    return o;
}
struct Round { float4 r, g, b; };
Round thrown(float3 at) {
    const float3 uvw = (at - cellsAt) / (cell * cellsMany);
    Round o;
    o.r = thrownR.SampleLevel(bilinear, uvw, 0); o.g = thrownG.SampleLevel(bilinear, uvw, 0); o.b = thrownB.SampleLevel(bilinear, uvw, 0);
    return o;
}
float3 toward(Round l, float3 n) { return max(float3(l.r.x + dot(l.r.yzw, n) * (2. / 3), l.g.x + dot(l.g.yzw, n) * (2. / 3), l.b.x + dot(l.b.yzw, n) * (2. / 3)), 0); }   // on a surface that looks to n, divided by pi
float3 whole_mean(float3 at) {
    const float3 uvw = (at - cellsAt) / (cell * cellsMany);
    return float3(wholeR.SampleLevel(bilinear, uvw, 0).x, wholeG.SampleLevel(bilinear, uvw, 0).x, wholeB.SampleLevel(bilinear, uvw, 0).x);
}

// ---- what grows and what was built

struct Grown {
    float4 clip : SV_Position; float3 at : POSITION0; centroid float3 normal : NORMAL; centroid float4 tangent : TANGENT; float2 uv : TEXCOORD0; centroid float2 where : TEXCOORD1; nointerpolation float tone : TEXCOORD2;
};
Bone bone_of(VertexIn v) { return bones[boneBase + standing[(uint)FIRST + v.place]]; }   // in such a scene nothing bends: one bone for each place
float3 one_long(float3 v) { return v * rsqrt(max(dot(v, v), 1e-12)); }   // nothing stays nothing: `normalize` would make of it what is no number
Grown VSPlant(VertexIn v) {
    Grown o;
    const Bone m = bone_of(v);
    o.at = place(m, float4(v.pos, 1));
    o.normal = one_long(place(m, float4(v.normal, 0)));
    o.tangent = float4(place(m, float4(v.tangent.xyz, 0)), v.tangent.w);
    o.uv = o.where = v.uv;
    const float2 foot = float2(m.r0.w, m.r2.w);
    o.tone = maps & MAP_LEAF ? clamp(1.6 * perlin(float3(foot / 7, 3)) + (dice(foot * 137) - .5) * 1.1, -1, 1) : 0;
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
}
// A leaf is cut out of its sheet at each sample by itself: no pattern at its edge, and from picture to picture the samples lie elsewhere.
// A thin blade is lost in the mean of a wide piece of its sheet: its edge is read much finer than its colour.
float cut(float2 uv) { return baseMap.SampleBias(bilinearWrap, uv, max(sharper * 2, -2.5)).a; }
uint PSCut(Grown i) : SV_Coverage {
    uint seen = 0;
    [unroll] for (uint s = 0; s < 4; ++s) if (cut(EvaluateAttributeAtSample(i.uv, s)) > alphaCutoff) seen |= 1u << s;
    if (!seen) discard;
    return seen;
}
void PSCutOne(Grown i) { clip(baseMap.SampleBias(bilinearWrap, i.uv, -4).a - alphaCutoff); }   // into the maps

float3 toned(float3 c, float own) {   // each plant a little different: as the photograph has it
    const float4 p = c.g < c.b ? float4(c.bg, -1, 2. / 3) : float4(c.gb, 0, -1. / 3), q = c.r < p.x ? float4(p.xyw, c.r) : float4(c.r, p.yzx);
    const float d = q.x - min(q.w, q.y), hue = frac(abs(q.z + (q.w - q.y) / (6 * d + 1e-9)) + own * .014 - .003), sat = saturate(d / (q.x + 1e-9) * (1 + .06 * own));
    return q.x * (1 + .12 * own) * lerp(1, saturate(abs(frac(hue + float3(1, 2. / 3, 1. / 3)) * 6 - 3) - 1), sat);
}
float3 normal_of(Grown i, float3 v, bool front) {   // on the side the face is made for; where its corners take each other's normal away, that of the face itself
    const float3 n = i.normal, plain = one_long(cross(ddx(i.at), ddy(i.at)));
    return dot(n, n) > 1e-6 ? one_long(n) : plain * (dot(plain, v) > 0 == front ? 1 : -1);
}
float3 bent_normal(Grown i, float3 n) {
    const float3 t = one_long(i.tangent.xyz), b = one_long(cross(n, t) * i.tangent.w);   // where the sheet has no width there is no tangent
    const float2 m = normalMap.SampleBias(aniso, i.where, sharper).xy * 2 - 1;
    return normalize(t * m.x + b * m.y + n * max(sqrt(saturate(1 - dot(m, m))), .02));
}
float2 mirror_parts(float rough, float nv) {   // Karis: the reflectance of GGX, scale and offset of what a surface mirrors straight on
    const float4 k = rough * float4(-1, -.0275, -.572, .022) + float4(1, .0425, 1.04, -.04);
    return float2(-1.04, 1.04) * (min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y) + k.zw;
}
float3 mirrored(float3 n, float3 v, float3 l, float rough, float3 f0) {   // the sun in a surface, cosine included
    const float nl = saturate(dot(n, l)), nv = max(saturate(dot(n, v)), 1e-3), a2 = pow(max(rough, .08), 4);
    const float3 h = normalize(l + v);
    const float nh = saturate(dot(n, h)), vh = saturate(dot(v, h)), q = nh * nh * (a2 - 1) + 1;
    const float D = a2 / (PI * q * q), V = .5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-5), fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
    return D * V * nl * (f0 * (1 - fresnel) + fresnel);
}
float3 mirrored_sky(float3 at, float3 n, float3 v, float rough, float3 f0, float open) {
    const float3 r = reflect(-v, n);
    const float2 k = mirror_parts(rough, max(saturate(dot(n, v)), 1e-3));
    const float3 seen = lerp(toward(thrown(at), r), sky_from(float3(r.x, abs(r.y), r.z), 1 + rough * 4) * open, smoothstep(-.3 * rough - .02, .3 * rough + .02, r.y));
    return seen * (f0 * k.x + k.y);
}

float4 PSLeaf(Grown i, bool front : SV_IsFrontFace) : SV_Target {
    const float3 v = normalize(eye - i.at);
    const float3 seen = toned(baseMap.SampleBias(aniso, i.where, sharper).rgb * baseColor.rgb, i.tone);
    float3 through = maps & MAP_THROUGH ? throughMap.SampleBias(aniso, i.where, sharper).rgb : seen * 1.6;
    through = max(through, seen * .5) * lineColor.x;
    const float rough = max(ormMap.SampleBias(aniso, i.where, sharper).g, .42);
    float3 n = bent_normal(i, normal_of(i, v, front));
    if (!front) n = -n;
    const float c = dot(n, sunWay), sun = sun_seen(i.at, 0, i.clip.xy, lean(dot(normalize(cross(ddx(i.at), ddy(i.at))), sunWay)));
    const Fallen sky = from_the_sky(i.at, n, 0, reflect(-v, n));
    const Round near_ = thrown(i.at);
    const float3 on = sky.front + toward(near_, n) + sunLight * (max(c, 0) * sun / PI), behind = sky.back + toward(near_, -n) + sunLight * (max(-c, 0) * sun / PI);
    float3 light = .46 * .97 * seen * on + .54 * through * behind;
    light += .46 * (sunLight * sun * mirrored(n, v, sunWay, rough, .028) + mirrored_sky(i.at, n, v, rough, .028, sky.ahead));
    return float4(min(light, 200), 1);
}

float4 PSHard(Grown i, bool front : SV_IsFrontFace) : SV_Target {
    const float3 v = normalize(eye - i.at), flat_ = normal_of(i, v, front) * (front ? 1 : -1);
    float3 colour = baseColor.rgb;
    if (maps & MAP_COLOR) colour *= baseMap.SampleBias(aniso, i.where, sharper).rgb;
    float rough = roughness, metal = metallic;
    if (maps & MAP_ORM) { const float3 orm = ormMap.SampleBias(aniso, i.where, sharper).rgb; colour *= .5 + .5 * orm.r; rough *= orm.g; metal *= orm.b; }
    const float3 n = maps & MAP_NORMAL ? bent_normal(i, flat_) : flat_, f0 = lerp(.04, colour, metal);
    const float sun = dot(flat_, sunWay) > -.1 && dot(n, sunWay) > 0 ? sun_seen(i.at, flat_, i.clip.xy, 1.5) : 0;
    const Fallen sky = from_the_sky(i.at, n, flat_, reflect(-v, n));
    float3 light = colour * (1 - metal) * .96 * (sky.front + toward(thrown(i.at + flat_ * cell * .5), n) + sunLight * (saturate(dot(n, sunWay)) * sun / PI));
    light += sunLight * sun * mirrored(n, v, sunWay, rough, f0) + mirrored_sky(i.at + flat_ * cell * .5, n, v, rough, f0, sky.ahead);
    float3 shine = emissive * glow;
    if (maps & MAP_EMISSIVE) shine *= emissiveMap.Sample(aniso, i.where).rgb;
    return float4(min(light + shine, 200), 1);
}

// ---- earth: the same picture twice, the second time turned, laid together patch by patch, so that no stone is found again. Its height lies in the red of the ORM.

float2 again(float2 uv) {   // the second one; as the photograph turns it
    const float2 p = float2(uv.x, 1 - uv.y) * .71;
    float s, c;
    sincos(2.2, s, c);
    return float2(c * p.x - s * p.y + .37, 1 - (s * p.x + c * p.y + .61));
}
float patch_of(float2 uv) { return span(heaps(float3(uv.x, 1 - uv.y, 0) * 1.3, 6, .5), .44, .56); }
float height_of(float2 uv, float patch_, float level) { return lerp(ormMap.SampleLevel(aniso, uv, level).r, ormMap.SampleLevel(aniso, again(uv), level).r, patch_); }

struct Corner { float3 at : POSITION; float3 normal : NORMAL; float4 tangent : TANGENT; float2 uv : TEXCOORD0; float free : TEXCOORD1; };
Corner VSEarth(VertexIn v) {
    const Bone m = bone_of(v);
    Corner o;
    o.at = place(m, float4(v.pos, 1));
    o.normal = normalize(place(m, float4(v.normal, 0)));
    o.tangent = float4(place(m, float4(v.tangent.xyz, 0)), v.tangent.w);
    o.uv = v.uv;
    o.free = v.joints.w ? 0 : 1;   // the edge of the earth stays where it is, or the sky would shine through the seam
    return o;
}
struct Fine { float edge[3] : SV_TessFactor; float middle : SV_InsideTessFactor; };
float parts_of(float3 a, float3 b) { return clamp(length(a - b) / clamp(length((a + b) / 2 - eye) * .0022, .010, 1), 1, 24); }
Fine finer(InputPatch<Corner, 3> p) {
    Fine o;
    [unroll] for (uint k = 0; k < 3; ++k) o.edge[k] = parts_of(p[(k + 1) % 3].at, p[(k + 2) % 3].at);
    o.middle = max(o.edge[0], max(o.edge[1], o.edge[2]));
    return o;
}
[domain("tri")] [partitioning("fractional_odd")] [outputtopology("triangle_cw")] [outputcontrolpoints(3)] [patchconstantfunc("finer")]
Corner HSEarth(InputPatch<Corner, 3> p, uint k : SV_OutputControlPointID) { return p[k]; }
[domain("tri")] Grown DSEarth(Fine f, float3 w : SV_DomainLocation, const OutputPatch<Corner, 3> p) {
    Grown o;
    o.normal = normalize(p[0].normal * w.x + p[1].normal * w.y + p[2].normal * w.z);
    o.tangent = p[0].tangent * w.x + p[1].tangent * w.y + p[2].tangent * w.z;
    o.uv = o.where = p[0].uv * w.x + p[1].uv * w.y + p[2].uv * w.z;
    o.tone = 0;
    o.at = p[0].at * w.x + p[1].at * w.y + p[2].at * w.z;
    const float free = p[0].free * w.x + p[1].free * w.y + p[2].free * w.z, level = log2(max(length(o.at - eye) * 1.2, 2));
    o.at += o.normal * ((height_of(o.uv, patch_of(o.uv), level) - .5) * lineColor.z * free);
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
}
float4 PSEarth(Grown i) : SV_Target {
    const float3 v = normalize(eye - i.at), flat_ = normalize(i.normal);
    const float2 uv = i.where, other = again(uv);
    const float patch_ = patch_of(uv), broad = heaps(float3(uv.x, 1 - uv.y, 0) * .45, 5, .5);
    float3 colour = lerp(baseMap.SampleBias(aniso, uv, sharper).rgb, baseMap.SampleBias(aniso, other, sharper).rgb, patch_) * baseColor.rgb * lerp(.72, 1.25, span(broad, .3, .7));
    const float3 t = normalize(i.tangent.xyz), b = normalize(cross(flat_, t) * i.tangent.w);
    float3 n = flat_;
    [branch] if (lineColor.z > 0) {   // the form of what stands up
        const float level = max(ormMap.CalculateLevelOfDetail(aniso, uv), 1), step_ = exp2(level) / 1024;
        const float2 rise = float2(height_of(uv + float2(step_, 0), patch_, level) - height_of(uv - float2(step_, 0), patch_, level),
                                   height_of(uv - float2(0, step_), patch_, level) - height_of(uv + float2(0, step_), patch_, level)) * (lineColor.z / (2 * step_ * 2.4));
        n = normalize(flat_ - t * rise.x - b * rise.y);
    }
    float2 m = lerp(normalMap.SampleBias(aniso, uv, sharper).xy, normalMap.SampleBias(aniso, other, sharper).xy, patch_) * 2 - 1;
    m.y = -m.y;   // these were made for Unreal: their green points down
    n = normalize(n + (t * m.x + b * m.y) * .9 / max(sqrt(saturate(1 - dot(m, m))), .2));
    const float sun = dot(n, sunWay) > 0 ? sun_seen(i.at, flat_, i.clip.xy, 1.5) : 0;
    const Fallen sky = from_the_sky(i.at, n, flat_, reflect(-v, n));
    float3 light = colour * .97 * (sky.front + toward(thrown(i.at + flat_ * cell * .5), n) + sunLight * (saturate(dot(n, sunWay)) * sun / PI));
    light += sunLight * sun * mirrored(n, v, sunWay, .88, .024) + mirrored_sky(i.at + flat_ * cell * .5, n, v, .88, .024, sky.ahead);
    return float4(min(light, 200), 1);
}

// ---- behind it all, and the air before it

struct Behind { float4 clip : SV_Position; float2 at : TEXCOORD0; };
Behind VSBehind(uint id : SV_VertexID) {
    Behind o;
    o.at = float2((id << 1) & 2, id & 2) * 2 - 1;
    o.clip = float4(o.at, 1, 1);
    return o;
}
float4 PSClouds(Behind i) : SV_Target { return float4(sky_drawn(normalize(ahead + across * i.at.x + upward * i.at.y)) * shown, 1); }
float4 PSPanorama(Behind i) : SV_Target {   // the same into its table
    const float2 uv = float2(i.at.x, -i.at.y) * .5 + .5;
    const float up = uv.y * uv.y, flat_ = sqrt(1 - up * up);
    float s, c;
    sincos(uv.x * 2 * PI, s, c);
    return float4(sky_drawn(float3(s * flat_, up, c * flat_)), 1);
}
float4 PSSides(Behind i) : SV_Target { return float4(sky_from(-sideFar[(uint)i.clip.x].d.xyz, 4), 1); }   // the light of the 32 sides, one pixel each
float away_of(float z) { return planes.x * planes.y / max(planes.y - z * (planes.y - planes.x), 1e-6); }
// The damp air, with the beams that the sun makes in it. Alpha: what it lets through of what lies behind.
float4 PSBeams(Behind i) : SV_Target {
    const float3 way = ahead + across * i.at.x + upward * i.at.y;   // one metre straight ahead
    const float metres = length(way), far_ = min(away_of(depthSeen.Load((int2)i.clip.xy, (uint)before % 4)) * metres, 185);
    const float3 d = way / metres;
    const float g = airForward, turn = dot(d, sunWay), beam = (1 - g * g) / (4 * PI * pow(max(1 + g * g - 2 * g * turn, 1e-3), 1.5)), u = frac(dice(i.clip.xy) + before * .6180340);
    const float3 tint = sunTint * .35 + .65;
    static const uint STEPS = 24;
    float3 sum = 0;
    float left = 1, last = 0;
    [loop] for (uint k = 0; k < STEPS; ++k) {
        const float a = (k + 1.) / STEPS, next = far_ * a * sqrt(a), t = lerp(last, next, u);
        const float3 at = eye + d * t;
        const float stays = exp(-(at.y < airTop ? airThick : 0) * (next - last));
        float3 place;
        const float open = inside(sunFar, at, place) ? farMap.SampleCmpLevelZero(nearer, place.xy, place.z) : 1;
        sum += left * (1 - stays) * tint * (sunLight * beam * open * exp(-airThick * max(airTop - at.y, 0) / max(sunWay.y, .05)) + whole_mean(at));
        left *= stays;
        last = next;
    }
    return float4(sum, left);
}

// ---- the light that goes on from thing to thing

RWStructuredBuffer<uint> counted : register(u1);   // for each cell: how much stands in it, its colour three times, how much of it is earth
static const uint KEPT = 5;
void PSCount(Grown i) {   // the scene drawn from three sides, 4 x 4 points to a cell
    const int3 at = (int3)floor((i.at - cellsAt) / cell);
    if (any(at < 0) || any(at >= (int3)cellsMany)) discard;
    float3 c = baseColor.rgb;
    float much = 8;
    if (maps & MAP_COLOR) {
        const float4 seen = baseMap.Sample(aniso, i.uv);
        c *= seen.rgb;
        if (maps & MAP_LEAF) {
            much = saturate(seen.a * 1.6);
            c = .46 * c + .54 * (maps & MAP_THROUGH ? throughMap.Sample(aniso, i.uv).rgb : c * 1.6) * lineColor.x;
        }
    }
    const uint k = (((uint)at.z * (uint)cellsMany.y + (uint)at.y) * (uint)cellsMany.x + (uint)at.x) * KEPT;
    const uint3 w = (uint3)(min(c, .95) * much * 256);
    InterlockedAdd(counted[k], (uint)(much * 256));
    InterlockedAdd(counted[k + 1], w.r);
    InterlockedAdd(counted[k + 2], w.g);
    InterlockedAdd(counted[k + 3], w.b);
    if (maps & MAP_EARTH) InterlockedAdd(counted[k + 4], 1);
}
StructuredBuffer<uint> count : register(t28);
RWTexture3D<float4> matterOut : register(u0);      // its colour; how much of the light a metre of it takes
Texture3D<float4> matter : register(t29);
RWTexture3D<float4> shineOut : register(u0);       // what a metre of it throws to all sides; how much it takes
Texture3D<float4> shine : register(t30);
[numthreads(4, 4, 4)] void CSMatter(uint3 id : SV_DispatchThreadID) {
    const uint3 many = (uint3)cellsMany;
    if (any(id >= many)) return;
    [loop] for (uint y = many.y - 1; y > id.y; --y)   // below the earth there is only earth
        if (count[((id.z * many.y + y) * many.x + id.x) * KEPT + 4] > 0) { matterOut[id] = float4(.05, .05, .04, 12 / cell); return; }
    const uint k = ((id.z * many.y + id.y) * many.x + id.x) * KEPT, all_ = count[k];
    matterOut[id] = all_ ? float4(float3(count[k + 1], count[k + 2], count[k + 3]) / all_, min(all_ / 256. / 16 / 3 * 1.6 / cell, 12 / cell)) : 0;
}
[numthreads(4, 4, 4)] void CSShine(uint3 id : SV_DispatchThreadID) {
    if (any(id >= (uint3)cellsMany)) return;
    const float4 m = matter.Load(int4(id, 0));
    float open = 0;
    [unroll] for (uint k = 0; k < 8; ++k) {
        const float3 at = cellsAt + (id + frac(.5 + (k + 1) * float3(.8191725, .6710436, .5497005))) * cell;
        float3 place;
        open += inside(sunFar, at, place) ? farMap.SampleCmpLevelZero(nearer, place.xy, place.z - sunFar.span.w / sunFar.span.z) : 1;
    }
    const float3 uvw = (id + .5) / cellsMany;
    const float3 mean = float3(wholeR.SampleLevel(bilinear, uvw, 0).x, wholeG.SampleLevel(bilinear, uvw, 0).x, wholeB.SampleLevel(bilinear, uvw, 0).x);
    shineOut[id] = float4(m.rgb * m.a * (sunLight * open / 8 / (4 * PI) + mean), m.a);
}
RWTexture3D<float4> outTR : register(u0);
RWTexture3D<float4> outTG : register(u1);
RWTexture3D<float4> outTB : register(u2);
RWTexture3D<float4> outWR : register(u3);
RWTexture3D<float4> outWG : register(u4);
RWTexture3D<float4> outWB : register(u5);
[numthreads(4, 4, 4)] void CSFollow(uint3 of : SV_DispatchThreadID) {   // from every cell to 64 sides
    const uint3 id = of + uint3(0, 0, (uint)slab);
    if (any(id >= (uint3)cellsMany)) return;
    const float3 from = id + .5;
    float4 t[3] = {(float4)0, (float4)0, (float4)0}, w[3] = {(float4)0, (float4)0, (float4)0};
    [loop] for (uint k = 0; k < 64; ++k) {
        float3 d;
        d.y = 1 - (k + .5) / 32;
        sincos(k * 2.3999632, d.z, d.x);
        d.xz *= sqrt(1 - d.y * d.y);
        float3 sum = 0;
        float left = 1, far_ = .5, step_ = .8;
        [loop] for (uint i = 0; i < 26 && left > .02; ++i) {
            const float3 at = (from + d * (far_ + step_ / 2)) / cellsMany;
            if (any(at < 0) || any(at > 1)) break;
            const float4 s = shine.SampleLevel(bilinear, at, 0);
            const float stays = exp(-s.a * step_ * cell);
            sum += s.rgb * (left * (1 - stays) / max(s.a, 1e-4));
            left *= stays;
            far_ += step_;
            step_ *= 1.12;
        }
        const float3 all_ = sum + left * (d.y > 0 ? sky_from(d, 4) : 0);
        [unroll] for (uint c = 0; c < 3; ++c) { t[c] += float4(1, d * 3) * sum[c]; w[c] += float4(1, d * 3) * all_[c]; }
    }
    outTR[id] = t[0] / 64; outTG[id] = t[1] / 64; outTB[id] = t[2] / 64;
    outWR[id] = w[0] / 64; outWG[id] = w[1] / 64; outWB[id] = w[2] / 64;
}

// ---- from the light to the picture

float most(float3 c) { return max(c.r, max(c.g, c.b)); }
// The samples of a pixel. A picture stands not for a point of the lens but for its share of it, a small disc: what lies out of focus is that much softer already in the one picture, or the 64 of them would be seen
// side by side. lineColor: how far a point at no distance is spread by that share, in pixels times metres; one over the distance that is in focus.
float spread_of(int2 at, int s) { return min(lineColor.x * abs(1 / away_of(depthSeen.Load(at, s)) - lineColor.y), 12); }
float4 PSGather(Flat i) : SV_Target {
    const int2 at = (int2)i.clip.xy;
    float3 sum = 0;
    [unroll] for (int s = 0; s < 4; ++s) sum += drawn.Load(at, s).rgb;
    sum /= 4;
    const float wide = spread_of(at, 0);
    [branch] if (wide > .7) {
        float all_ = 1;
        [loop] for (uint k = 1; k < 16; ++k) {
            float2 o;
            sincos(k * 2.3999632 + before, o.y, o.x);
            o *= sqrt((k + .5) / 16) * wide;
            const int2 there = clamp(at + (int2)round(o), 0, (int2)size - 1);
            const float w = saturate(spread_of(there, k % 4) - length(o) + 1);   // what is sharp stays where it is
            sum += drawn.Load(there, k % 4).rgb * w;
            all_ += w;
        }
        sum /= all_;
    }
    return float4(sum, 1);
}
float4 PSBloom(Flat i) : SV_Target {   // what is very bright, at a quarter of the size; lineColor: the size of the picture that is read
    const int2 at = (int2)i.clip.xy * 4, end = (int2)lineColor.xy - 1;
    float3 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y) [unroll] for (int x = 0; x < 4; ++x) sum += averaged.Load(int3(min(at + int2(x, y), end), 0)).rgb;
    const float3 c = min(sum / 16, 30);
    return float4(c * (saturate((most(c) - 1.3) / .6) * max(most(c) - 1.6, 0) / max(most(c), 1e-3)), 1);
}
float4 PSBloomWide(Flat i) : SV_Target {   // lineColor: one step, and the last pixel that belongs to the picture
    float3 sum = 0;
    float all_ = 0;
    [unroll] for (int k = -10; k <= 10; ++k) {
        const float w = exp(-k * k / 32.);
        sum += halo.Load(int3(clamp((int2)i.clip.xy + int2(lineColor.xy) * k, 0, (int2)lineColor.zw), 0)).rgb * w;
        all_ += w;
    }
    return float4(sum / all_, 1);
}
// What a scene without a film of its own is developed with, close to Blender's "AgX - High Contrast" (greens in deep shade come out a little paler): a mixing of the colours, one curve for all three, a mixing back in linear light, where what falls below nothing is lost. The numbers were fitted to
// 8,000 colours that Blender had turned; on 8,000 others the mean difference is .4% (95% of them below 1.4%).
float curve(float x) {   // from 12 stops below one to 6 above, in 19 steps
    static const float at[22] = {0.0000, 0.0000, 0.0000, 0.0000, 0.0010, 0.0000, 0.0065, 0.0183, 0.0539, 0.1127, 0.2070, 0.3562, 0.5477, 0.6995, 0.8075, 0.8829, 0.9352, 0.9500, 0.9497, 0.9610, 1.0488, 1.1300};
    const float p = saturate((log2(max(x, 1e-6)) + 12) / 18) * 19;
    const uint i = min((uint)p, 18);
    const float f = p - i, a = at[i], b = at[i + 1], c = at[i + 2], d = at[i + 3];
    return b + .5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
}
float3 filmed(float3 c) {
    static const float3x3 into = {0.8800, 0.1095, 0.0906, 0.3010, 1.0162, 0.1763, 0.0839, 0.1401, 1.0002};
    static const float3x3 back = {1.4077, -0.0820, -0.0861, -0.2404, 1.2167, -0.1218, -0.0476, -0.0160, 1.3271};
    c = mul(c, into);
    c = mul(pow(max(float3(curve(c.r), curve(c.g), curve(c.b)), 0), 2.2), back);
    return saturate(pow(max(c, 0), 1 / 2.2));
}
float3 filmed_by_cube(float3 c) { return developed.SampleLevel(bilinear, saturate((log2(c + exp2(film.x)) - film.x) / film.y) * (1 - 1 / film.z) + .5 / film.z, 0).rgb; }
float4 PSFilm(Flat i) : SV_Target {   // lineColor: the size of this picture in that of the glare, and its last pixel there
    float3 c = averaged.Load(int3(i.clip.xy, 0)).rgb + .25 * halo.SampleLevel(bilinear, min(i.uv * lineColor.xy, lineColor.zw), 0).rgb;
    c = lerp(dot(c, float3(.2126, .7152, .0722)), c, saturation);
    const float2 off = i.uv - .5;
    const float grain = dice(i.clip.xy) - .5;   // no steps in the sky
    c = max(c, 0) * exposure * (1 - corners * span(dot(off, off), .05, .5));
    return float4((film.z > 0 ? filmed_by_cube(c) : filmed(c)) + grain / 255, 1);
}
