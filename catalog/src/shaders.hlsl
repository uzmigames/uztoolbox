// UzCatalog shaders. The lit pass is the "studio" of the former web viewer (three.js r170 MeshStandardMaterial): ref_match
// of Pipeline/render/Render-Comparison-Standard.json - a key light fixed to the camera, a sky/floor fill, variance
// shadows, no tone mapping. The render target is plain UNORM: the shader encodes to sRGB, so blending happens on
// encoded colours exactly as in a browser canvas.
#include "bindless.hlsli"
cbuffer Frame : BLOCK(0) {
    row_major float4x4 viewProj;
    row_major float4x4 lightViewProj;
    float3 keyDir;      float keyIrradiance;   // direction from the model to the key light
    float3 viewDir;     float sky;             // direction from the model to the (orthographic) camera
    float floorFill;    float normalBias;      float shadowBias;  float shadowTexel;
    float4 floorRect;                          // contact shadow plane: centre x, centre z, height, width
    float4 skinSpread;                         // light that spreads in skin: metres of one pixel (0: it does not); where the camera looks, along viewDir; a part of the reach
    float4 gather;                             // one of the many small lamps of a studio (renderer_studio.cpp): 1, the picture stays linear; the shine of skin; how far a mirror is blunted, squared; its part in the shine of what is not skin
    float4 bands;                              // HAIR_BANDS of hair.hlsli
    float4 lamp;                               // and more of it: 1 in the one picture of a round that has what glows by itself; how bright its window stands in the eyes; how strong it is on hair; how far it reaches round the form of skin
};
cbuffer Object : BLOCK(1) {
    float4 baseColor;
    float3 emissive;    float alphaCutoff;
    float metallic;     float roughness;       uint maps;         uint boneBase;
    float4 lineColor;                          // lines, blur direction (xy) and image channel mask
    uint4 hues;         float4 middles;        // hue.hlsli
    float4 relief;      uint4 reliefOf;        // relief.hlsli: depth in centimetres, fewest and most steps, how dark its own shadow is; the channel of the height, and 4: cut where the UV ends
};
static const uint MAP_COLOR = 1, MAP_NORMAL = 2, MAP_ORM = 4, MAP_AO = 8, MAP_EMISSIVE = 16, MAP_SKIN = 32, MAP_TILED = 64, MAP_EYE = 128, MAP_HAIR = 256, MAP_STRAND = 4096, MAP_OVER = 8192, MAP_THIN = 16384, MAP_FABRIC = 32768, MAP_DYE = 65536;
static const float PI = 3.14159265358979;

struct Bone { float4 r0, r1, r2; };
BOUND StructuredBuffer<Bone> bones SLOT(0);
BOUND Texture2D baseMap SLOT(1);
BOUND Texture2D normalMap SLOT(2);
BOUND Texture2D ormMap SLOT(3);
BOUND Texture2D aoMap SLOT(4);
BOUND Texture2D emissiveMap SLOT(5);
BOUND Texture2D shadowMap SLOT(6);
BOUND Texture2D sourceMap SLOT(7);
SamplerState aniso : register(s0);     // wrap
SamplerState bilinear : register(s1);  // clamp
#include "relief.hlsli"
#include "tiling.hlsli"
#include "skin.hlsli"
#include "eye.hlsli"
#include "hair.hlsli"
#include "hue.hlsli"

struct VertexIn {
    float3 pos : POSITION; float3 normal : NORMAL; float4 tangent : TANGENT; float2 uv : TEXCOORD;
    uint4 joints : JOINTS; float4 weights : WEIGHTS;
    uint place : SV_InstanceID;            // a mesh in many places has one bone for each
};
struct Lit {
    float4 clip : SV_Position; float3 normal : NORMAL; float4 tangent : TANGENT; float2 uv : TEXCOORD0;
    float4 shadow : TEXCOORD1; float3 at : TEXCOORD2;
};
struct Flat { float4 clip : SV_Position; float2 uv : TEXCOORD0; };

