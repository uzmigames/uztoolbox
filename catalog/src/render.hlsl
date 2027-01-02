// The mode "render" of the catalogue (owner 2026-12-24: "pra eu ve com iluminacoa e a porra toda, sombra, etc" - so that I see it with lighting, shadows and everything): the model out of
// doors. A sun with a soft shadow; the sky of a real atmosphere, whose light is stopped by what stands in its way, from 32 sides; the light that ground and walls throw back, found in the
// picture itself; a ground of our own photographs with grass on it; clouds and hills far behind; the curve of AgX.
// The studio of shaders.hlsl is what the maps are judged by, and stays as it is. This one is for looking. Metres, Y up, linear light.
#include "shaders.hlsl"
#include "skin.hlsli"

static const uint SKY = 32;
cbuffer Day : BLOCK(2) {
    float3 eye;         float sunWidth;    // the tangent of half the angle the sun is wide
    float3 sunWay;      float turn;        // to the sun; which picture of the same view this is
    float3 sunLight;    float skies;       // on a surface that faces it; how many sides of the sky are drawn so far
    float2 size;        float hazeFar;     // of the picture; metres to where the haze has taken most of a thing
    float ground;                          // its height
    float2 planes;      float meadow;      // the nearest and farthest that is drawn; 1: grass, 0: trodden earth
    float reach;                           // half the diagonal of the model
    float cover;        float pictures;    // how much of the sky the clouds take; 1: there are photographs of the ground
    float before;       float nothing_;    // pictures of this view so far
    float3 earth;       float ownGround;   // the colour of the ground; 1: the scene has a ground of its own, ours lies below it
    float3 openSky;     float exposure;    // what the whole sky throws on level ground
    float3 across;      float middleX;     // of the picture, as long as half of it is wide one metre before the eye; the middle of the model
    float3 upward;      float middleZ;
    float3 ahead;       float glow;        // how bright what shines by itself is
    float4 sunU, sunV, sunD, sunSpan;      // world to the place in the map; metres behind its front. Span: one over its width and height, its depth, one texel, in metres
    float4 underU, underV, underD, underSpan;   // the same map, seen from below: how high over the ground the lowest thing hangs
    float4 skyU[SKY], skyV[SKY], skyD[SKY], skySpan[SKY], skyLight[SKY];
};
BOUND Texture2D<float> sunMap SLOT(8);
BOUND Texture2DArray<float> skyMap SLOT(9);
BOUND Texture2DMS<float4, 4> drawn SLOT(10);
BOUND Texture2D<float4> averaged SLOT(11);
BOUND Texture2D<float4> halo SLOT(12);
BOUND Texture2DMS<float, 4> depthSeen SLOT(13);
BOUND Texture2D<float4> lastPicture SLOT(14);   // as PSAverage leaves it
BOUND Texture2D<float4> skyPicture SLOT(15);    // across: 0 to 180 degrees round from the sun; down: the root of the height
BOUND Texture2DArray<float4> groundColour SLOT(16);   // grass, earth, gravel
BOUND Texture2DArray<float4> groundShape SLOT(17);    // slope to the two sides, height, roughness
BOUND Texture2D<float> underMap SLOT(18);
SamplerState outside : register(s2);       // the nearest texel; beyond the edge nothing stands in the way

float most(float3 c) { return max(c.r, max(c.g, c.b)); }

float3 light_of(float3 held) { return held / max(1 - most(held), 5e-4); }
float3 sky_at(float3 d, float blur) {      // blur: a rough surface mirrors it softly
    const float2 flat_ = d.xz / max(length(d.xz), 1e-4), sun = sunWay.xz / max(length(sunWay.xz), 1e-4);
    const float2 uv = float2(acos(clamp(dot(flat_, sun), -.9999, .9999)) / PI, sqrt(saturate(d.y)));
    return lerp(skyPicture.SampleLevel(bilinear, (uv * float2(127, 63) + .5) / float2(128, 64), 0).rgb, openSky / PI, saturate(blur * blur * .8));
}

