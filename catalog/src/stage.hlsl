// The set of a photograph, drawn live: the light that falls on it was measured by the path tracer and lies on its vertices, the
// reflections come from one view all round the model, and the colours go through the same curve as the final picture.
// Materials: the ones of Pipeline/screenshots/stage.py, term by term. Metres, Z up.

cbuffer Frame : register(b0) {
    float4x4 viewProj;
    float3 eye; float fogThick;
    float3 fogColour; float roundMips;
    float4 matt[9];             // light on a matt surface by its direction, over pi
    float4 steep;               // stone, crust, grain: how steep the white of their relief is; melt: its glow
    float4 lens;                // focus distance, radius of the blur in pixels of a point infinitely far, its limit, steps of the search
    float4 finish;              // exposure in stops, saturation, vignette, bloom
    float4 cube;                // low, span, edge of the colour cube; grain of the last bit
    float4 meltEdge;            // half size of the near and of the far picture of the melt
};
cbuffer Draw : register(b1) { uint kind; float3 drawPad; float4 size; };   // size: of the picture that is read, and one over it
struct Part { float4 r0, r1, r2; float4 tune; };   // object to world; tone, glow of the model, shift, glow of a prop
StructuredBuffer<Part> parts : register(t0);
Texture2D map0 : register(t1);
Texture2D map1 : register(t2);
Texture2D map2 : register(t3);
Texture2D map3 : register(t4);
Texture2D grainMap : register(t5);
Texture2D roundMap : register(t6);
Texture2D picture : register(t7);
Texture2D glowing : register(t8);
Texture3D colours : register(t9);
SamplerState tiling : register(s0);
SamplerState edge : register(s1);
SamplerState around : register(s2);   // wraps to the sides only

static const uint MODEL = 0, PROP = 1, BASALT = 2, STONE = 3, CRUST = 4, MELT = 5, STANDIN = 6, EMBER = 7, ASHES = 8;
static const float3 ASH = float3(.125, .115, .112);
static const float PI = 3.14159265;

struct In {
    float3 at : POSITION; float4 normal : NORMAL; float2 uv : TEXCOORD; float4 light : COLOR0; float4 a : COLOR1; float4 b : COLOR2;
};
struct Mid {
    float4 pos : SV_Position;
    float3 world : POSITION0; float3 own : POSITION1;
    float3 normal : NORMAL0; float3 ownNormal : NORMAL1;
    float2 uv : TEXCOORD0; float3 light : COLOR0; float4 a : COLOR1; float4 b : COLOR2;
    nointerpolation uint part : PART;
};

Mid VSSet(In v) {
    const uint id = (uint)(v.light.w + .5);
    const Part p = parts[id];
    Mid o;
    o.own = v.at;
    o.ownNormal = v.normal.xyz;
    o.world = float3(dot(p.r0, float4(v.at, 1)), dot(p.r1, float4(v.at, 1)), dot(p.r2, float4(v.at, 1)));
    o.normal = float3(dot(p.r0.xyz, v.normal.xyz), dot(p.r1.xyz, v.normal.xyz), dot(p.r2.xyz, v.normal.xyz));
    o.pos = mul(viewProj, float4(o.world, 1));
    o.uv = float2(v.uv.x, 1 - v.uv.y);
    o.light = v.light.rgb;
    o.a = v.a;
    o.b = v.b;
    o.part = id;
    return o;
}

float luma(float3 c) { return dot(c, float3(.2126, .7152, .0722)); }
float span(float x, float lo, float hi) { return smoothstep(0, 1, saturate((x - lo) / (hi - lo))); }

float3 melt_colour(float x) {   // MELT of stage.py
    static const float at[5] = {0, .20, .46, .74, 1};
    static const float3 c[5] = {float3(0, 0, 0), float3(.035, .0014, .0001), float3(.34, .024, .0016), float3(.86, .115, .008), float3(1, .34, .045)};
    x = saturate(x);
    float3 o = c[0];
    [unroll] for (int i = 0; i < 4; ++i) o = x >= at[i] ? lerp(c[i], c[i + 1], saturate((x - at[i]) / (at[i + 1] - at[i]))) : o;
    return o;
}