Bone skin(VertexIn v) {
    Bone m = (Bone)0;
    for (int i = 0; i < 4; ++i) {
        Bone b = bones[boneBase + v.joints[i] + v.place];
        m.r0 += b.r0 * v.weights[i]; m.r1 += b.r1 * v.weights[i]; m.r2 += b.r2 * v.weights[i];
    }
    return m;
}
float3 place(Bone m, float4 p) { return float3(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p)); }
// What the normals of a bone go through. A piece that is pulled longer along one axis turns its faces the other way than its points: that takes the
// inverse transpose, here from the cross products of the rows. A bone of one scale keeps its own matrix, to the last bit.
Bone facing(Bone b) {
    const float3 x = cross(b.r1.xyz, b.r2.xyz), y = cross(b.r2.xyz, b.r0.xyz), z = cross(b.r0.xyz, b.r1.xyz);
    const float whole = dot(b.r0.xyz, x), scale = max(pow(abs(whole), 1 / 3.), 1e-6), side = whole < 0 ? -1 / scale : 1 / scale;
    const float3 off = max(abs(x * side - b.r0.xyz), max(abs(y * side - b.r1.xyz), abs(z * side - b.r2.xyz)));
    if (max(off.x, max(off.y, off.z)) > 1e-3 * scale) { b.r0 = float4(x * side, 0); b.r1 = float4(y * side, 0); b.r2 = float4(z * side, 0); }
    return b;
}
float3 faced(VertexIn v) {
    Bone m = (Bone)0;
    for (int i = 0; i < 4; ++i) {
        const Bone b = facing(bones[boneBase + v.joints[i] + v.place]);
        m.r0 += b.r0 * v.weights[i]; m.r1 += b.r1 * v.weights[i]; m.r2 += b.r2 * v.weights[i];
    }
    return normalize(place(m, float4(v.normal, 0)));
}
float3 encode(float3 c) {
    [branch] if (gather.x > 0) return max(c, 0);
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055;
}

Lit VSLit(VertexIn v) {
    Lit o;
    Bone m = skin(v);
    float3 world = place(m, float4(v.pos, 1));
    o.normal = faced(v);
    o.tangent = float4(place(m, float4(v.tangent.xyz, 0)), v.tangent.w);
    o.uv = v.uv;
    o.clip = mul(float4(world, 1), viewProj);
    o.shadow = mul(float4(world + o.normal * normalBias, 1), lightViewProj);
    o.at = world;
    return o;
}

float keyShadow(float4 at) {
    float3 p = float3(at.x * 0.5 + 0.5, 0.5 - at.y * 0.5, at.z + shadowBias);
    if (any(p.xy < 0) || any(p.xy > 1) || p.z > 1) return 1;
    [branch] if (gather.x > 0) return dot(p.z <= shadowMap.GatherRed(bilinear, p.xy), .25);   // hard: the many lamps make it soft
    float2 d = shadowMap.SampleLevel(bilinear, p.xy, 0).xy;   // mean and deviation of the depth
    if (p.z <= d.x) return 1;
    float gap = p.z - d.x, variance = d.y * d.y;
    return saturate((variance / (variance + gap * gap) - 0.3) / 0.65);
}

// Eyes and hair of the players (eye.hlsli, hair.hlsli) under the same lamp and fill as everything else. lineColor.x: how wide the pictures of an eye are, metres.
Eye eye_of(float2 uv, float3 axis, float3 n, float3 v, out float3 colour, out float2 relief, out float hollow) {
    const Eye e = eye_seen(uv, n, normalize(axis), v, lineColor.x);
    const float2 across = ddx(uv), down = ddy(uv);   // of the place itself: where the window bends the iris its own would jump
    colour = baseColor.rgb * baseMap.SampleGrad(aniso, e.uv, across, down).rgb;
    relief = maps & MAP_NORMAL ? normalMap.SampleGrad(aniso, e.uv, across, down).xy * 2 - 1 : 0;
    hollow = maps & MAP_AO ? aoMap.Sample(aniso, uv).r : 1;
    return e;
}
float3 eye_in_studio(Lit i, float3 n) {
    float3 colour; float2 relief; float hollow;
    const Eye e = eye_of(i.uv, i.tangent.xyz, n, viewDir, colour, relief, hollow);
    const float seen = keyShadow(i.shadow);
    const float3 wet = eye_white(e, n, relief);
    float3 light = colour / PI * keyIrradiance * seen * eye_matt(e, n, relief, keyDir) * lerp(hollow, 1, .5);
    light += lerp(floorFill, sky, n.y * .5 + .5) * colour * hollow;
    light += keyIrradiance * lerp(.35, 1, seen) * hollow * eye_shine(wet, viewDir, keyDir, max(lerp(.17, .10, e.iris), sqrt(sqrt(gather.z))));   // the lid never takes the whole window away
    // the window of the studio: a light that only the eye mirrors, over the shoulder of the viewer, as a photographer sets it; without it an eye under a brow looks dull
    const float3 r = reflect(-viewDir, n), right = normalize(cross(float3(0, 1, 0), viewDir));
    const float2 off = abs(float2(dot(r, right), dot(r, cross(viewDir, right))) - float2(-.34, .36)) - float2(.10, .14);
    light += (gather.x > 0 ? 0 : keyIrradiance * .16) * (1 - smoothstep(-.02, .03, max(off.x, off.y))) * step(0, dot(r, viewDir)) * e.iris * hollow;
    [branch] if (lamp.y > 0) {   // in a portrait it is the panel itself, tall, drawn in from the edge of the iris to where it is seen
        const float2 panel = abs(float2(dot(r, right), dot(r, cross(viewDir, right))) - float2(sign(dot(keyDir, right)) * .40, .40)) - float2(.12, .19);
        light += keyIrradiance * lamp.y * (1 - smoothstep(-.03, .04, max(panel.x, panel.y))) * step(0, dot(r, viewDir)) * e.iris * lerp(hollow, 1, .5);
    }
    return light + eye_mirror(n, viewDir) * lerp(floorFill, sky, smoothstep(-.1, .6, reflect(-viewDir, n).y)) * hollow;
}
Strand strand_of(float2 uv) { const float2 p = ormMap.Sample(aniso, uv).gb; const Strand s = {p.x, p.y}; return s; }
float3 hair_in_studio(Lit i, float3 n, float3 colour) {
    float key = keyIrradiance;
    [branch] if (gather.x > 0) { key = lamp.z; HAIR_BANDS = bands.xyz; HAIR_DYE = bands.w; }
    [branch] if (maps & MAP_STRAND) {
        const Strand s = strand_of(i.uv);
        const float3 t = normalize(i.tangent.xyz);
        const float open = hair_open(i.tangent.w), hollow = maps & MAP_AO ? aoMap.Sample(aniso, i.uv).r : 1;
        return key * keyShadow(i.shadow) * hair_lamp_strand(t, n, viewDir, keyDir, colour, roughness, s, lineColor, open) + lerp(floorFill, sky, n.y * .5 + .5) * colour * hollow * hair_deep(open, colour)
             + hair_round_strand(t, n, viewDir, floorFill, sky, hollow * open, s, lineColor);
    }
    const float hollow = maps & MAP_AO ? aoMap.Sample(aniso, i.uv).r : 1;
    return key * keyShadow(i.shadow) * hair_lamp(normalize(i.tangent.xyz), n, viewDir, keyDir, colour, roughness, hair_own(i.uv)) + lerp(floorFill, sky, n.y * .5 + .5) * colour * hollow;
}

