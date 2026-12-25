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
};
cbuffer Object : BLOCK(1) {
    float4 baseColor;
    float3 emissive;    float alphaCutoff;
    float metallic;     float roughness;       uint maps;         uint boneBase;
    float4 lineColor;                          // lines, blur direction (xy) and image channel mask
};
static const uint MAP_COLOR = 1, MAP_NORMAL = 2, MAP_ORM = 4, MAP_AO = 8, MAP_EMISSIVE = 16, MAP_SKIN = 32, MAP_TILED = 64, MAP_EYE = 128, MAP_HAIR = 256;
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
#include "tiling.hlsli"
#include "eye.hlsli"
#include "hair.hlsli"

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
    light += keyIrradiance * lerp(.35, 1, seen) * hollow * eye_shine(wet, viewDir, keyDir, lerp(.17, .10, e.iris));   // the lid never takes the whole window away
    // the window of the studio: a light that only the eye mirrors, over the shoulder of the viewer, as a photographer sets it; without it an eye under a brow looks dull
    const float3 r = reflect(-viewDir, n), right = normalize(cross(float3(0, 1, 0), viewDir));
    const float2 off = abs(float2(dot(r, right), dot(r, cross(viewDir, right))) - float2(-.34, .36)) - float2(.10, .14);
    light += keyIrradiance * .16 * (1 - smoothstep(-.02, .03, max(off.x, off.y))) * step(0, dot(r, viewDir)) * e.iris * hollow;
    return light + eye_mirror(n, viewDir) * lerp(floorFill, sky, smoothstep(-.1, .6, reflect(-viewDir, n).y)) * hollow;
}
float3 hair_in_studio(Lit i, float3 n, float3 colour) {
    const float hollow = maps & MAP_AO ? aoMap.Sample(aniso, i.uv).r : 1;
    return keyIrradiance * keyShadow(i.shadow) * hair_lamp(normalize(i.tangent.xyz), n, viewDir, keyDir, colour, roughness, hair_own(i.uv)) + lerp(floorFill, sky, n.y * .5 + .5) * colour * hollow;
}

static bool cut_by_sample = false;   // PSCloth has done it already
float4 PSLit(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;
    if (maps & MAP_COLOR) albedo *= baseMap.Sample(aniso, i.uv);
    if (alphaCutoff > 0 && !cut_by_sample) clip(albedo.a - alphaCutoff);
    float side = front ? 1 : -1;
    float3 geometric = normalize(i.normal) * side, n = geometric;
    [branch] if (maps & MAP_EYE) return float4(encode(eye_in_studio(i, geometric)), 1);
    [branch] if (maps & MAP_HAIR) return float4(encode(hair_in_studio(i, normalize(i.normal), albedo.rgb)), 1);   // its two faces have the light of the lock already
    if (maps & MAP_NORMAL) {
        float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
        float3 m;
        m.xy = normalMap.Sample(aniso, i.uv).xy * 2 - 1;
        m.z = sqrt(saturate(1 - dot(m.xy, m.xy)));
        n = normalize(t * side * m.x + b * side * m.y + geometric * m.z);
    }
    float rough = roughness, metal = metallic, occlusion = 1;
    if (maps & MAP_ORM) { float3 orm = ormMap.Sample(aniso, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) occlusion = aoMap.Sample(aniso, i.uv).r;
    [branch] if (maps & MAP_TILED) lay_stone(i.at, geometric, i.uv, albedo.rgb, rough, occlusion, n);
    float3 bend = max(abs(ddx(geometric)), abs(ddy(geometric)));
    rough = min(max(rough, 0.0525) + max(bend.x, max(bend.y, bend.z)), 1);

    float3 diffuse = albedo.rgb * (1 - metal), f0 = lerp(0.04, albedo.rgb, metal);
    float3 h = normalize(keyDir + viewDir);
    float nl = saturate(dot(n, keyDir)), nv = saturate(dot(n, viewDir)), nh = saturate(dot(n, h)), vh = saturate(dot(viewDir, h));
    float a2 = pow(rough, 4), q = nh * nh * (a2 - 1) + 1;
    float D = a2 / (PI * q * q);
    float V = 0.5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-6);
    float fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
    float3 F = f0 * (1 - fresnel) + fresnel;
    float3 key = keyIrradiance * nl * keyShadow(i.shadow);
    float3 color = key * (diffuse / PI + D * V * F) + lerp(floorFill, sky, n.y * 0.5 + 0.5) * diffuse * occlusion;
    float3 glow = emissive;
    if (maps & MAP_EMISSIVE) glow *= emissiveMap.Sample(aniso, i.uv).rgb;
    return float4(encode(color + glow), 1);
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
    [unroll] for (uint s = 0; s < 4; ++s) if (baseMap.SampleGrad(aniso, EvaluateAttributeAtSample(i.uv, s), across, down).a * whole > alphaCutoff) o.seen |= 1u << s;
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
float PSDepth(Flat i) : SV_Target { return depths.Load(int2(lineColor.xy), 0); }   // of one place of a picture
struct UiVertex { float4 clip : SV_Position; float4 color : COLOR0; float2 uv : TEXCOORD0; };
float4 PSPictureUi(UiVertex i) : SV_Target { return picture(i.uv) * i.color; }