float3 matt_light(float3 n) {
    return max(1e-5, matt[0].rgb * .282095 + .488603 * (matt[1].rgb * n.y + matt[2].rgb * n.z + matt[3].rgb * n.x) +
                         1.092548 * (matt[4].rgb * n.x * n.y + matt[5].rgb * n.y * n.z + matt[7].rgb * n.x * n.z) + .315392 * matt[6].rgb * (3 * n.z * n.z - 1) +
                         .546274 * matt[8].rgb * (n.x * n.x - n.y * n.y));
}

float3 mirrored(float3 d, float rough) {
    static const float at[7] = {0, .12, .28, .45, .62, .8, 1};
    float level = 0;
    [unroll] for (int i = 0; i < 6; ++i) level = rough >= at[i] ? i + saturate((rough - at[i]) / (at[i + 1] - at[i])) : level;
    const float2 uv = float2(atan2(d.x, d.y) / (2 * PI) + .5, .5 - asin(clamp(d.z, -1, 1)) / PI);
    return roundMap.SampleLevel(around, uv, level).rgb;
}

float calmer(float rough, float3 n) {   // relief finer than a pixel makes a surface rougher, not full of sparks (Tokuyoshi and Kaplanyan 2019)
    const float3 x = ddx(n), y = ddy(n);
    const float a = rough * rough;
    return sqrt(sqrt(saturate(a * a + min(.5 * (dot(x, x) + dot(y, y)), .22))));
}

float2 split(float rough, float nv) {   // Karis: the reflectance of GGX, scale and offset of f0
    const float4 r = rough * float4(-1, -.0275, -.572, .022) + float4(1, .0425, 1.04, -.04);
    return float2(-1.04, 1.04) * (min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y) + r.zw;
}

float3 bent(float3 n, float3 slope) { return normalize(n - (slope - n * dot(slope, n))); }   // a height that rises along slope, metres a metre

float3 mapped(Mid i, float3 n, Texture2D map) {
    float3 t = float3(map.Sample(tiling, i.uv).xy * 2 - 1, 0);
    t.z = sqrt(saturate(1 - dot(t.xy, t.xy)));
    const float3 dp1 = ddx(i.world), dp2 = ddy(i.world);
    const float2 u1 = ddx(i.uv) * float2(1, -1), u2 = ddy(i.uv) * float2(1, -1);
    const float3 p2 = cross(dp2, n), p1 = cross(n, dp1);
    const float way = dot(dp1, p2) < 0 ? -1 : 1;
    const float3 along = (p2 * u1.x + p1 * u2.x) * way, across = (p2 * u1.y + p1 * u2.y) * way;
    const float most = max(dot(along, along), dot(across, across));
    return most > 0 ? normalize((along * t.x + across * t.y) * rsqrt(most) + n * t.z) : n;
}

struct Thrice { float2 x, y, z; float3 w; };   // a picture laid on from three sides, as Blender's box projection
Thrice thrice(float3 at, float3 n) {
    Thrice o;
    o.x = at.yz; o.y = at.xz; o.z = at.xy;
    float3 w = pow(abs(n), 6);
    o.w = w / (w.x + w.y + w.z);
    return o;
}
float4 laid(Texture2D map, Thrice s, float tile) {
    return map.Sample(tiling, s.x / tile * float2(1, -1)) * s.w.x + map.Sample(tiling, s.y / tile * float2(1, -1)) * s.w.y + map.Sample(tiling, s.z / tile * float2(1, -1)) * s.w.z;
}
float3 laid_slope(Texture2D map, Thrice s, float tile, float white) {   // of its height, metres a metre when the height is `tile` high
    const float2 x = map.Sample(tiling, s.x / tile * float2(1, -1)).xy, y = map.Sample(tiling, s.y / tile * float2(1, -1)).xy, z = map.Sample(tiling, s.z / tile * float2(1, -1)).xy;
    return (float3(0, x * 2 - 1) * s.w.x + float3(y.x * 2 - 1, 0, y.y * 2 - 1) * s.w.y + float3(z * 2 - 1, 0) * s.w.z) * white;
}
float3 to_world(Part p, float3 d) { return float3(dot(p.r0.xyz, d), dot(p.r1.xyz, d), dot(p.r2.xyz, d)); }