// Of a skin material without repeating stone, lineColor: 1 when all of it is skin, whatever its colour is; how often its fine relief repeats over the sheet; how strong that is; 1 and more: it has a picture of its parts, and the rest is how
// much of the shine a pore takes. That picture: red the cavity of the pores, green how much the place shines (lips little), blue where the fine relief lies (not on lids and lips).
float3 skin_parts(float2 uv) { return (maps & (MAP_SKIN | MAP_TILED)) == MAP_SKIN && lineColor.w >= 1 ? look(tileOrm, uv).rgb : 1; }
float2 relief_of(float2 uv) {
    float2 m = look(normalMap, uv).xy * 2 - 1;
    [branch] if ((maps & (MAP_SKIN | MAP_TILED)) == MAP_SKIN && lineColor.z > 0) m += (tileNormal.SampleGrad(aniso, uv * lineColor.y, along_x(uv) * lineColor.y, along_y(uv) * lineColor.y).xy * 2 - 1) * lineColor.z * skin_parts(uv).b;
    return m;
}
float skin_mirrors(float2 uv) { const float3 p = skin_parts(uv); return p.g * lerp(1, p.r, frac(lineColor.w)); }   // of the shine
float skin_here(float3 colour, float metal) { return (maps & (MAP_SKIN | MAP_TILED)) == MAP_SKIN && lineColor.x > 0 ? 1 - saturate(metal * 4) : skin_part(colour, metal); }
// Bare skin (skin.hlsli) under the same lamp and fill: the edge of its shade is wide and red, light and shade lie closer together than on a wall, and its shine is dull with a little grease on top.
// ---- light that goes into skin and comes out beside the place where it went in
BOUND Texture2D underSkin SLOT(23);      // that light, spread; alpha: where the skin lies along viewDir, below UNDER_NONE: no skin there
BOUND Texture2D<float> skinFront SLOT(24);   // of the skin alone, seen from the lamp: where the light goes in
static const float UNDER_NONE = -500;
// Half the width of a bell, metres, for red, green and blue: a wide one and a narrow one that keeps the small things. The wide red: a third of the 8 mm red light goes at most (GPU Gems 3, ch. 14: 16 mm
// across). Green and blue to it as 94 and 77 to 255 (measured, Docs/analysis/player-characters/06). The narrow ones and their share: by eye.
static const float3 SPREAD_WIDE = float3(.0027, .0010, .0008), SPREAD_NARROW = float3(.00035, .00025, .0002), SPREAD_KEEPS = float3(.30, .45, .55);
static const int SPREAD_STEPS = 24;      // to each side

