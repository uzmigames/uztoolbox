// A portrait that moves (renderer_studio.cpp). At rest every small lamp of its panels has a picture of its own and they are added up; that takes a second. Here one picture sees all the lamps, a few for each panel, and
// the size of a panel is worked out in place of being sampled: its shadow is as wide as the way behind what throws it makes it, its mirror as wide as it is seen. The same formulas, lamp by lamp, as in shaders.hlsl.
#include "shaders.hlsl"

struct Panel {
    row_major float4x4 to;      // the place in its shadow map
    float3 way; float power;
    float3 colour; float shine;
    float hair, rest, window, blunt;      // how strong it is on hair, on all else; its window in the eyes; how far its size blunts a mirror, squared
    float2 tile, wide;          // the corner of its map among the others; how large it is seen, tangents of half its angles
    float2 skin; float has, across;       // the map of the skin alone, if it has one; metres of a map
};
cbuffer Many : BLOCK(2) {
    float4 many;                // how many; tiles in a row; texels of a tile; depth of one metre
    float4 around;              // light without a shadow: from below, from above
    Panel panels[12];
};
BOUND Texture2D<float> maps_of SLOT(6);

float2 in_tile(float2 tile, float2 uv) { const float edge = 1.5 / many.z; return (tile + clamp(uv, edge, 1 - edge)) / many.y; }
// Six and twelve places even over a disc. The four pixels of a square each take others, so that together they have looked at four times as many, and by_four() gives all four what they saw together. Squares are turned
// against one another. One pixel alone showed its steps as dots in soft shadows on skin.
float2 disc(int i, int n, float2 own) { const float a = i * 2.39996323 + own.x; return sqrt((i + own.y) / n) * float2(cos(a), sin(a)); }
float2 looks_at(float2 pixel) {
    const uint2 at = uint2(pixel);
    const uint one = (at.x & 1) + (at.y & 1) * 2;
    return float2(6.2831853 * frac(52.9829189 * frac(dot(float2(at >> 1), float2(.06711056, .00583715)))) + one * 1.5707963, (one + .5) / 4);
}
float by_four(float x, float2 pixel) {
    const uint2 at = uint2(pixel) & 1;
    x += ddx_fine(x) * (at.x ? -.5 : .5);
    return x + ddy_fine(x) * (at.y ? -.5 : .5);
}
static const float FAR = .30, STEEP = 3, LEAST = .06;        // metres behind a thing beyond which its shadow gets no wider; how steep a place may be in its own shadow map, metres deeper for each to the side; what is still allowed on top, for a place that is round
float seen_from(Panel l, float3 at, float3 n, float2 pixel, int most = 12) {   // most: how often it is looked; hair is so fine that half of it does
    const int first = most / 2;
    const float4 p = mul(float4(at + n * normalBias, 1), l.to);
    const float2 uv = float2(p.x * .5 + .5, .5 - p.y * .5);
    if (any(uv < 0) || any(uv > 1)) return 1;
    const float z = p.z + shadowBias;
    const float2 own = looks_at(pixel);
    const float2 reach = FAR * l.wide / l.across;
    // the place is a flat piece round this point: how much deeper it is farther to the side (uv), so that it does not cover itself and what lies close before it still does
    const float3 right = float3(l.to._11, l.to._21, l.to._31) * l.across * .5, high = float3(l.to._12, l.to._22, l.to._32) * l.across * .5;
    float2 slope = float2(dot(n, right), -dot(n, high)) / max(dot(n, l.way), .05);
    slope *= min(1, STEEP / max(length(slope), 1e-4)) * l.across * many.w;
    float sum = 0, found = 0;
    [loop] for (int i = 0; i < first; ++i) {
        const float2 off = disc(i, first, own) * reach;
        const float d = maps_of.SampleLevel(bilinear, in_tile(l.tile, uv + off), 0);
        if (z + dot(off, slope) - length(off) * l.across * LEAST * many.w > d) { sum += d; found += 1; }
    }
    const float2 texel = 1.5 / many.z;
    const float2 size = found > 0 ? clamp((z - sum / found) / many.w * l.wide / l.across, texel, reach) : texel;
    float open = 0;
    const int looks = found > 0 ? most : 4;      // nothing before it: only what touches it is still looked for, in a texel or two
    [loop] for (int k = 0; k < looks; ++k) {
        const float2 off = disc(k, looks, own) * size;
        open += dot(z + dot(off, slope) - length(off) * l.across * LEAST * many.w <= maps_of.GatherRed(bilinear, in_tile(l.tile, uv + off)), .25);
    }
    return open / looks;
}
float through(Panel l, float3 at, float3 flat_) {      // light_through of shaders.hlsl
    [branch] if (l.has <= 0) return 0;
    const float4 p = mul(float4(at, 1), l.to);
    const float2 uv = float2(p.x * .5 + .5, .5 - p.y * .5);
    const float4 four = maps_of.GatherRed(bilinear, in_tile(l.skin, uv));
    const float in_ = min(min(four.x, four.y), min(four.z, four.w)), before = maps_of.SampleLevel(bilinear, in_tile(l.tile, uv), 0), free = 1 - smoothstep(.004, .015, (in_ - before) / many.w);
    return in_ > p.z + .002 * many.w ? 0 : .5 * exp(-(max(p.z - in_, 0) / many.w + .0005) / SKIN_DEPTH.r) * saturate(-1.2 * dot(flat_, l.way)) * free;
}