struct Skin { float3 colour; float rough; float metal; float3 normal; float3 glow; float open; float coat; float coatRough; };

Skin skin_of(Mid i, Part p) {
    Skin s;
    s.normal = normalize(i.normal);
    s.colour = .1;
    s.rough = .8;
    s.metal = 0;
    s.glow = 0;
    s.open = 1;
    s.coat = 0;
    s.coatRough = .16;
    const float scale = max(length(float3(p.r0.x, p.r1.x, p.r2.x)), 1e-4);
    const Thrice own = thrice(i.own + p.tune.z * float3(13.1, 7.7, 5.3), normalize(i.ownNormal));
    const float up = s.normal.z;
    if (kind == MODEL) {
        const float3 c = map0.Sample(tiling, i.uv).rgb, orm = map2.Sample(tiling, i.uv).rgb;
        const float most = max(c.r, max(c.g, c.b)), least = min(c.r, min(c.g, c.b));
        const float flesh = span(most > 0 ? (most - least) / most : 0, .18, .42);
        s.colour = c * (orm.r * .5 + .5);
        s.rough = orm.g;
        s.metal = orm.b;
        s.normal = mapped(i, s.normal, map1);
        s.glow = map3.Sample(tiling, i.uv).rgb * p.tune.y * 1.7;
        s.coat = flesh * .25;
        s.open = orm.r;
    } else if (kind == PROP) {
        const float3 orm = map2.Sample(tiling, i.uv).rgb;
        s.colour = map0.Sample(tiling, i.uv).rgb * p.tune.x;
        s.rough = orm.g;
        s.metal = orm.b;
        s.normal = mapped(i, s.normal, map1);
        s.normal = bent(s.normal, to_world(p, laid_slope(grainMap, own, .28, steep.z)) / scale * .45 * .004 / .28 / scale);
        s.open = orm.r;
        if (p.tune.w > 0) s.glow = map3.Sample(tiling, i.uv).rgb * p.tune.w;
    } else if (kind == BASALT || kind == STONE) {
        const bool basalt = kind == BASALT;
        const float tile = basalt ? 1.7 : .9, ash = basalt ? .42 : .5;
        const float4 r = laid(map1, own, tile);
        const float broad = laid(map2, own, 4.7).b;
        float3 c = laid(map0, own, tile).rgb * (basalt ? float3(.62, .64, .72) : float3(1, .97, .94)) * (broad * .9 + .55);
        c = lerp(c, float3(.17, .155, .15), i.a.g * .4);
        c = lerp(c, float3(.005, .0045, .0045), saturate((i.a.r - .5) * 1.5));
        const float lies = span(up, .35, .85) * span(broad + (.5 - r.b) * .5, .75 - ash, 1.05 - ash);
        s.colour = lerp(c, ASH * .8, lies);
        s.rough = saturate(r.a * .8 + lies * .3);
        const float3 slope = laid_slope(map1, own, tile, steep.x);
        s.normal = bent(s.normal, to_world(p, slope) / scale * .45 * .010 / tile / scale);
    } else if (kind == CRUST) {
        const float2 at = i.own.xy / .95 * float2(1, -1);
        const float4 r = map1.Sample(tiling, at);
        const float fine = grainMap.Sample(tiling, i.own.xy / .123).b * .6 + grainMap.Sample(tiling, i.own.yx / .0831).b * .4;
        const float heat = i.a.r, dust = i.a.g;
        const float wall = 1 - span(abs(s.normal.z), .30, .72);      // of the smooth form: the grid is coarser here than in the picture
        const float lies = span(up, .55, .95) * span((fine - .5) * .8 + dust, .45, .95);
        float3 c = map0.Sample(tiling, at).rgb * float3(.62, .60, .62);
        c = lerp(c, ASH * .85, lies * .85);
        c = lerp(c, float3(.012, .008, .007), heat * .8);
        s.colour = lerp(c, float3(.016, .012, .011), wall);
        s.rough = saturate(r.a * .78 + max(lies, wall) * .35);
        const float2 grain = (grainMap.Sample(tiling, i.own.xy / .123).xy * 2 - 1) * steep.z * .5 * .0016 / .123;
        s.normal = bent(s.normal, float3((r.xy * 2 - 1) * steep.y * .7 * .012 / .95 + grain, 0));
        const float glow = pow(max(heat, 0), 2.2) * span(grainMap.Sample(tiling, i.own.xy / 1.45).b, .35, .65);
        s.glow = melt_colour(max(glow, wall * saturate((-.002 - i.own.z) / .048) * .62)) * 2.6;
    } else if (kind == MELT) {
        const float2 near = i.world.xy / meltEdge.x * float2(.5, -.5) + .5, far = i.world.xy / meltEdge.y * float2(.5, -.5) + .5;
        const float3 glow = all(abs(near - .5) < .495) ? map0.Sample(edge, near).rgb : map1.Sample(edge, far).rgb;
        s.colour = float3(.02, .016, .015);
        s.rough = lerp(.62, .3, saturate(luma(glow) * 3));
        s.normal = bent(float3(0, 0, 1), float3((grainMap.Sample(tiling, i.own.xy / 2.3).xy * 2 - 1) * steep.z * .02 / 2.3, 0));
        s.glow = glow * steep.w;
        i.light = matt_light(float3(0, 0, 1));
    } else if (kind == STANDIN) {
        s.colour = pow(max(i.a.rgb, 0), 2.2) * (i.b.g * .6 + .4) * p.tune.x;
        s.rough = i.a.a;
        s.metal = i.b.r;
        const float3 slope = laid_slope(grainMap, own, .35, 1) * steep.z;
        s.normal = bent(s.normal, to_world(p, slope) / scale * .5 * .004 / .35 / scale);
        s.glow = melt_colour(i.b.b) * .5;
    } else if (kind == EMBER) {
        s.colour = 0;
        s.glow = melt_colour(i.a.r) * 14;
    } else {
        s.rough = 1;
    }
    return s;
}