float3 spread_part(float apart2) {       // of the light that comes out so far away; apart2: squared, metres
    return SPREAD_KEEPS * exp(-.5 * apart2 / (SPREAD_NARROW * SPREAD_NARROW)) / SPREAD_NARROW + (1 - SPREAD_KEEPS) * exp(-.5 * apart2 / (SPREAD_WIDE * SPREAD_WIDE)) / SPREAD_WIDE;
}
// The place in a picture of the spread light whose depth is nearest to the one asked for: at an outline the middle of a pixel may lie on something else, or on nothing.
float4 under_near(Texture2D from, int2 p, float deep) {
    float4 best = from.Load(int3(p, 0));
    [branch] if (abs(best.a - deep) > .003) {
        [unroll] for (int k = 0; k < 9; ++k) {
            const float4 other = from.Load(int3(p + int2(k % 3 - 1, k / 3 - 1), 0));
            if (abs(other.a - deep) < abs(best.a - deep)) best = other;
        }
    }
    return best;
}
float4 PSSpread(float4 clip : SV_Position) : SV_Target {      // lineColor.xy: the way, one pixel long
    const int2 p = int2(clip.xy);
    float4 own = sourceMap.Load(int3(p, 0));
    if (own.a < UNDER_NONE) {            // just beyond the skin: the outline of the picture reads here too
        own = under_near(sourceMap, p, 1000);
        if (own.a < UNDER_NONE) return own;
    }
    const float pixel = skinSpread.x, reach = 3 * SPREAD_WIDE.r * skinSpread.z / pixel;   // in pixels
    if (reach < .75) return own;
    float3 parts = spread_part(0) * reach / (SPREAD_STEPS * SPREAD_STEPS), sum = own.rgb * parts;
    [loop] for (int k = 1; k <= SPREAD_STEPS; ++k) {
        const float t = (float)k / SPREAD_STEPS, far_ = reach * t * t, wide = 2 * reach * t / SPREAD_STEPS;   // close together near the place, wider apart far from it
        [unroll] for (int side = -1; side <= 1; side += 2) {
            const float4 there = sourceMap.Load(int3(p + int2(round(lineColor.xy * far_ * side)), 0));
            if (there.a > UNDER_NONE) {
                const float deep = there.a - own.a, along = far_ * pixel;
                const float3 part = spread_part((along * along + deep * deep) / (skinSpread.z * skinSpread.z)) * wide;
                sum += there.rgb * part;
                parts += part;
            }
        }
    }
    return float4(sum / max(parts, 1e-6), own.a);
}

static const float SKIN_SMOOTH = .002;     // relief finer than this, metres, is not carried by the light that spreads
float2 relief_smooth(float2 uv) {          // what is left of the relief without it: the picture read as if a pixel were so wide
    const float wide = max(1, SKIN_SMOOTH / max(skinSpread.x, 1e-6));
    return normalMap.SampleGrad(aniso, uv, along_x(uv) * wide, along_y(uv) * wide).xy * 2 - 1;
}
float3 skin_bent(Lit i, float3 flat_, float2 m) {
    const float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
    return normalize((t * m.x + b * m.y) * (dot(i.normal, flat_) < 0 ? -1 : 1) + flat_ * sqrt(saturate(1 - dot(m, m))));
}
static const float SKIN_SKY = gather.x > 0 ? sky : .15, SKIN_FLOOR = gather.x > 0 ? floorFill : .08, SKIN_SHEEN = gather.x > 0 ? gather.y : 3.6, SKIN_CRISP = 2.2;   // the light from round about that skin gets there: three times that of other things, or its shade is black and it looks like plastic (owner 2026-12-26)
static const float3 SKIN_DETAIL = float3(.63, .98, 1.15);   // how much of the fine relief is seen in the light of each colour: red has gone the farthest
static const float FABRIC_SKY = .28, FABRIC_FLOOR = .20;   // the same for cloth beside skin that is marked (extras.fabric), chosen by eye: with the light of the skin dark trunks were still a black hole between the legs
float skin_lamp(float3 n, float seen) { return keyIrradiance * seen * saturate((dot(n, keyDir) + .12) / 1.12) + PI * lerp(SKIN_FLOOR, SKIN_SKY, n.y * .5 + .5); }
float3 skin_in_studio(Lit i, float3 flat_, float3 n, float3 colour, float rough, float hollow) {
    const float mirrors = skin_mirrors(i.uv);
    const float seen = keyShadow(i.shadow) * relief_lit(keyDir), usual = gather.x > 0 ? 1 : keyIrradiance + PI * SKIN_SKY, meant = gather.x > 0 ? 1 : .9 * (keyIrradiance + PI * sky);
    float3 falls = skin_wrapped(n, flat_, keyDir);
    falls = lerp(falls, skin_grey(falls), .75 * smoothstep(.05, .55, dot(flat_, keyDir)));   // the red of the flesh belongs to the edge of the shade, not to the lit side
    float3 light = keyIrradiance * falls * skin_edge(seen) + PI * lerp(SKIN_FLOOR, SKIN_SKY, n.y * .5 + .5) * skin_edge(hollow);
    float3 bright = n;
    [branch] if (skinSpread.x > 0) {
        const float3 smooth_ = maps & MAP_NORMAL ? skin_bent(i, flat_, relief_smooth(i.uv)) : flat_;
        const float3 fine = lerp(1, clamp(skin_lamp(n, seen) / max(skin_lamp(smooth_, seen), 1e-6), .3, 2), SKIN_DETAIL);
        bright = normalize(smooth_ + (n - smooth_) * SKIN_CRISP);
        const float deep = dot(i.at, viewDir) - skinSpread.y;
        const float4 under = under_near(underSkin, int2(i.clip.xy), deep);
        if (under.a > UNDER_NONE && abs(under.a - deep) < .02) light = under.rgb * fine;
    }
    const float mirrored = lerp(SKIN_FLOOR, SKIN_SKY, smoothstep(-.3, .6, reflect(-viewDir, bright).y)) * (SKIN_F0 + .12 * pow(1 - saturate(dot(n, viewDir)), 5));
    return colour / PI * skin_evened(light, usual, meant, 1, .72) + ((gather.x > 0 ? skin_raised(SKIN_SHEEN, viewDir, keyDir) : SKIN_SHEEN) * keyIrradiance * skin_shine(bright, viewDir, keyDir, rough, .45) * seen + mirrored) * hollow * mirrors;
}

