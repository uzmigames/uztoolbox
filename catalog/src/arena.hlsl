// The test ground of the player animations: a body on blocks under a sun, or on a dark stage. Its own picture; the studio of the models is not touched by it.
#include "bindless.hlsli"
cbuffer Frame : BLOCK(0) {
    float4x4 view_proj, sun_near, sun_far;
    float3 eye; float stage;                 // stage: 0 the yard by day, 1 the dark stage
    float3 sun; float edge;
    float4 right, up, ahead;                 // of the eye; w: half the height and the width it sees at 1 m
    float2 size; float near_reach, far_reach;  // of the two maps of shadows, in metres
    float3 focus; float near_plane;
    float far_plane, normal_way, ao_reach, body_only;
};
struct Bone { float4 x, y, z; };
BOUND StructuredBuffer<Bone> bones SLOT(0);
BOUND Texture2D colour_map SLOT(1);
BOUND Texture2D normal_map SLOT(2);
BOUND Texture2D orm_map SLOT(3);
BOUND Texture2DArray<float> shadows SLOT(4);
BOUND Texture2DMS<float, 4> depth_map SLOT(5);
BOUND Texture2D<float4> light_map SLOT(6);
BOUND Texture2D<float2> ao_map SLOT(7);
SamplerState smooth_repeat : register(s0);
SamplerComparisonState in_shadow : register(s6);
SamplerState smooth_clamp : register(s1);

static const float PI = 3.14159265;
#include "skin.hlsli"

float noise(float2 at) { return frac(52.9829189 * frac(dot(at, float2(.06711056, .00583715)))); }   // even over the pixels
float hash(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.547); }
float patches(float2 p) {
    float2 i = floor(p), f = frac(p); f = f * f * (3 - 2 * f);
    return lerp(lerp(hash(i), hash(i + float2(1, 0)), f.x), lerp(hash(i + float2(0, 1)), hash(i + 1), f.x), f.y);
}

float3 sky(float3 way) {
    float h = saturate(way.y);
    float3 day = lerp(float3(.62, .70, .80), float3(.13, .26, .50), pow(h, .5)) * .95;
    float toward = saturate(dot(way, sun));
    day += float3(1, .82, .58) * (pow(toward, 6) * .10 + pow(toward, 90) * .5);
    float3 dark = lerp(float3(.105, .100, .098), float3(.020, .021, .025), pow(saturate(way.y * 1.25 + .05), .55));
    return lerp(day, dark, stage);
}
float3 sky_light(float3 n) {   // what comes from everywhere; the ground gives some back
    float up_ = n.y * .5 + .5;
    float3 day = lerp(float3(.30, .27, .23), float3(.62, .74, .95), up_) * .50;
    float3 dark = lerp(float3(.12, .105, .09), float3(.30, .32, .37), up_) * .62;
    return lerp(day, dark, stage);
}
float3 sun_light() { return lerp(float3(4.1, 3.55, 2.8), float3(4.3, 3.85, 3.3), stage); }

float shade(float3 place, float3 n, float2 pixel) {
    float3 p = place + n * .012;
    float4 a = mul(sun_near, float4(p, 1));
    float2 edge_ = abs(a.xy);
    bool close = max(edge_.x, edge_.y) < .97;
    float4 at = close ? a : mul(sun_far, float4(place + n * .06, 1));
    if (max(abs(at.x), abs(at.y)) > .995) return 1;
    float2 uv = at.xy * float2(.5, -.5) + .5;
    float reach = close ? near_reach : far_reach, soft = (close ? .022 : .05) / (reach * 2);
    float turn = noise(pixel) * 2 * PI, sum = 0;
    [loop] for (int i = 0; i < 16; ++i) {
        float r = sqrt((i + .5) / 16), t = i * 2.3999632 + turn;
        sum += shadows.SampleCmpLevelZero(in_shadow, float3(uv + float2(cos(t), sin(t)) * r * soft, close ? 0 : 1), at.z - (close ? .0006 : .0012));
    }
    return sum / 16;
}