float3 through_air(float3 c, float far) {
    const float clear = exp(-fogThick * far);
    return c * clear + fogColour * (1 - clear);
}

// Bright spots are folded before the samples of a pixel are averaged, so that an ember does not leave a staircase; how far ahead it is in alpha.
float4 folded(float3 c, float far) { return float4(c / (1 + max(c.r, max(c.g, c.b))), far); }

float4 PSSet(Mid i, bool front : SV_IsFrontFace) : SV_Target {
    const Part p = parts[i.part];
    Skin s = skin_of(i, p);
    const float3 way = eye - i.world, v = normalize(way);
    const float far = length(way);
    if (kind == EMBER) return folded(through_air(s.glow, far), i.pos.w);
    float3 plain = normalize(i.normal);
    if (kind == MELT) { plain = float3(0, 0, 1); i.light = matt_light(plain); }
    // The light was measured on the form; what the relief turns towards and away from comes from the view all round.
    const float3 base = matt_light(plain);
    const float3 light = max(i.light, 0) * clamp(matt_light(s.normal) / base, .15, 4);
    const float seen = saturate(1.6 * luma(max(i.light, 0)) / luma(base));                     // in the shade the bright things do not mirror either
    const float nv = saturate(abs(dot(s.normal, v)) + 1e-4);
    const float rough = calmer(clamp(s.rough, .06, 1), s.normal), coatRough = calmer(s.coatRough, s.normal);
    const float3 f0 = lerp(.04, s.colour, s.metal);
    const float2 ab = split(rough, nv);
    float3 r = reflect(-v, s.normal);
    r = normalize(r + plain * max(0, -dot(r, plain)) * 1.02);                            // never from below the surface
    const float hidden = seen * saturate(pow(abs(nv + s.open), rough * rough) - 1 + s.open);
    float3 c = s.colour * (1 - s.metal) * light;
    c += mirrored(r, rough) * (f0 * ab.x + ab.y) * hidden;
    if (s.coat > 0) {
        const float2 film = split(coatRough, nv);
        const float back = (.04 * film.x + film.y) * s.coat;
        c = c * (1 - back) + mirrored(r, coatRough) * back * hidden;
    }
    return folded(through_air(c + s.glow, far), i.pos.w);
}