// What comes through a thin part from the lamp behind it: how long the light goes inside is read from the skin as the lamp sees it. Nothing where hair or cloth lies before the place it goes in.
float3 light_through(float3 at, float3 flat_) {
    const float4 p = mul(float4(at, 1), lightViewProj);
    const float4 four = skinFront.GatherRed(bilinear, float2(p.x * .5 + .5, .5 - p.y * .5));
    const float in_ = min(min(four.x, four.y), min(four.z, four.w)), metre = length(float3(lightViewProj._m02, lightViewProj._m12, lightViewProj._m22));
    const float before = shadowMap.SampleLevel(bilinear, float2(p.x * .5 + .5, .5 - p.y * .5), 0).x, free = 1 - smoothstep(.004, .015, (in_ - before) / metre);
    return in_ > p.z + .002 * metre ? 0 : .5 * exp(-(max(p.z - in_, 0) / metre + .0005) / SKIN_DEPTH) * saturate(-1.2 * dot(flat_, keyDir)) * free;
}
// The light that falls on skin and goes in: the lamp, with a little of its reach round the form, and what comes from round about. No colour of the skin, no shine.
float4 PSUnder(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;
    if (maps & MAP_COLOR) albedo *= baseMap.Sample(aniso, i.uv);
    if (alphaCutoff > 0) clip(albedo.a - alphaCutoff);
    const float side = front ? 1 : -1;
    const float3 flat_ = normalize(i.normal) * side;
    float3 n = flat_;
    float hollow = 1;
    if (maps & MAP_NORMAL) {
        n = skin_bent(i, flat_, relief_smooth(i.uv));
    }
    if (maps & MAP_AO) hollow = aoMap.Sample(aniso, i.uv).r;
    const float3 wrap = SKIN_WRAP * (gather.x > 0 ? lamp.w : .3);      // most of the way round a form is now the spreading itself
    const float3 falls = saturate((dot(n, keyDir) + wrap) / (1 + wrap));
    const float3 light = keyIrradiance * (falls * keyShadow(i.shadow) + light_through(i.at, flat_)) + PI * lerp(SKIN_FLOOR, SKIN_SKY, n.y * .5 + .5) * hollow;
    return float4(light, dot(i.at, viewDir) - skinSpread.y);
}