// The light that goes into the skin, of all lamps in their colours. What skin_evened() does to the light of one lamp is done here: afterwards their colours are one.
float3 evened(float3 light) { return .28 * SKIN_WARM * skin_grey(light) + .72 * light; }
float4 PSManyUnder(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;
    if (maps & MAP_COLOR) albedo *= baseMap.Sample(aniso, i.uv);
    if (alphaCutoff > 0) clip(albedo.a - alphaCutoff);
    const float3 flat_ = normalize(i.normal) * (front ? 1 : -1), n = maps & MAP_NORMAL ? skin_bent(i, flat_, relief_smooth(i.uv)) : flat_;
    const float hollow = maps & MAP_AO ? aoMap.Sample(aniso, i.uv).r : 1;
    const float3 wrap = SKIN_WRAP * lamp.w;
    float3 light = evened(PI * lerp(around.x, around.y, n.y * .5 + .5) * hollow);
    [loop] for (int k = 0; k < (int)many.x; ++k) {
        const Panel l = panels[k];
        if (l.rest <= 0) continue;
        const float3 falls = saturate((dot(n, l.way) + wrap) / (1 + wrap));
        float3 own = through(l, i.at, flat_) * exp(-.0005 / SKIN_DEPTH + .0005 / SKIN_DEPTH.r);
        float seen = 0;
        [branch] if (dot(flat_, l.way) > -.3) seen = seen_from(l, i.at, flat_, i.clip.xy);
        own += falls * by_four(seen, i.clip.xy);
        light += l.power * l.rest * l.colour * evened(own);
    }
    return float4(light, dot(i.at, viewDir) - skinSpread.y);
}