float speck(float2 p) {   // Dave Hoskins: hash without sine. EXACT: two cells side by side must get the same number for the corner they share, however it was reached
    EXACT float3 q = frac(p.xyx * .1031);
    q += dot(q, q.yzx + 33.33);
    EXACT float one = frac((q.x + q.y) * q.z);
    return one;
}
float patches(float2 p) {   // smooth, 0 to 1
    const float2 c = floor(p), f = p - c, w = f * f * (3 - 2 * f);
    EXACT float2 right = c + float2(1, 0), above = c + float2(0, 1), both = c + 1;
    return lerp(lerp(speck(c), speck(right), w.x), lerp(speck(above), speck(both), w.x), w.y);
}
float many(float2 p, uint often) {   // patches of patches, 0 to 1
    float sum = 0, share = .5;
    [loop] for (uint k = 0; k < often; ++k) {
        sum += patches(p) * share;
        p = float2(p.x * .8 - p.y * .6, p.x * .6 + p.y * .8) * 2.03 + 17.3;
        share *= .5;
    }
    return sum;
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
float2 sun_looked(float3 at, float3 flat_, float around, float softest) {   // and, in metres, how wide the edge of the shadow is there. softest: how wide it is at least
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
    if (found == 0) return float2(1, 0);
    const float wide = max(max(sunWidth * height / found, 2 * texel), softest);   // never so sharp that the texels of the map are seen
    float shut = 0;
    [loop] for (uint j = 0; j < 16; ++j) {
        float2 o;
        sincos(j * 2.3999632 + around * 2 * PI, o.y, o.x);
        o *= sqrt((j + .5) / 16) * wide;
        const float d = sunMap.SampleLevel(outside, uv + o * sunSpan.xy, 0);
        shut += d < 1 && deep - d * sunSpan.z > max(0, dot(rise, o)) + texel;
    }
    return float2(1 - shut / 16, wide);
}
// The four pixels of a quad share what they found only where the edge is wider than they are: across a narrow one that would make stairs of two pixels.
float sun_seen(float3 at, float3 flat_, float around, float2 pixel, float softest = 0) {
    const float2 own = sun_looked(at, flat_, around, softest);
    return lerp(own.x, quad_mean(own.x, pixel).x, saturate(own.y / max(length(ddx(at)), length(ddy(at))) - 1));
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

// The light that comes from what stands around, and the finer shade: a few ways out of the surface are followed through the depth of the picture. What a way meets gives its light, as the
// last picture of the same view shows it, so that light goes on from wall to wall. A way that meets nothing and leads down ends on the ground.
struct Around { float3 light; float free; };   // thrown back at the surface; how much of its nearest surroundings is open
float away_of(float z) { return planes.x * planes.y / max(planes.y - z * (planes.y - planes.x), 1e-6); }
float3 ground_light(float3 at, float3 d, float2 e, uint k) {
    const float fall = max(0, at.y - ground) / max(-d.y, .02);
    const float4 g = float4(at.x + d.x * fall, ground, at.z + d.z * fall, 1);
    const float s = sunMap.SampleLevel(outside, float2(dot(sunU, g), dot(sunV, g)), 0);
    const float sunny = s < 1 && dot(sunD, g) - s * sunSpan.z > sunSpan.w * 3 ? 0 : 1;
    float seen = 0, all = 0;
    [unroll] for (uint j = 0; j < 2; ++j) {
        const uint i = (uint)(e.y * 97 + j * 13 + k * 7) % max(1u, (uint)skies);
        const float h = skyMap.SampleLevel(outside, float3(dot(skyU[i], g), dot(skyV[i], g), i), 0);
        all -= skyD[i].y;
        seen -= h < 1 && dot(skyD[i], g) - h * skySpan[i].z > skySpan[i].w * 3 ? 0 : skyD[i].y;
    }
    return earth * (sunLight * sunWay.y * sunny + openSky * seen / all) / PI;
}
static const uint WAYS = 3, STEPS = 10;
Around around(float3 at, float3 flat_, float3 n, float3 u, float open) {
    const float nearest = skySpan[0].w * 10, longest = clamp(reach * .35, nearest * 2, 6);
    const float3 guess = earth * (sunLight * sunWay.y * .35 + openSky) / PI * .7;   // of the first picture, which has no last one
    const float3 start = at + flat_ * (.0008 * length(eye - at) + skySpan[0].w * .02);
    float3 sum = 0;
    float shut = 0;
    [loop] for (uint k = 0; k < WAYS; ++k) {
        const float3 e = frac(u + k * float3(.7548777, .5698403, .6180340));
        float3 d;
        d.y = 1 - 2 * e.x;
        sincos(e.y * 2 * PI, d.z, d.x);
        d.xz *= sqrt(saturate(1 - d.y * d.y));
        d = normalize(n * 1.001 + d);
        bool met = false;
        [loop] for (uint i = 0; i < STEPS && !met; ++i) {
            const float x = (i + .15 + .85 * e.z) / STEPS, t = longest * x * x * x;
            const float4 q = mul(float4(start + d * t, 1), viewProj);
            if (q.w <= planes.x) break;
            const float2 at_ = float2(q.x, -q.y) / q.w * .5 + .5;
            if (any(at_ <= 0) || any(at_ >= 1)) break;
            const float behind = q.w - away_of(depthSeen.Load((int2)(at_ * size), 0));
            if (behind > t * .04 + q.w * .0006 && behind < t * .6 + nearest * .15) {
                met = true;
                shut += 1 - smoothstep(nearest * .5, nearest, t);
                float3 there = guess;
                [branch] if (before > 0) there = min(light_of(lastPicture.Load(int3(at_ * size, 0)).rgb), 8);
                sum += there;
            }
        }
        if (!met && d.y < -.02) sum += ownGround > 0 ? earth * (sunLight * sunWay.y + openSky) / PI * lerp(.1, .7, open) : ground_light(at, d, e.xy, k);
    }
    Around o;
    o.light = sum / WAYS;
    o.free = 1 - shut / WAYS;
    return o;
}
float3 hazed(float3 light, float3 at) {   // the air between, from where the model ends
    const float3 way = at - eye;
    const float far = max(0, length(way) - planes.x * 50 - reach);
    return lerp(sky_at(normalize(float3(way.x, .02 * length(way), way.z)), 0), light, exp(-pow(max(far / hazeFar, 1e-6), 1.3)));
}

// ---- photographs of ground

float3 muted(float3 c, float keep) { return lerp(dot(c, float3(.2126, .7152, .0722)), c, keep); }
// A photograph laid out without its repetition showing: two places of it, chosen patch by patch (Inigo Quilez, "texture repetition").
struct Bit { float3 colour; float4 shape; };
Bit photograph(uint which, float2 p, float2 dx, float2 dy, float patch_) {
    const float index = patch_ * 8, i = floor(index), f = smoothstep(.2, .8, index - i);
    const float2 a = sin(float2(3, 7) * i), b = sin(float2(3, 7) * (i + 1));
    Bit o;
    o.colour = lerp(groundColour.SampleGrad(aniso, float3(p + a, which), dx, dy).rgb, groundColour.SampleGrad(aniso, float3(p + b, which), dx, dy).rgb, f);
    o.shape = lerp(groundShape.SampleGrad(aniso, float3(p + a, which), dx, dy), groundShape.SampleGrad(aniso, float3(p + b, which), dx, dy), f);
    return o;
}
// The ground of a whole country has few texels for a metre. Seen from near, the grain comes from the photographs, and the map keeps its tones.
void grained(float3 at, float texel, float2 dx, float2 dy, inout float3 colour, inout float3 n, inout float rough) {
    const float coarse = smoothstep(.006, .016, texel) * smoothstep(.55, .8, n.y) * smoothstep(.35, .6, rough);
    if (coarse <= 0) return;
    const float green = saturate((colour.g - colour.r * .95) / max(max(colour.g, colour.r), 1e-3) * 7 + .5), patch_ = patches(at.xz * .23);
    const Bit grass = photograph(0, at.xz / 2.5, dx / 2.5, dy / 2.5, patch_), soil = photograph(1, at.xz / 2.2 + .37, dx / 2.2, dy / 2.2, patch_);
    const float g = saturate((green - .5) * 2 + (grass.shape.z - soil.shape.z) + .5);
    const float3 whole = lerp(soil.colour / groundColour.SampleLevel(aniso, float3(.5, .5, 1), 12).rgb, grass.colour / groundColour.SampleLevel(aniso, float3(.5, .5, 0), 12).rgb, g);
    const float4 shape = lerp(soil.shape, grass.shape, g);
    colour *= lerp(1, clamp(whole, .25, 2.4), coarse * .9);
    n = normalize(n + float3(shape.x * 2 - 1, 0, shape.y * 2 - 1) * coarse);
    rough = lerp(rough, shape.w, coarse * .6);
}

// ---- the model

struct Stood {
    float4 clip : SV_Position; float3 at : POSITION0; float3 normal : NORMAL; float4 tangent : TANGENT; float2 uv : TEXCOORD0;
};
Stood VSDay(VertexIn v) {
    Stood o;
    const Bone m = skin(v);
    o.at = place(m, float4(v.pos, 1));
    o.normal = faced(v);
    o.tangent = float4(place(m, float4(v.tangent.xyz, 0)), v.tangent.w);
    o.uv = v.uv;
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
}
#include "leaf.hlsli"
void PSDayCut(Stood i) { if (maps & MAP_COLOR) clip(leaf_edge(baseMap.Sample(aniso, i.uv).a, i.uv) * baseColor.a - alphaCutoff); }

// Bare skin (skin.hlsli): the same sun, sky and bounce, but what they add up to is held near the light in which skin looks best, whatever the weather is.
float3 on_skin(float3 at, float3 flat_, float3 n, float3 v, float3 colour, float rough, float hollow, float4 parts, float3 back, float around_, float2 pixel, float mirrors) {
    float3 light = hollow * open_sky(normalize(lerp(n, flat_, .5))) * parts.rgb + lerp(hollow, 1, .5) * back * PI;
    const float3 r = reflect(-v, n);
    float3 shine = lerp(openSky / PI, sky_at(r, max(rough, .6)), smoothstep(-.3, .3, r.y)) * (SKIN_F0 + .12 * pow(1 - saturate(dot(n, v)), 5)) * parts.a * hollow;
    [branch] if (any(sunLight > 0)) {
        // looked at from a little off the skin and turned to the sun, or the far side of every rounding would lie in its own hard shadow
        const float3 turned = normalize(flat_ + sunWay * max(0, .3 - dot(flat_, sunWay)));
        const float seen = sun_seen(at + flat_ * .003, turned, around_, pixel, .006);
        const float4 inside = float4(at - flat_ * .001, 1);
        const float first = sunMap.SampleLevel(outside, float2(dot(sunU, inside), dot(sunV, inside)), 0);
        light += sunLight * (skin_wrapped(n, flat_, sunWay) * skin_edge(seen) + skin_through(flat_, sunWay, max(0, dot(sunD, inside) - first * sunSpan.z)));
        shine += sunLight * skin_shine(n, v, sunWay, rough) * seen * hollow;
    }
    return skin_grey(colour) * pow(abs(colour / max(skin_grey(colour), 1e-4)), 1.07) * skin_evened(light, .6 * skin_grey(openSky + sunLight), 1.15 * PI / exposure, .68, .25) / PI + shine * .6 * mirrors;
}

// An eye and hair of a player (eye.hlsli, hair.hlsli). Like skin they are held near the light in which the face looks best, or a face in the shade would have white eyes, and black ones in the sun.
float3 on_eye(Stood i, float3 n, float3 v, float4 parts, float3 back, float around_, float turn) {
    float3 colour; float2 relief; float hollow;
    const Eye e = eye_of(i.uv, i.tangent.xyz, n, v, colour, relief, hollow);
    hollow = min(hollow, lerp(1, around_, .85));
    const float3 wet = eye_white(e, n, relief), r = reflect(-v, n);
    float3 light = hollow * open_sky(n) * parts.rgb + lerp(hollow, 1, .5) * back * PI;
    float3 shine = lerp(openSky / PI, sky_at(r, .12), smoothstep(-.3, .1, r.y)) * eye_mirror(n, v) * lerp(.45, 1, parts.a) * hollow * lerp(1, .55, e.iris);   // the open sky over an iris would make its pupil grey: brow and lashes stand before it
    [branch] if (any(sunLight > 0)) {
        const float seen = sun_seen(i.at, n, turn, i.clip.xy);
        light += sunLight * eye_matt(e, n, relief, sunWay) * skin_edge(seen);
        shine += min(sunLight * eye_shine(wet, v, sunWay, lerp(.17, .11, e.iris)) * lerp(.15, 1, seen) * hollow, 6 / exposure);
    }
    colour *= lerp(1, 1.3, e.iris);
    return skin_grey(colour) * colour / max(skin_grey(colour), 1e-4) * skin_evened(light, .6 * skin_grey(openSky + sunLight), 1.05 * PI / exposure, .68, .25) / PI + shine;
}
float3 on_hair(Stood i, float3 n, float3 v, float3 colour, float hollow, float4 parts, float3 back, float turn) {
    const float3 t = normalize(i.tangent.xyz);
    const float open = maps & MAP_STRAND ? hair_open(i.tangent.w) : 1, deep = hair_deep(open, colour), ao = hollow;
    hollow *= deep;
    float3 falls = hollow * open_sky(n) * parts.rgb + lerp(hollow, 1, .5) * back * PI;
    float3 light = colour * (hollow * open_sky(n) * parts.rgb / PI + lerp(hollow, 1, .5) * back);
    const float3 over = normalize(n + t * -.25);
    Strand s = {0, 0};
    [branch] if (maps & MAP_STRAND) s = strand_of(i.uv);
    light += (maps & MAP_STRAND ? hair_lamp_strand(t, n, v, over, colour, roughness, s, lineColor, open) : hair_lamp(t, n, v, over, colour, roughness, hair_own(i.uv))) * open_sky(over) * parts.rgb * ao * .8;   // the sky as one wide lamp over the lock
    [branch] if (any(sunLight > 0)) {
        const float3 sun = sunLight * sun_seen(i.at, n, turn, i.clip.xy);
        falls += sun * deep * saturate(dot(n, sunWay) * .6 + .4);
        light += sun * (maps & MAP_STRAND ? hair_lamp_strand(t, n, v, sunWay, colour, roughness, s, lineColor, open) : hair_lamp(t, n, v, sunWay, colour, roughness, hair_own(i.uv)));
    }
    return light * skin_evened(falls, .6 * skin_grey(openSky + sunLight), 1.85 * PI / exposure, .68, .25) / SKIN_WARM / max(falls, 1e-5);
}

float4 PSDay(Stood i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;   // the surface: as PSLit reads it
    if (maps & MAP_COLOR) albedo *= look(baseMap, i.uv);
    if (alphaCutoff > 0) clip(leaf_edge(albedo.a, i.uv) - alphaCutoff);
    const float side = front || (maps & MAP_HAIR) ? 1 : -1;   // hair: its two faces have the light of the lock already, and behind a card lies the body
    const float3 smooth_ = normalize(i.normal) * side;
    float3 n = smooth_;
    if (maps & MAP_NORMAL) {
        const float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
        float3 m;
        m.xy = relief_of(i.uv);
        m.z = sqrt(saturate(1 - dot(m.xy, m.xy)));
        n = normalize(t * side * m.x + b * side * m.y + smooth_ * m.z);
    }
    float rough = roughness, metal = metallic, hollow = 1;
    if (maps & MAP_ORM) { const float3 orm = look(ormMap, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) hollow = look(aoMap, i.uv).r;
    [branch] if (maps & MAP_LEAF) return on_leaf(i, albedo.rgb, smooth_, n, rough, hollow);
    [branch] if (maps & MAP_TILED) lay_stone(i.at, smooth_, i.uv, albedo.rgb, rough, hollow, n);
    const float3 atX = ddx(i.at), atY = ddy(i.at);
    [branch] if (pictures > 0 && ownGround > 0 && (maps & (MAP_COLOR | MAP_TILED)) == MAP_COLOR) grained(i.at, max(length(atX), length(atY)) / exp2(baseMap.CalculateLevelOfDetailUnclamped(aniso, uv_of_mesh(i.uv))), atX.xz, atY.xz, albedo.rgb, n, rough);
    const float3 painted = albedo.rgb;
    const float bare = metal;
    float3 dyed = 0;
    [branch] if (maps & MAP_DYE) dyed = hued(look(dyeMask, i.uv), albedo.rgb, rough, metal);
    const float3 bendX = ddx(n), bendY = ddy(n);   // relief finer than a pixel makes a surface rougher, not full of sparks (Tokuyoshi and Kaplanyan 2019)
    rough = max(rough, .06);
    rough = sqrt(sqrt(saturate(rough * rough * rough * rough + min(.5 * (dot(bendX, bendX) + dot(bendY, bendY)), .18))));

    const bool ball = (maps & MAP_EYE) != 0, strands = (maps & MAP_HAIR) != 0;
    const float3 v = normalize(eye - i.at), diffuse = albedo.rgb * (1 - metal), f0 = lerp(.04, albedo.rgb, metal);
    const float3 u = chance(i.clip.xy), r = reflect(-v, n);
    const float nv = max(saturate(dot(n, v)), 1e-3), a2 = pow(rough, 4);

    const Seen sky = sky_around(i.at, smooth_, n, r, rough, u);
    const float4 parts = quad_mean(float4(sky.sky, sky.mirror), i.clip.xy);
    const float open = dot(parts.rgb, 1. / 3);
    const Around near_ = around(i.at, smooth_, n, u.yzx, open);
    const float4 back = quad_mean(float4(near_.light, near_.free), i.clip.xy);
    hollow = min(hollow, lerp(1, back.a, .85));
    float3 light = diffuse * (hollow * open_sky(n) * parts.rgb / PI + lerp(hollow, 1, .5) * back.rgb);

    // what a mirror sees: the sky, or the ground below it
    const float4 k = rough * float4(-1, -.0275, -.572, .022) + float4(1, .0425, 1.04, -.04);   // Karis: the reflectance of GGX, scale and offset of f0
    const float2 split = float2(-1.04, 1.04) * (min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y) + k.zw;
    const float edge = .04 + .5 * rough;
    const float3 mirror = lerp(earth * (sunLight * sunWay.y + openSky) / PI * lerp(.2, 1, open), sky_at(r, rough), smoothstep(-edge, edge, r.y));
    light += mirror * (f0 * split.x + split.y) * parts.a * lerp(1, hollow, .7);

    [branch] if (any(sunLight > 0)) {
        const float nl = saturate(dot(n, sunWay)), seen = sun_seen(i.at, smooth_, u.x, i.clip.xy) * relief_lit(sunWay);
        const float3 h = normalize(sunWay + v);
        const float nh = saturate(dot(n, h)), vh = saturate(dot(v, h)), q = nh * nh * (a2 - 1) + 1;
        const float D = a2 / (PI * q * q), V = .5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-5);
        const float fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
        light += sunLight * nl * seen * (diffuse / PI + D * V * (f0 * (1 - fresnel) + fresnel));
    }
    [branch] if (ball) light = on_eye(i, smooth_, v, parts, back.rgb, back.a, u.x);
    [branch] if (strands) light = on_hair(i, normalize(i.normal), v, albedo.rgb, hollow, parts, back.rgb, u.x);
    [branch] if (maps & MAP_SKIN) light = lerp(light, on_skin(i.at, smooth_, n, v, albedo.rgb, rough, hollow, parts, back.rgb, u.x, i.clip.xy, skin_mirrors(i.uv)), skin_here(painted, bare));
    float3 shine = emissive * glow;
    if (maps & MAP_EMISSIVE) shine *= look(emissiveMap, i.uv).rgb;
    return float4(min(max(hazed(light + shine + dyed * glow, i.at), 0), 2000), 1);
}

// ---- the ground and the sky behind it

struct Lies { float4 clip : SV_Position; float3 at : POSITION0; };
Lies VSGround(uint id : SV_VertexID) {
    Lies o;
    const float wide = max(reach * 150, 6000);
    o.at = float3(middleX + ((id & 1) * 2. - 1) * wide, ground, middleZ + ((id >> 1) * 2. - 1) * wide);
    o.clip = mul(float4(o.at, 1), viewProj);
    return o;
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

float hangs(float2 p) {   // how high over the ground the lowest thing is, metres
    const float4 g = float4(p.x, ground, p.y, 1);
    const float d = underMap.SampleLevel(outside, float2(dot(underU, g), dot(underV, g)), 0);
    return d < 1 ? d * underSpan.z - dot(underD, g) : 1000;
}
float trodden(float2 p) {   // 0 to 1: beside what stands on the ground nothing grows, and people walk there
    float sum = 0;
    [unroll] for (uint k = 0; k < 8; ++k) {
        float2 o;
        sincos(k * 2.3999632, o.y, o.x);
        sum += hangs(p + o * (.25 + .22 * k) * clamp(reach * .12, .1, 1.5)) < .5;
    }
    return sum / 8;
}
float grows(float2 p) {   // 0 bare earth, 1 thick grass
    const float wild = many(p * .11, 3) / .875, fine = many(p * .9 + 40, 3) / .875;
    return meadow * saturate((wild * .75 + fine * .45 - .29 - .85 * trodden(p)) * 5);
}

float3 grass_tint(float broad) { return lerp(float3(1.12, .98, .80), float3(.74, .86, .72), saturate(broad * 1.8 - .4)); }

void PSDayReliefCut(Stood i, bool front : SV_IsFrontFace) { if (!relief_met(i.at, normalize(i.normal), normalize(eye - i.at), i.clip.xy, i.uv) && front) discard; }
float4 PSDayRelief(Stood i, bool front : SV_IsFrontFace) : SV_Target {      // relief.hlsli
    const float2 flat_ = i.uv;
    relieved = true;
    const bool met = relief_met(i.at, normalize(i.normal), normalize(eye - i.at), i.clip.xy, i.uv);
    if (!front) i.uv = flat_; else if (!met) discard;      // where the depth is empty this would be drawn all the same
    return PSDay(i, front);
}
float4 PSGround(Lies i) : SV_Target {
    const float2 p = i.at.xz / reach;
    const float pixel = max(length(ddx(p)), length(ddy(p)));
    float3 colour, n = float3(0, 1, 0);
    float rough = 1, deep = 1;
    [branch] if (pictures > 0) {
        const float2 q = i.at.xz / 2.5, dx = ddx(q), dy = ddy(q);
        const float patch_ = patches(i.at.xz * .23), green = grows(i.at.xz), stones = saturate(many(i.at.xz * .31 + 9, 3) * 4 - 1.6);
        const Bit grass = photograph(0, q, dx, dy, patch_), soil = photograph(1, q * 1.13 + .37, dx * 1.13, dy * 1.13, patch_), grit = photograph(2, q, dx, dy, patch_);
        const float g1 = saturate((stones - .5 + (grit.shape.z - soil.shape.z)) * 4 + .5);
        const float3 bed = muted(lerp(soil.colour, grit.colour, g1), .72);
        const float4 bedShape = lerp(soil.shape, grit.shape, g1);
        const float g0 = saturate((green - .5) * 2.2 + (grass.shape.z - bedShape.z) + .5);   // the blades stand out of the earth where both meet
        const float4 shape = lerp(bedShape, grass.shape, g0);
        const float broad = many(i.at.xz * .037 + 3, 4) / .94;
        colour = lerp(bed * 1.3, muted(grass.colour, .66) * grass_tint(broad), g0) * lerp(.72, 1.28, broad) * lerp(1, lerp(.74, 1.2, many(i.at.xz * 1.3 + 21, 3) / .875), .8 * g0);
        n = normalize(float3((shape.xy * 2 - 1) * 1.3, 1).xzy);
        rough = shape.w;
        deep = lerp(.45, 1, saturate(shape.z * 1.6));
    } else {
        const float step_ = max(.004, pixel), tone = bare(p, pixel), rises = (tone - bare(p + normalize(sunWay.xz) * step_, pixel)) / step_;   // towards the sun: that side is lit
        colour = earth * (1 + .36 * tone) * lerp(float3(.96, 1, 1.06), float3(1.05, 1, .92), saturate(tone * .8 + .5));
        n.xz = normalize(sunWay.xz) * clamp(rises * .012, -.22, .22);
    }
    const float3 up = float3(0, 1, 0), u = chance(i.clip.xy), v = normalize(eye - i.at);
    float4 sky = quad_mean(float4(sky_around(i.at, up, up, up, 1, u).sky, 0), i.clip.xy);
    [branch] if (any(sunLight > 0)) sky.a = sun_seen(i.at, up, u.x, i.clip.xy);
    const Around near_ = around(i.at, up, n, u.yzx, dot(sky.rgb, 1. / 3));
    const float4 back = quad_mean(float4(near_.light, near_.free), i.clip.xy);
    float3 light = colour * (deep * back.a * openSky * sky.rgb / PI + back.rgb + sunLight * max(dot(n, sunWay), 0) * sky.a * lerp(.75, 1, deep) / PI);
    const float edge = pow(1 - saturate(dot(n, v)), 5) * (1 - rough) * (1 - rough);
    light += sky_at(reflect(-v, n), rough) * edge * sky.rgb;
    return float4(hazed(light, i.at), 1);
}

// Grass: blades without a buffer. Every call draws the cells of one ring round the eye; a ring farther out has cells twice as large and blades twice as wide. A cell always gets the same
// blade, so that nothing moves when the eye does. lineColor: the first cell, cells in a row, the size of a cell; baseColor.x: where the ring before ends.
struct Blade { float4 clip : SV_Position; float3 at : POSITION0; float3 normal : NORMAL; float3 colour : COLOR0; float2 seen : TEXCOORD0; };
Blade VSGrass(uint id : SV_VertexID, uint which : SV_InstanceID) {
    Blade o = (Blade)0;
    const uint row = (uint)lineColor.z;
    const float cell = lineColor.w;
    const float2 c = lineColor.xy + float2(which % row, which / row);
    EXACT float2 other = mad(c, 1.7, 53.1), last = mad(c, 2.3, 7.9);   // one step each, as FXC makes them: the hash turns the last bit into another blade
    const float r0 = speck(c + 11.7), r1 = speck(c + 101.3), r2 = speck(other), r3 = speck(last);
    const float2 p = (c + float2(r0, r1)) * cell;
    const float3 root = float3(p.x, ground, p.y), to = eye - root;
    const float4 middle = mul(float4(root, 1), viewProj);
    o.clip = float4(0, 0, -1, 1);   // nothing, unless it is seen and something grows there
    const float2 off = abs(p - eye.xz);
    if (max(off.x, off.y) < baseColor.x || middle.w <= planes.x || any(abs(middle.xy) > middle.w * 1.08 + .3)) return o;
    const float green = grows(p), wild = many(p * .5 + 71, 2) / .75;
    const float high = lerp(.035, .15, r2 * r2) * lerp(.55, 1.5, wild) * lerp(.5, 1, green);
    if (r3 > green * 1.1 - .05 || hangs(p) < high + .02 || hangs(p + .06) < .02 || hangs(p - .06) < .02) return o;
    const float t = (id >> 1) / 3., side = id == 6 ? 0 : (id & 1) * 2. - 1, pixel = 2 * middle.w / (size.y * length(float3(viewProj._12, viewProj._22, viewProj._32)));
    float2 lean, across_;
    sincos(r0 * 2 * PI + 3 * wild, lean.y, lean.x);
    const float2 square = normalize(float2(-to.z, to.x) + 1e-4);
    across_ = normalize(lerp(float2(-lean.y, lean.x), square, .55) + 1e-3);
    const float bend = lerp(.15, .9, r1), wide = max(lerp(.10, .22, r2) * min(cell, .10) + .0016, pixel * .55) * (1 - pow(t, 1.6) * .85);
    float3 at = root;
    at.xz += across_ * side * wide * .5 + lean * bend * high * t * t;
    at.y += high * t * (1 - .35 * bend * t);
    o.at = at;
    o.clip = mul(float4(at, 1), viewProj);
    o.normal = normalize(float3(lean.x * -.35, 1, lean.y * -.35) + float3(across_.y, 0, -across_.x) * .35 * (r3 * 2 - 1));
    const float broad = many(p * .037 + 3, 4) / .94;
    float3 tone = muted(groundColour.SampleLevel(aniso, float3(p / 2.5, 0), 5).rgb, .66) * grass_tint(broad) * lerp(.72, 1.28, broad);
    tone = lerp(tone, tone.g * float3(1.60, 1.22, .76), step(.86, r1) * .8 + .12 * wild);   // some dry ones
    o.colour = tone * lerp(.75, 1.45, r2) * lerp(.30, 1.35, t);
    float open = 0, all = 0;   // the sky and the sun at its foot
    const float4 g = float4(root + float3(0, high * .5, 0), 1);
    [loop] for (uint i = 0; i < 8 && i < (uint)skies; ++i) {
        const float h = skyMap.SampleLevel(outside, float3(dot(skyU[i], g), dot(skyV[i], g), i), 0);
        all -= skyD[i].y;
        open -= h < 1 && dot(skyD[i], g) - h * skySpan[i].z > skySpan[i].w * 2 ? 0 : skyD[i].y;
    }
    float sunny = 0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        float2 w;
        sincos(k * PI / 2 + r0 * 6, w.y, w.x);
        const float s = sunMap.SampleLevel(outside, float2(dot(sunU, g), dot(sunV, g)) + w * sunSpan.xy * sunSpan.w * 2.5, 0);
        sunny += s < 1 && dot(sunD, g) - s * sunSpan.z > sunSpan.w * 2 ? 0 : .25;
    }
    o.seen = float2(sunny, open / max(all, 1e-3)) * lerp(.35, 1, t);   // the others stand round its foot
    return o;
}
float4 PSGrass(Blade i) : SV_Target {
    const float3 n = normalize(i.normal), v = normalize(eye - i.at);
    const float through = pow(saturate(dot(-v, sunWay)), 3) * .9;   // a blade against the sun shines
    float3 light = i.colour * (sunLight * (saturate(dot(n, sunWay) * .8 + .2) + through) * i.seen.x + openSky * i.seen.y) / PI;
    light += earth * sunLight * sunWay.y * i.seen.x * i.colour * .3;
    return float4(hazed(light, i.at), 1);
}

struct Behind { float4 clip : SV_Position; float2 at : TEXCOORD0; };
Behind VSSky(uint id : SV_VertexID) {
    Behind o;
    o.at = float2((id << 1) & 2, id & 2) * 2 - 1;
    o.clip = float4(o.at, 1, 1);   // behind everything
    return o;
}
float cloud(float2 p) {
    const float2 bent = p + (float2(many(p * .7 + 5, 3), many(p * .7 + 31, 3)) - .45) * 1.1;
    return saturate((many(bent, 6) - lerp(.66, .22, cover)) * lerp(3.4, 2.2, cover));
}
float4 PSSky(Behind i) : SV_Target {
    const float3 d = normalize(ahead + across * i.at.x + upward * i.at.y);
    const float3 low = sky_at(normalize(float3(d.x, .02, d.z)), 0);
    if (d.y < 0) return float4(low, 1);
    float3 c = sky_at(d, 0);
    const float off = length(cross(d, sunWay));
    if (dot(d, sunWay) > 0) c += sunLight * 6 * smoothstep(sunWidth * 1.15, sunWidth * .85, off);
    if (cover > 0) {   // clouds as one sheet, lit from the side of the sun
        const float2 p = d.xz / (d.y + .16) * 1.5 + 4, toward = normalize(sunWay.xz + 1e-4) * .16;
        const float thick = cloud(p), shade = saturate(thick * .9 + (cloud(p + toward) + cloud(p + toward * 2.2)) * .45 - .15);
        const float rim = pow(saturate(dot(d, sunWay)), 12);
        const float3 bright = sunLight * lerp(.21, .5, rim) + openSky * .20, dark = openSky * .17 + sunLight * .035;
        c = lerp(c, lerp(lerp(bright, dark, shade), low, exp(-d.y * 9) * .85), smoothstep(0, .35, thick) * smoothstep(.0, .06, d.y));
    }
    const float turn_ = atan2(d.x, d.z), fine = max(fwidth(d.y), 1e-5);
    [unroll] for (int k = 0; k < 3; ++k) {   // hills with woods on them, the farthest first
        const float often = 3.1 + k * 2.3, seed = 13.7 * k;
        const float2 round = float2(sin(turn_), cos(turn_)) * often + seed;
        const float ridge = (.062 - .017 * k) * (.35 + 1.1 * many(round, 4)) + .0022 * (k + 1) * (many(round * 60, 2) - .3);
        const float3 wood = lerp(float3(.030, .036, .030), float3(.045, .050, .030), meadow) * (sunLight * .30 + openSky) / PI;
        c = lerp(c, lerp(low, wood, (.16 + .19 * k) * smoothstep(-.004, .034 - .006 * k, d.y)), smoothstep(-fine, fine, ridge - d.y));   // mist lies at their feet
    }
    return float4(c, 1);
}


// ---- from the light to the picture

float4 PSAverage(Flat i) : SV_Target {   // the samples of a pixel, a bright one held back so that its edge stays smooth
    float3 sum = 0;
    [unroll] for (int s = 0; s < 4; ++s) { const float3 c = drawn.Load((int2)i.clip.xy, s).rgb; sum += c / (1 + most(c)); }
    return float4(sum / 4, 1);
}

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