float ggx(float nh, float rough) { float a = rough * rough, a2 = a * a, d = nh * nh * (a2 - 1) + 1; return a2 / (PI * d * d); }
float smith(float nl, float nv, float rough) { float k = (rough + 1) * (rough + 1) / 8; return 1 / ((nl * (1 - k) + k) * (nv * (1 - k) + k) * 4); }
float3 shine(float3 n, float3 v, float3 l, float rough, float3 f0) {
    float3 h = normalize(v + l);
    float nl = saturate(dot(n, l)), nv = saturate(dot(n, v)) + 1e-4;
    return ggx(saturate(dot(n, h)), rough) * smith(nl, nv, rough) * (f0 + (1 - f0) * pow(1 - saturate(dot(v, h)), 5)) * nl;
}
float3 far_away(float3 light, float3 place) {
    float3 way = place - eye;
    float d = length(way);
    float mist = 1 - exp(-pow(abs(d * lerp(.0105, .042, stage)), lerp(1.6, 2.2, stage)));
    return lerp(light, sky(normalize(float3(way.x, max(way.y, 0) , way.z))), mist);
}

// ---- blocks and ground

struct World { float4 at : SV_Position; float3 place : PLACE; float3 normal : NORMAL; float3 colour : COLOUR; };
World VSWorld(float3 place : PLACE, float3 normal : NORMAL, float3 colour : COLOUR) {
    World o; o.at = mul(view_proj, float4(place, 1)); o.place = place; o.normal = normal; o.colour = colour; return o;
}
float4 VSWorldShadow(float3 place : PLACE, uint far_one : SV_InstanceID) : SV_Position { return mul(body_only > .5 ? sun_near : sun_far, float4(place, 1)); }

float lines(float2 p, float width) {   // after Ben Golus: even far away they neither flicker nor get thick
    float2 w = float2(length(float2(ddx(p.x), ddy(p.x))), length(float2(ddx(p.y), ddy(p.y))));
    float2 drawn = clamp(width, w, .5), soft = w * 1.5;
    float2 g = smoothstep(drawn + soft, drawn - soft, abs(frac(p - .5) - .5) * 2);
    g *= saturate(width / drawn);
    g = lerp(g, width, saturate(w * 2 - 1));
    return lerp(g.x, 1, g.y);
}
float ring(float r, float at, float width) { float w = fwidth(r); return smoothstep(width + w, width, abs(r - at)) ; }

float4 PSWorld(World i) : SV_Target {
    float3 n = normalize(i.normal), v = normalize(eye - i.place), a = abs(n);
    float2 p = a.y > .55 ? i.place.xz : a.x > a.z ? i.place.zy : i.place.xy;
    bool ground = i.colour.x < 0;
    float3 colour = ground ? lerp(float3(.215, .22, .23), float3(.185, .180, .175), stage) : i.colour * lerp(.62, 1, stage);
    float worn = patches(p * .55) * .5 + patches(p * 2.3) * .3 + patches(p * 9.1) * .2;
    colour *= .86 + .28 * worn;
    float fine = lines(p, .018), wide = lines(p / 5, .0075), quarter = lines(p * 4, .02);
    float mark = saturate(fine * .55 + quarter * .10 * (1 - stage));
    colour = lerp(colour, colour * lerp(1.45, 1.9, stage) + .02, mark);
    colour = lerp(colour, lerp(float3(.72, .56, .30), float3(.50, .40, .24), stage), wide * (ground ? .75 : 0));
    if (ground && stage > .5) {   // the circle the clips are shown in, with the four directions
        float r = length(i.place.xz);
        float t = atan2(i.place.x, i.place.z), eighth = abs(frac(t / (PI / 4) + .5) - .5) * (PI / 4) * r;
        float w = fwidth(r);
        float tick = smoothstep(.012 + w, .012, eighth) * step(2.25, r) * step(r, 2.5);
        colour = lerp(colour, float3(.62, .52, .34), saturate(ring(r, 2.5, .012) + ring(r, 1, .006) * .6 + tick));
        colour *= lerp(1, .42, smoothstep(2.52, 2.52 + w + .02, r) * .6);
    }
    if (!ground && a.y < .55) {   // height: a stronger line at every metre of a wall
        float w = fwidth(i.place.y);
        colour = lerp(colour, float3(.66, .54, .34), smoothstep(.008 + w, .008, abs(frac(i.place.y + .5) - .5)) * step(.5, i.place.y) * .55);
    }
    float rough = lerp(.62, .82, worn);
    float light = shade(i.place, n, i.at.xy);
    float3 key = sun_light() * light;
    if (stage > .5) key *= smoothstep(13, 2.0, length(i.place.xz - focus.xz)) ;
    float3 out_ = colour / PI * key * saturate(dot(n, sun)) + key * shine(n, v, sun, rough, .04);
    float3 r = reflect(-v, n);
    out_ += colour * sky_light(n) * lerp(1, smoothstep(16, 1, length(i.place.xz - focus.xz)), stage) + sky(r) * (.04 + .5 * pow(1 - saturate(dot(n, v)), 5) * (1 - rough)) * .5;
    return float4(far_away(out_, i.place), 1);
}