// ---- the lens and the finish

struct Screen { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
Screen VSWhole(uint id : SV_VertexID) {
    Screen o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float3 unfolded(float4 c) { return c.rgb / max(1 - max(c.r, max(c.g, c.b)), 1e-3); }
float spread_of(float far) { return min(abs(far - lens.x) / max(far, 1e-3) * lens.y, lens.z); }

float4 PSLens(Screen i) : SV_Target {   // everything out of focus is spread over its circle, near things over what is behind them
    const float4 middle = picture.SampleLevel(edge, i.uv, 0);
    const float own = spread_of(middle.a);
    float3 sum = unfolded(middle);
    float count = 1, r = lens.w, a = 0;
    [loop] while (r < lens.z) {
        const float2 at = i.uv + float2(cos(a), sin(a)) * size.zw * r;
        const float4 c = picture.SampleLevel(edge, at, 0);
        float circle = spread_of(c.a);
        if (c.a > middle.a) circle = clamp(circle, 0, own * 2);
        const float in_ = smoothstep(r - .5, r + .5, circle);
        sum += lerp(sum / count, unfolded(c), in_);
        count += 1;
        r += lens.w / r;
        a += 2.39996323;
    }
    return float4(sum / count, middle.a);
}

float4 PSBright(Screen i) : SV_Target {
    float3 c = 0;
    [unroll] for (int k = 0; k < 4; ++k) c += min(picture.SampleLevel(edge, i.uv + size.zw * float2(k & 1 ? .5 : -.5, k & 2 ? .5 : -.5), 0).rgb, 30) / 4;
    const float most = max(c.r, max(c.g, c.b));
    return float4(c * smoothstep(1.6 * .7, 1.6 * 1.3, most) * max(most - 1.6 * .7, 0) / max(most, 1e-4), 1);
}
float4 PSHalve(Screen i) : SV_Target {
    float3 c = picture.SampleLevel(edge, i.uv, 0).rgb * .25;
    [unroll] for (int k = 0; k < 4; ++k) c += picture.SampleLevel(edge, i.uv + size.zw * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1), 0).rgb * .1875;
    return float4(c, 1);
}
float4 PSDouble(Screen i) : SV_Target {
    float3 c = picture.SampleLevel(edge, i.uv, 0).rgb * .25;
    [unroll] for (int k = 0; k < 4; ++k) {
        c += picture.SampleLevel(edge, i.uv + size.zw * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1), 0).rgb * .0625;
        c += picture.SampleLevel(edge, i.uv + size.zw * float2(k < 2 ? (k ? 1 : -1) : 0, k < 2 ? 0 : (k == 2 ? 1 : -1)), 0).rgb * .125;
    }
    return float4(c, 1);
}

float4 PSFinish(Screen i) : SV_Target {
    float3 c = picture.SampleLevel(edge, i.uv, 0).rgb + glowing.SampleLevel(edge, i.uv, 0).rgb * finish.w;
    c = lerp(luma(c), c, finish.y);
    const float2 off = i.uv - .5;
    c *= 1 - finish.z * span(dot(off, off), .05, .5);
    c = max(c * exp2(finish.x), 0);
    const float3 at = saturate((log2(c + exp2(cube.x)) - cube.x) / cube.y);
    c = colours.SampleLevel(edge, at * (1 - 1 / cube.z) + .5 / cube.z, 0).rgb;
    const float grain = frac(52.9829189 * frac(dot(i.pos.xy, float2(.06711056, .00583715)))) - .5;
    return float4(c + grain * cube.w, 1);
}