static bool cut_by_sample = false;   // PSCloth has done it already
float4 PSLit(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;
    if (maps & MAP_COLOR) albedo *= look(baseMap, i.uv);
    if (alphaCutoff > 0 && !cut_by_sample) clip(albedo.a - alphaCutoff);
    float side = front ? 1 : -1;
    float3 geometric = normalize(i.normal) * side, n = geometric;
    [branch] if (maps & MAP_EYE) return float4(encode(eye_in_studio(i, geometric)), 1);
    const float over = !(maps & MAP_OVER) ? 1 : gather.x > 0 ? albedo.a : 1 - encode((1 - albedo.a).xxx).x;   // alpha is told for linear light; this picture is encoded already
    float rough = roughness, metal = metallic, occlusion = 1;
    float3 dyed = 0;
    [branch] if ((maps & (MAP_DYE | MAP_HAIR)) == (MAP_DYE | MAP_HAIR)) dyed = hued(look(dyeMask, i.uv), albedo.rgb, rough, metal);
    [branch] if (maps & MAP_HAIR) return float4(encode(hair_in_studio(i, normalize(i.normal), albedo.rgb) + dyed * (gather.x > 0 ? lamp.x : 1)), over);   // its two faces have the light of the lock already
    if (maps & MAP_NORMAL) {
        float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
        float3 m;
        m.xy = relief_of(i.uv);
        m.z = sqrt(saturate(1 - dot(m.xy, m.xy)));
        n = normalize(t * side * m.x + b * side * m.y + geometric * m.z);
    }
    if (maps & MAP_ORM) { float3 orm = look(ormMap, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) occlusion = look(aoMap, i.uv).r;
    [branch] if (maps & MAP_TILED) lay_stone(i.at, geometric, i.uv, albedo.rgb, rough, occlusion, n);
    const float3 painted = albedo.rgb;   // what is skin and what is flesh is told by the paint, not by the hue on it
    const float bare = metal;
    [branch] if (maps & MAP_DYE) dyed = hued(look(dyeMask, i.uv), albedo.rgb, rough, metal);
    float3 bend = max(abs(ddx(geometric)), abs(ddy(geometric)));
    rough = min(max(rough, 0.0525) + max(bend.x, max(bend.y, bend.z)), 1);

    [branch] if (gather.x > 0) rough = sqrt(sqrt(rough * rough * rough * rough + gather.z));

    float3 diffuse = albedo.rgb * (1 - metal), f0 = lerp(0.04, albedo.rgb, metal);
    float3 h = normalize(keyDir + viewDir);
    float nl = saturate(dot(n, keyDir)), nv = saturate(dot(n, viewDir)), nh = saturate(dot(n, h)), vh = saturate(dot(viewDir, h));
    float a2 = pow(rough, 4), q = nh * nh * (a2 - 1) + 1;
    float D = a2 / (PI * q * q);
    float V = 0.5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-6);
    float fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
    float3 F = f0 * (1 - fresnel) + fresnel;
    float3 key = keyIrradiance * nl * keyShadow(i.shadow) * relief_lit(keyDir);
    [branch] if (gather.x > 0) { key *= lerp(1, occlusion, .6); F *= gather.w; }   // hollows that are finer than the shadows
    const bool fabric = maps & MAP_FABRIC && gather.x <= 0;
    float3 color = key * (diffuse / PI + D * V * F) + lerp(fabric ? FABRIC_FLOOR : floorFill, fabric ? FABRIC_SKY : sky, n.y * 0.5 + 0.5) * diffuse * occlusion;
    [branch] if (maps & MAP_SKIN) color = lerp(color, skin_in_studio(i, geometric, n, albedo.rgb, rough, occlusion), skin_here(painted, bare));
    [branch] if (maps & MAP_THIN) {   // a membrane before a lamp of the studio, where its colour is that of flesh and not of the bones in it; lineColor.x: how much comes through
        const float before = shadowMap.SampleLevel(bilinear, float2(i.shadow.x * .5 + .5, .5 - i.shadow.y * .5), 0).x, metre = length(float3(lightViewProj._m02, lightViewProj._m12, lightViewProj._m22));
        const float flesh = smoothstep(.45, .75, 1 - painted.g / max(painted.r, 1e-4));
        color += keyIrradiance / PI * lineColor.x * flesh * saturate(-dot(geometric, keyDir)) * exp(-max(i.shadow.z - before, 0) / metre / .008) * albedo.rgb * sqrt(saturate(albedo.rgb / max(albedo.r, 1e-4)));
    }
    float3 glow = emissive;
    if (maps & MAP_EMISSIVE) glow *= look(emissiveMap, i.uv).rgb;
    glow += dyed;
    [branch] if (gather.x > 0) glow *= lamp.x;   // once, not with every lamp
    return float4(encode(color + glow), over);
}

float4 PSLitRelief(Lit i, bool front : SV_IsFrontFace) : SV_Target {      // relief.hlsli
    const float2 flat_ = i.uv;
    relieved = true;
    const bool met = relief_met(i.at, normalize(i.normal), viewDir, i.clip.xy, i.uv);
    if (!front) i.uv = flat_; else if (!met) discard;
    return PSLit(i, front);
}

// Cloth is lit like everything else, but torn at each of the four samples of a pixel by itself: its edge and its loose threads are as soft as the outline of the body, not a staircase of whole pixels.
// The sheet is read for a quarter of the pixel; from far the edge is laid further out, as in leaf.hlsli, or thin threads would be lost in the mean.
#pragma warning(disable : 4000)   // the compiler takes the early returns of PSLit for a way out without a colour
struct Torn { float4 color : SV_Target; uint seen : SV_Coverage; };
Torn PSCloth(Lit i, bool front : SV_IsFrontFace) {
    Torn o;
    const float2 across = ddx(i.uv) * .5, down = ddy(i.uv) * .5;
    const float whole = baseColor.a * (1 + max(0, baseMap.CalculateLevelOfDetail(aniso, i.uv) - 1) * .22);
    o.seen = 0;
    [unroll] for (uint s = 0; s < 4; ++s) if (baseMap.SampleGrad(aniso, AT_SAMPLE(i.uv, s), across, down).a * whole > alphaCutoff) o.seen |= 1u << s;
    if (!o.seen) discard;
    cut_by_sample = true;
    o.color = PSLit(i, front);
    return o;
}