// ---- the body

struct Body { float4 at : SV_Position; float3 place : PLACE; float3 normal : NORMAL; float2 uv : UV; };
float3 bent(float4 p, uint4 b, float4 w) {
    float3 o = 0;
    [unroll] for (int i = 0; i < 4; ++i) { Bone m = bones[b[i]]; o += w[i] * float3(dot(m.x, p), dot(m.y, p), dot(m.z, p)); }
    return o;
}
Body VSBody(float3 place : PLACE, float4 normal : NORMAL, float2 uv : UV, uint4 b : BONES, float4 w : WEIGHTS) {
    Body o;
    o.place = bent(float4(place, 1), b, w);
    o.normal = normalize(bent(float4(normal.xyz, 0), b, w));
    o.uv = uv;
    o.at = mul(view_proj, float4(o.place, 1));
    return o;
}
float4 VSBodyShadow(float3 place : PLACE, float4 normal : NORMAL, float2 uv : UV, uint4 b : BONES, float4 w : WEIGHTS) : SV_Position {
    return mul(body_only > .5 ? sun_near : sun_far, float4(bent(float4(place, 1), b, w), 1));
}

float4 PSBody(Body i) : SV_Target {
    float3 flat_ = normalize(i.normal), v = normalize(eye - i.place);
    float3 px = ddx(i.place), py = ddy(i.place);
    float2 ux = ddx(i.uv), uy = ddy(i.uv);
    float3 a = cross(py, flat_), b = cross(flat_, px);
    float3 t = a * ux.x + b * uy.x, s = a * ux.y + b * uy.y;
    float scale = rsqrt(max(max(dot(t, t), dot(s, s)), 1e-20));
    float2 xy = normal_map.Sample(smooth_repeat, i.uv).xy * 2 - 1;
    xy.y *= normal_way;
    float3 m = float3(xy, sqrt(saturate(1 - dot(xy, xy))));
    float3 n = normalize(t * scale * m.x + s * scale * m.y + flat_ * m.z);
    float3 colour = colour_map.Sample(smooth_repeat, i.uv).rgb, orm = orm_map.Sample(smooth_repeat, i.uv).rgb;
    float rough = clamp(orm.g, orm.b > .9 ? .08 : .28, 1), closed = orm.r;   // an eye is wet: no skin, and very smooth
    float light = shade(i.place, flat_, i.at.xy);
    float3 key = sun_light() * light;
    float nl = dot(n, sun);
    float skin = skin_part(colour, orm.b);
    // owner 2026-12-24: a little less shine on the face, and a shade that is less dark; the bright side stays as it was
    float3 everywhere = PI * sky_light(n) * closed;
    float usual = skin_grey(sun_light() + PI * sky_light(sun));
    float3 flesh = skin_evened(sun_light() * skin_wrapped(n, flat_, sun) * skin_edge(light) + everywhere, usual, usual, .76, 1);
    float3 cloth = key * saturate(nl) + everywhere * lerp(1, colour, .25);
    float3 out_ = colour / PI * lerp(cloth, flesh, skin) + key * lerp(shine(n, v, sun, rough, .028), .85 * skin_shine(n, v, sun, rough), skin) * closed;
    float3 r = reflect(-v, n);
    float grazing = pow(1 - saturate(dot(n, v)), 5);
    out_ += lerp(sky(r), sky_light(r), rough) * (.028 + (1 - rough) * .6 * grazing) * closed * lerp(1, .85, skin);
    if (stage > .5) {                                                      // two lamps behind, so that the outline stands off the dark
        float3 left = normalize(float3(-.75, .55, -.62)), other = normalize(float3(.85, .35, -.45));
        out_ += float3(1.5, 1.9, 2.6) * (colour / PI * saturate(dot(n, left)) + lerp(shine(n, v, left, rough, .028), skin_shine(n, v, left, rough), skin)) * closed;
        out_ += float3(1.5, 1.15, .8) * .8 * (colour / PI * saturate(dot(n, other)) + lerp(shine(n, v, other, rough, .028), skin_shine(n, v, other, rough), skin)) * closed;
    }
    return float4(far_away(out_, i.place), 1);
}