float3 many_eye(Lit i, float3 n) {
    float3 colour; float2 relief; float hollow;
    const Eye e = eye_of(i.uv, i.tangent.xyz, n, viewDir, colour, relief, hollow);
    const float3 wet = eye_white(e, n, relief), r = reflect(-viewDir, n), right = normalize(cross(float3(0, 1, 0), viewDir));
    float3 light = lerp(around.x, around.y, n.y * .5 + .5) * colour * hollow + eye_mirror(n, viewDir) * lerp(around.x, around.y, smoothstep(-.1, .6, r.y)) * hollow;
    [loop] for (int k = 0; k < (int)many.x; ++k) {
        const Panel l = panels[k];
        if (l.rest <= 0) continue;
        const float seen = by_four(seen_from(l, i.at, n, i.clip.xy), i.clip.xy);
        float3 own = colour / PI * seen * eye_matt(e, n, relief, l.way) * lerp(hollow, 1, .5);
        own += lerp(.35, 1, seen) * hollow * eye_shine(wet, viewDir, l.way, max(lerp(.17, .10, e.iris), sqrt(sqrt(l.blunt))));
        const float2 panel = abs(float2(dot(r, right), dot(r, cross(viewDir, right))) - float2(sign(dot(l.way, right)) * .40, .40)) - float2(.12, .19);
        own += l.window * (1 - smoothstep(-.03, .04, max(panel.x, panel.y))) * step(0, dot(r, viewDir)) * e.iris * lerp(hollow, 1, .5);
        light += l.power * l.rest * l.colour * own;
    }
    return light;
}
float3 many_hair(Lit i, float3 n, float3 colour) {
    HAIR_BANDS = bands.xyz;
    HAIR_DYE = bands.w;
    const float3 t = normalize(i.tangent.xyz);
    const bool strand = (maps & MAP_STRAND) != 0;
    const float open = strand ? hair_open(i.tangent.w) : 1, hollow = maps & MAP_AO ? aoMap.Sample(aniso, i.uv).r : 1;
    Strand s = (Strand)0;
    [branch] if (strand) s = strand_of(i.uv);
    float3 light = lerp(around.x, around.y, n.y * .5 + .5) * colour * hollow * hair_deep(open, colour);
    if (strand) light += hair_round_strand(t, n, viewDir, around.x, around.y, hollow * open, s, lineColor);
    [loop] for (int k = 0; k < (int)many.x; ++k) {
        const Panel l = panels[k];
        if (l.hair <= 0) continue;
        const float rough = sqrt(sqrt(pow(roughness, 4) + .12 * l.wide.y * l.wide.y));   // the bands of a tall panel run into each other
        const float3 own = strand ? hair_lamp_strand(t, n, viewDir, l.way, colour, rough, s, lineColor, open) : hair_lamp(t, n, viewDir, l.way, colour, rough, hair_own(i.uv));
        light += l.power * l.hair * l.colour * own * by_four(seen_from(l, i.at, n, i.clip.xy, 6), i.clip.xy);
    }
    return light;
}
float4 PSMany(Lit i, bool front : SV_IsFrontFace) : SV_Target {
    float4 albedo = baseColor;
    if (maps & MAP_COLOR) albedo *= look(baseMap, i.uv);
    if (alphaCutoff > 0 && !cut_by_sample) clip(albedo.a - alphaCutoff);
    const float side = front ? 1 : -1;
    const float3 geometric = normalize(i.normal) * side;
    float3 n = geometric;
    [branch] if (maps & MAP_EYE) return float4(many_eye(i, geometric), 1);
    float rough = roughness, metal = metallic, occlusion = 1;
    float3 dyed = 0;
    [branch] if ((maps & (MAP_DYE | MAP_HAIR)) == (MAP_DYE | MAP_HAIR)) dyed = hued(look(dyeMask, i.uv), albedo.rgb, rough, metal);
    [branch] if (maps & MAP_HAIR) return float4(many_hair(i, normalize(i.normal), albedo.rgb) + dyed, maps & MAP_OVER ? albedo.a : 1);
    if (maps & MAP_NORMAL) {
        const float3 t = normalize(i.tangent.xyz), b = normalize(cross(normalize(i.normal), t) * i.tangent.w);
        const float2 m = relief_of(i.uv);
        n = normalize(t * side * m.x + b * side * m.y + geometric * sqrt(saturate(1 - dot(m, m))));
    }
    if (maps & MAP_ORM) { const float3 orm = look(ormMap, i.uv).rgb; rough *= orm.g; metal *= orm.b; }
    if (maps & MAP_AO) occlusion = look(aoMap, i.uv).r;
    [branch] if (maps & MAP_TILED) lay_stone(i.at, geometric, i.uv, albedo.rgb, rough, occlusion, n);
    const float3 painted = albedo.rgb;
    const float bare = metal;
    [branch] if (maps & MAP_DYE) dyed = hued(look(dyeMask, i.uv), albedo.rgb, rough, metal);
    const float3 bend = max(abs(ddx(geometric)), abs(ddy(geometric)));
    rough = min(max(rough, 0.0525) + max(bend.x, max(bend.y, bend.z)), 1);

    const float skin = maps & MAP_SKIN ? skin_here(painted, bare) : 0, nv = saturate(dot(n, viewDir));
    const float3 diffuse = albedo.rgb * (1 - metal), f0 = lerp(0.04, albedo.rgb, metal);
    // skin: the light that went in is there already; the finest relief is laid on it by what all lamps together give with and without it
    float3 smooth_ = geometric, bright = n;
    float mirrors = 1;
    [branch] if (skin > 0) {
        if (maps & MAP_NORMAL) smooth_ = skin_bent(i, geometric, relief_smooth(i.uv));
        bright = normalize(smooth_ + (n - smooth_) * SKIN_CRISP);
        mirrors = skin_mirrors(i.uv);
    }
    const float below = lerp(around.x, around.y, n.y * .5 + .5);
    float3 color = below * diffuse * occlusion, shine = 0;
    float fine = PI * below, coarse = PI * lerp(around.x, around.y, smooth_.y * .5 + .5);
    const float flesh = maps & MAP_THIN ? lineColor.x * smoothstep(.45, .75, 1 - painted.g / max(painted.r, 1e-4)) : 0;
    [loop] for (int k = 0; k < (int)many.x; ++k) {
        const Panel l = panels[k];
        if (l.rest <= 0) continue;
        const float power = l.power * l.rest, dull = sqrt(sqrt(rough * rough * rough * rough + l.blunt)), nl = saturate(dot(n, l.way)), facing = dot(geometric, l.way);
        float seen = 0;
        [branch] if (facing > (skin > 0 ? -.2 : 0) || nl > 0) seen = seen_from(l, i.at, geometric, i.clip.xy);      // by the form, not by the relief: the four pixels of a square go the same way
        seen = by_four(seen, i.clip.xy) * relief_lit(l.way);
        [branch] if (skin > 0) {
            const float grey = power * skin_grey(l.colour) * seen;
            fine += grey * saturate((dot(n, l.way) + .12) / 1.12);
            coarse += grey * saturate((dot(smooth_, l.way) + .12) / 1.12);
            shine += skin_raised(gather.y * l.shine, viewDir, l.way) * power * l.colour * skin_shine(bright, viewDir, l.way, dull, .45) * seen;
        }
        [branch] if (skin < 1) {
            const float3 h = normalize(l.way + viewDir);
            const float nh = saturate(dot(n, h)), vh = saturate(dot(viewDir, h)), a2 = pow(dull, 4), q = nh * nh * (a2 - 1) + 1, D = a2 / (PI * q * q);
            const float V = 0.5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-6), fresnel = exp2((-5.55473 * vh - 6.98316) * vh);
            color += power * l.colour * nl * seen * lerp(1, occlusion, .6) * (diffuse / PI + D * V * (f0 * (1 - fresnel) + fresnel) * l.shine);
            [branch] if (flesh > 0 && facing < 0) {
                const float4 p = mul(float4(i.at + i.normal * normalBias, 1), l.to);
                const float before = maps_of.SampleLevel(bilinear, in_tile(l.tile, float2(p.x * .5 + .5, .5 - p.y * .5)), 0);
                color += power / PI * l.colour * flesh * -facing * exp(-max(p.z - before, 0) / many.w / .008) * albedo.rgb * sqrt(saturate(albedo.rgb / max(albedo.r, 1e-4)));
            }
        }
    }
    [branch] if (skin > 0) {
        float3 light = evened(coarse);
        const float deep = dot(i.at, viewDir) - skinSpread.y;
        [branch] if (skinSpread.x > 0) {
            const float4 under = under_near(underSkin, int2(i.clip.xy), deep);
            if (under.a > UNDER_NONE && abs(under.a - deep) < .02) light = under.rgb;
        }
        light *= lerp(1, clamp(fine / max(coarse, 1e-6), .3, 2), SKIN_DETAIL);
        const float mirrored = lerp(around.x, around.y, smoothstep(-.3, .6, reflect(-viewDir, bright).y)) * (SKIN_F0 + .12 * pow(1 - saturate(dot(n, viewDir)), 5));
        color = lerp(color, albedo.rgb / PI * light + (shine + mirrored) * occlusion * mirrors, skin);
    }
    float3 glow = emissive;
    if (maps & MAP_EMISSIVE) glow *= look(emissiveMap, i.uv).rgb;
    return float4(max(color + glow + dyed, 0), maps & MAP_OVER ? albedo.a : 1);
}
// The depth of all this alone, before it is lit: the same places, cut and torn the same.
void PSManyCut(Lit i) { if (maps & MAP_COLOR) clip(baseMap.Sample(aniso, i.uv).a * baseColor.a - alphaCutoff); }
void PSManyReliefCut(Lit i, bool front : SV_IsFrontFace) { if (!relief_met(i.at, normalize(i.normal), viewDir, i.clip.xy, i.uv) && front) discard; }
float4 PSManyRelief(Lit i, bool front : SV_IsFrontFace) : SV_Target {      // PSLitRelief of shaders.hlsl
    const float2 flat_ = i.uv;
    relieved = true;
    const bool met = relief_met(i.at, normalize(i.normal), viewDir, i.clip.xy, i.uv);
    if (!front) i.uv = flat_; else if (!met) discard;      // where the depth is empty this would be drawn all the same
    return PSMany(i, front);
}
uint torn_at(Lit i) {
    const float2 across = ddx(i.uv) * .5, down = ddy(i.uv) * .5;
    const float whole = baseColor.a * (1 + max(0, baseMap.CalculateLevelOfDetail(aniso, i.uv) - 1) * .22);
    uint seen = 0;
    [unroll] for (uint s = 0; s < 4; ++s) if (baseMap.SampleGrad(aniso, AT_SAMPLE(i.uv, s), across, down).a * whole > alphaCutoff) seen |= 1u << s;
    return seen;
}
uint PSManyTorn(Lit i) : SV_Coverage {
    const uint seen = torn_at(i);
    if (!seen) discard;
    return seen;
}
#pragma warning(disable : 4000)
Torn PSManyCloth(Lit i, bool front : SV_IsFrontFace) {      // PSCloth of shaders.hlsl
    Torn o;
    o.seen = torn_at(i);
    if (!o.seen) discard;
    cut_by_sample = true;
    o.color = PSMany(i, front);
    return o;
}