// ---- depth passes: the key's shadow map and the contact shadow (viewProj holds the pass's own projection)
Flat VSDepth(VertexIn v) {
    Flat o;
    o.clip = mul(float4(place(skin(v), float4(v.pos, 1)), 1), viewProj);
    o.uv = v.uv;
    return o;
}
void PSCutout(Flat i) { if (maps & MAP_COLOR) clip(baseMap.Sample(aniso, i.uv).a * baseColor.a - alphaCutoff); }
float4 PSContact(Flat i) : SV_Target {   // 1.5 at the floor, 0 at the top of the slab
    if (alphaCutoff > 0 && (maps & MAP_COLOR)) clip(baseMap.Sample(aniso, i.uv).a * baseColor.a - alphaCutoff);
    return saturate((1 - i.clip.z) * 1.5);
}

// ---- full-screen passes
Flat VSScreen(uint id : SV_VertexID) {
    Flat o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.clip = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
static const int SHADOW_SAMPLES = 16;
float2 PSMomentsV(Flat i) : SV_Target {
    float mean = 0, square = 0;
    for (int s = 0; s < SHADOW_SAMPLES; ++s) {
        float d = sourceMap.SampleLevel(bilinear, i.uv + float2(0, (s * 2.0 / (SHADOW_SAMPLES - 1) - 1) * 7 * shadowTexel), 0).x;
        mean += d; square += d * d;
    }
    mean /= SHADOW_SAMPLES;
    return float2(mean, sqrt(max(0, square / SHADOW_SAMPLES - mean * mean)));
}
float2 PSMomentsH(Flat i) : SV_Target {
    float mean = 0, square = 0;
    for (int s = 0; s < SHADOW_SAMPLES; ++s) {
        float2 d = sourceMap.SampleLevel(bilinear, i.uv + float2((s * 2.0 / (SHADOW_SAMPLES - 1) - 1) * 7 * shadowTexel, 0), 0).xy;
        mean += d.x; square += d.y * d.y + d.x * d.x;
    }
    mean /= SHADOW_SAMPLES;
    return float2(mean, sqrt(max(0, square / SHADOW_SAMPLES - mean * mean)));
}
float4 PSBlur(Flat i) : SV_Target {
    static const float w[5] = {0.1633, 0.1531, 0.12245, 0.0918, 0.051};
    float sum = sourceMap.SampleLevel(bilinear, i.uv, 0).x * w[0];
    for (int k = 1; k < 5; ++k)
        sum += (sourceMap.SampleLevel(bilinear, i.uv + lineColor.xy * k, 0).x + sourceMap.SampleLevel(bilinear, i.uv - lineColor.xy * k, 0).x) * w[k];
    return sum;
}

// ---- floor plane, lines, UV layout
Flat VSFloor(uint id : SV_VertexID) {
    Flat o;
    o.uv = float2(id & 1, id >> 1);
    float3 p = float3(floorRect.x + (o.uv.x - 0.5) * floorRect.w, floorRect.z, floorRect.y + (o.uv.y - 0.5) * floorRect.w);
    o.clip = mul(float4(p, 1), viewProj);
    return o;
}
float4 PSFloor(Flat i) : SV_Target { return float4(0, 0, 0, 0.7 * sourceMap.Sample(bilinear, i.uv).x); }

Flat VSLine(float3 pos : POSITION) {
    Flat o;
    o.clip = mul(float4(pos, 1), viewProj);
    o.uv = 0;
    return o;
}
Flat VSUv(VertexIn v) {
    Flat o;
    o.clip = mul(float4(v.uv, 0, 1), viewProj);
    o.uv = v.uv;
    return o;
}
float4 PSLine(Flat i) : SV_Target { return lineColor; }

// A texture as a picture, read through its UNORM view: all channels or one. lineColor: channel mask (red below 0: alpha),
// a = 2 for a two-channel normal; baseColor = tint.
Flat VSPicture(uint id : SV_VertexID) {
    Flat o;
    o.uv = float2(id & 1, id >> 1);
    o.clip = mul(float4(o.uv, 0, 1), viewProj);
    return o;
}
float4 picture(float2 uv) {
    float4 t = sourceMap.Sample(aniso, uv);
    if (lineColor.a > 1.5) t.z = sqrt(saturate(1 - dot(t.xy * 2 - 1, t.xy * 2 - 1))) * 0.5 + 0.5;
    float3 mask = lineColor.rgb;
    if (mask.x < 0) return float4(t.aaa, 1);
    return float4(mask.x + mask.y + mask.z > 1.5 ? t.rgb : dot(t.rgb, mask).xxx, 1);
}
float4 PSPicture(Flat i) : SV_Target { return picture(i.uv) * baseColor; }
BOUND Texture2DMS<float> depths SLOT(7);
// A studio of many lamps. PSStudio: what one of them gives, in its colour (lineColor.rgb), and its share of what is covered at all (lineColor.a).
float4 PSStudio(float4 clip : SV_Position) : SV_Target { return sourceMap.Load(int3(clip.xy, 0)) * lineColor; }
// All of them together, and how a film would see it: deep blacks that can still be read, light parts that run together slowly (the short form of the ACES curve by Narkowicz, 2015). lineColor: size, how much
// of a colour stays what it is in the bright parts, 1 / rounds.
float3 portrait_film(float3 x) { return saturate(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14)); }
float3 portrait_seen(float3 light) {
    const float3 c = light * baseColor.a;
    const float most = max(max(c.r, max(c.g, c.b)), 1e-6);
    return pow(max(lerp(portrait_film(c), c / most * portrait_film(most.xxx), lineColor.z), 0), 1 / 2.2);
}
float4 portrait_over(float3 seen, float covered, float4 clip) {
    const float2 off = (clip.xy / lineColor.xy - float2(.5, .42)) * float2(lineColor.x / lineColor.y, 1);
    const float3 behind = lerp(baseColor.rgb, emissive, smoothstep(0, 1.05, length(off)));
    seen += behind * (1 - covered);
    return float4(seen + (frac(52.9829189 * frac(dot(clip.xy, float2(.06711056, .00583715)))) - .5) / 255, 1);   // the grain keeps the background from falling into steps
}
// The film sees what covers a pixel, and only then is it laid over what is behind, in the share that it covers. The other way round a white hair against the light, many times as bright as the film can tell,
// fills a pixel of which it covers a tenth: the outline of a mane becomes a white staircase and short hairs become dots.
float4 PSPortrait(float4 clip : SV_Position) : SV_Target {
    const float4 sum = sourceMap.Load(int3(clip.xy, 0)) * lineColor.w;
    const float covered = saturate(sum.a);
    return portrait_over(portrait_seen(sum.rgb / max(covered, 1e-4)) * covered, covered, clip);
}
BOUND Texture2DMS<float4, 4> shares SLOT(7);
float4 share_seen(int2 at, int s) {   // times what it covers
    const float4 one = shares.Load(clamp(at, 0, int2(lineColor.xy) - 1), s);
    const float own = saturate(one.a);
    return float4(portrait_seen(one.rgb / max(own, 1e-4)) * own, own);
}
// The same of one picture with its samples: each is seen by itself, so that a bright hair before a dark one has a soft edge too. lineColor.w: something with hair. A hair is thinner than a pixel, and its four samples
// meet it here and there: dots instead of a fringe. At rest the many pictures make up for it; in motion the outline is seen through a wider window, the more of the background lies in that. What is inside stays sharp.
float4 PSPortraitShares(float4 clip : SV_Position) : SV_Target {
    static const float2 places[4] = {float2(-.125, -.375), float2(.375, -.125), float2(-.375, .125), float2(.125, .375)};
    const int2 at = int2(clip.xy);
    float4 seen = 0;
    int s;
    [unroll] for (s = 0; s < 4; ++s) seen += share_seen(at, s) / 4;
    [branch] if (lineColor.w > 0) {
        float around = 0;   // is there anything of an outline here at all?
        [unroll] for (s = 0; s < 4; ++s) around += saturate(shares.Load(clamp(at + int2(places[s].x > 0 ? 2 : -2, places[s].y > 0 ? 2 : -2), 0, int2(lineColor.xy) - 1), s).a);
        [branch] if (around + seen.a * 4 > 0 && around + seen.a * 4 < 7.99) {
            float4 wide = 0;
            float all = 0;
            for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) [unroll] for (s = 0; s < 4; ++s) {
                const float2 off = float2(x, y) + places[s];
                const float much = exp(-dot(off, off) / (2 * lineColor.w * lineColor.w));
                wide += share_seen(at + int2(x, y), s) * much;
                all += much;
            }
            wide /= all;
            seen = lerp(seen, wide, saturate((1 - wide.a) * 4));
        }
    }
    return portrait_over(seen.rgb, seen.a, clip);
}
float4 PSFade(float4 clip : SV_Position) : SV_Target { return float4(sourceMap.Load(int3(clip.xy, 0)).rgb, lineColor.x); }   // over another picture
float PSDepth(Flat i) : SV_Target { return depths.Load(int2(lineColor.xy), 0); }   // of one place of a picture
struct UiVertex { float4 clip : SV_Position; float4 color : COLOR0; float2 uv : TEXCOORD0; };
float4 PSPictureUi(UiVertex i) : SV_Target { return picture(i.uv) * i.color; }