// ---- another figure: a horse with its tack and its hair

cbuffer Part : BLOCK(1) {
    float4 tint;
    float cutoff, strands, metal, roughness;
    float has_normal, has_orm, dyed;
    float spare_;
    uint4 hues;
    float4 middles;
    float4 glow;                                                           // rgb: times its map; nothing without one
};
BOUND Texture2D glow_map SLOT(27);
#include "hue.hlsli"
struct Cast { float4 at : SV_Position; float2 uv : UV; };
Cast VSFigureShadow(float3 place : PLACE, float4 normal : NORMAL, float2 uv : UV, uint4 b : BONES, float4 w : WEIGHTS) {
    Cast o;
    o.at = VSBodyShadow(place, normal, uv, b, w);
    o.uv = uv;
    return o;
}
void PSFigureShadow(Cast i) { clip(colour_map.Sample(smooth_repeat, i.uv).a * tint.a - max(cutoff, .01)); }

// Hair is torn at each of the four samples of a pixel by itself, as PSCloth of shaders.hlsl: tested once a pixel, the thin end of a tail falls into loose dots.
struct Torn { float4 color : SV_Target; uint seen : SV_Coverage; };
Torn PSFigure(Body i) {
    Torn o;
    float2 across = ddx(i.uv) * .5, down = ddy(i.uv) * .5;
    float whole = tint.a * (1 + max(0, colour_map.CalculateLevelOfDetail(smooth_repeat, i.uv) - 1) * .22);
    o.seen = cutoff > 0 ? 0 : 15;
    [unroll] for (uint k = 0; k < 4; ++k) if (cutoff > 0 && colour_map.SampleGrad(smooth_repeat, AT_SAMPLE(i.uv, k), across, down).a * whole > cutoff) o.seen |= 1u << k;
    if (!o.seen) discard;
    float4 seen = colour_map.Sample(smooth_repeat, i.uv) * tint;
    float3 flat_ = normalize(i.normal), v = normalize(eye - i.place);
    if (dot(flat_, v) < 0 && cutoff > 0) flat_ = -flat_;
    float3 px = ddx(i.place), py = ddy(i.place);
    float2 ux = ddx(i.uv), uy = ddy(i.uv);
    float3 a = cross(py, flat_), b = cross(flat_, px);
    float3 t = a * ux.x + b * uy.x, s = a * ux.y + b * uy.y;
    float scale = rsqrt(max(max(dot(t, t), dot(s, s)), 1e-20));
    float2 xy = (normal_map.Sample(smooth_repeat, i.uv).xy * 2 - 1) * has_normal;
    xy.y *= -normal_way;                                                   // these maps have green up
    float3 m = float3(xy, sqrt(saturate(1 - dot(xy, xy))));
    float3 n = normalize(t * scale * m.x + s * scale * m.y + flat_ * m.z);
    float3 orm = lerp(float3(1, 1, 1), orm_map.Sample(smooth_repeat, i.uv).rgb, has_orm) * float3(1, roughness, metal), own_light = 0;
    [branch] if (dyed > 0) own_light = hued(dyeMask.Sample(smooth_repeat, i.uv), seen.rgb, orm.g, orm.b);
    [branch] if (any(glow.rgb > 0)) own_light += glow.rgb * glow_map.Sample(smooth_repeat, i.uv).rgb;
    float rough = clamp(orm.g, strands > .5 ? .55 : .12, 1), closed = orm.r;
    float3 f0 = lerp(float3(.04, .04, .04), seen.rgb, orm.b), colour = seen.rgb * (1 - orm.b);
    float light = shade(i.place, flat_, i.at.xy);
    float3 key = sun_light() * light;
    float nl = lerp(saturate(dot(n, sun)), saturate(dot(n, sun) * .6 + .4), strands);   // light goes round and through a lock
    float3 everywhere = PI * sky_light(n) * closed;
    float3 out_ = colour / PI * (key * nl + everywhere * lerp(float3(1, 1, 1), colour, .25)) + key * shine(n, v, sun, rough, f0) * closed * lerp(1, .5, strands);
    float3 r = reflect(-v, n);
    float grazing = pow(1 - saturate(dot(n, v)), 5);
    out_ += lerp(sky(r), sky_light(r), rough) * (f0 + (1 - rough) * .6 * grazing) * closed * (1 - strands);
    o.color = float4(far_away(out_ + own_light, i.place), 1);
    return o;
}

// ---- the whole picture

struct Whole { float4 at : SV_Position; float2 uv : UV; };
Whole VSAll(uint i : SV_VertexID) {
    Whole o; o.uv = float2((i << 1) & 2, i & 2); o.at = float4(o.uv * float2(2, -2) + float2(-1, 1), 1, 1); return o;
}
float3 way_through(float2 uv) { return ahead.xyz + right.xyz * right.w * (uv.x * 2 - 1) + up.xyz * up.w * (1 - uv.y * 2); }
float4 PSBehind(Whole i) : SV_Target { return float4(sky(normalize(way_through(i.uv))), 1); }

float deep(int2 at) {
    float z = depth_map.Load(clamp(at, 0, int2(size) - 1), 0);
    return near_plane * far_plane / (far_plane - z * (far_plane - near_plane));
}
float3 seen(int2 at) { float2 uv = (at + .5) / size; return float3((uv.x * 2 - 1) * right.w, (1 - uv.y * 2) * up.w, 1) * deep(at); }

float2 PSNear(Whole i) : SV_Target {   // how much stands close around a point (after the Alchemy method), at half size
    int2 at = int2(i.at.xy) * 2;
    float3 p = seen(at);
    if (p.z > 60) return float2(1, p.z);
    float3 l = p - seen(at - int2(2, 0)), r = seen(at + int2(2, 0)) - p, u = p - seen(at - int2(0, 2)), d = seen(at + int2(0, 2)) - p;
    float3 n = normalize(cross(abs(u.z) < abs(d.z) ? u : d, abs(l.z) < abs(r.z) ? l : r));
    if (dot(n, p) > 0) n = -n;
    float reach = ao_reach / p.z / up.w * size.y * .5, turn = noise(i.at.xy) * 2 * PI, sum = 0;
    [loop] for (int k = 0; k < 14; ++k) {
        float a = (k + .5) / 14, t = k * 2.3999632 + turn;
        float3 q = seen(at + int2(float2(cos(t), sin(t)) * a * min(reach, 220))) - p;
        float d2 = dot(q, q), near = saturate(1 - d2 / (ao_reach * ao_reach));
        sum += max(0, dot(q, n) - .012 - .0016 * p.z) / (d2 + .004) * near;
    }
    return float2(saturate(1 - sum * .11), p.z);
}

float3 developed(float3 x) {   // a film curve (after Narkowicz), a little softer in the lights
    x *= .74;
    return saturate(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14));
}
float4 PSShow(Whole i) : SV_Target {
    int2 at = int2(i.at.xy);
    float z = deep(at), sum = 0, weight = 1e-4;
    [unroll] for (int y = -2; y <= 2; ++y)
        [unroll] for (int x = -2; x <= 2; ++x) {
            float2 s = ao_map.SampleLevel(smooth_clamp, i.uv + float2(x, y) * 2 / size, 0);
            float w = 1 / (.02 + abs(s.y - z) / z * 12);
            sum += s.x * w; weight += w;
        }
    float ao = z > 60 ? 1 : sum / weight;
    float3 c = light_map.Load(int3(at, 0)).rgb;
    c *= lerp(1, ao, .85);
    float2 q = i.uv * 2 - 1;
    c *= 1 - dot(q, q) * lerp(.05, .16, stage);
    c = pow(developed(c), 1 / 2.2);
    return float4(c + (noise(i.at.xy + 17) - .5) / 255, 1);
}
