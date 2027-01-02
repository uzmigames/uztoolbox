// What an effect of UzVFX gets from us (vfx.cpp): how far each pixel is, and our picture with the light that the effect throws on it. An effect without a model is drawn by UzVFX alone.
#include "bindless.hlsli"

struct Lamp { float3 position; float radius; float3 colour; float unused; };   // metres; candela
cbuffer Seen : BLOCK(0) {
    float3 eye; float reach;          // the depth of our picture is this many metres from 0 to 1
    float3 right; float half_width;   // without perspective: metres from the middle to the side
    float3 up; float half_height;
    float3 forward; float model;
    float2 size; float lamps; float floored;   // 1: there is a floor, as high as `ground`
    float3 middle; float ground;      // the rest only for the light of the cinematic studio: its background as it is seen,
    float3 edge; float hue;           // and how its film sees colours
    float perspective; float2 planes; float unused;   // planes: of the camera, when its depth is not straight
    Lamp lamp[8];
};
BOUND Texture2D picture SLOT(0);
BOUND Texture2DMS<float, 4> depths SLOT(1);
BOUND Texture2D<float> away SLOT(2);

float4 VSVfx(uint id : SV_VertexID) : SV_Position { return float4(float2(id & 1, id >> 1) * float2(2, -2) + float2(-1, 1), 0, 1); }

float3 origin(float2 at) {
    const float2 p = (at / size * 2 - 1) * float2(half_width, -half_height);
    return eye + right * p.x + up * p.y;
}

// Metres from the eye, 0 where nothing is.
float PSVfxDepth(float4 at : SV_Position) : SV_Target {
    float near = 1;
    for (int i = 0; i < 4; ++i) near = min(near, depths.Load(int2(at.xy), i));
    return near < 1 ? near * reach : 0;
}

float straight(float v) { return v <= .04045 ? v / 12.92 : pow(abs(v + .055) / 1.055, 2.4); }
float3 straight(float3 v) { return float3(straight(v.r), straight(v.g), straight(v.b)); }
float screen(float v) { return v <= .0031308 ? v * 12.92 : 1.055 * pow(abs(v), 1 / 2.4) - .055; }

float3 place(int2 at, float metres) { return origin(at + .5) + forward * metres; }

// The way the surface faces, out of its neighbours: of the two on each side the one that lies nearer to it.
float3 facing(int2 at, float metres) {
    const int2 last = int2(size) - 1;
    float3 across[2];
    for (int axis = 0; axis < 2; ++axis) {
        const int2 one = axis ? int2(0, 1) : int2(1, 0);
        const float before = away.Load(int3(max(at - one, 0), 0)), after = away.Load(int3(min(at + one, last), 0));
        const float3 here = place(at, metres);
        across[axis] = after > 0 && (before <= 0 || abs(after - metres) < abs(before - metres)) ? place(at + one, after) - here : here - place(at - one, before > 0 ? before : metres);
    }
    const float3 n = cross(across[1], across[0]);
    const float3 to_eye = normalize(n + forward * -1e-9);
    return dot(to_eye, forward) > 0 ? -to_eye : to_eye;
}

float3 thrown(float3 position, float3 normal) {
    float3 light = 0;
    for (int i = 0; i < (int)lamps; ++i) {
        const float3 to = lamp[i].position - position;
        const float far = max(dot(to, to), .001), part = dot(to, to) / (lamp[i].radius * lamp[i].radius), window = saturate(1 - part * part);
        light += lamp[i].colour * (saturate(dot(normal, normalize(to))) * window * window / (far * 3.14159));   // as UzVFX does it
    }
    return light;
}

// The same picture in front of the film. The viewer's picture has been through its film already (shaders.hlsl, portrait_film): the way back gives the light that it was, the effect is laid into that, and the film sees
// both together. What the effect did not touch stays the picture that it was, to the bit.
float3 ray(float2 at) {
    const float2 p = (at / size * 2 - 1) * float2(half_width, -half_height);
    return perspective > 0 ? forward + right * p.x + up * p.y : forward;
}
float3 point_at(float2 at, float metres) { return perspective > 0 ? eye + ray(at) * metres : origin(at) + forward * metres; }

// As PSVfxDepth, and the floor where nothing else is: what burns on it lies on it, and its light makes a pool there. Seen from below there is none.
float PSVfxFar(float4 at : SV_Position) : SV_Target {
    float near = 1;
    [branch] if (model > 0) for (int i = 0; i < 4; ++i) near = min(near, depths.Load(int2(at.xy), i));
    if (near < 1) return planes.y > 0 ? planes.x * planes.y / (planes.y - near * (planes.y - planes.x)) : near * reach;
    const float down = ray(at.xy).y;
    if (floored < 1 || down > -1e-4) return 0;
    const float metres = (ground - point_at(at.xy, 0).y) / down;
    return metres > 0 && metres < 200 ? metres : 0;
}

float grain(float2 at) { return (frac(52.9829189 * frac(dot(at, float2(.06711056, .00583715)))) - .5) / 255; }
// The studio with nothing in it: portrait_over where nothing is covered.
float4 PSVfxStudio(float4 at : SV_Position) : SV_Target {
    const float2 off = (at.xy / size - float2(.5, .42)) * float2(size.x / size.y, 1);
    return float4(lerp(middle, edge, smoothstep(0, 1.05, length(off))) + grain(at.xy), 1);
}

float3 film(float3 x) { return saturate(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14)); }
float3 film_back(float3 y) {
    const float3 a = 2.51 - 2.43 * y, b = .03 - .59 * y;
    return (sqrt(max(b * b + .56 * a * y, 0)) - b) / (2 * a);
}
// The brightest channel is exact, for the film keeps it apart from the others; those are found in three steps, nearer than 1/255 of the screen (white itself is as bright as the film can tell).
float3 light_of(float3 seen) {
    const float3 v = pow(clamp(seen, 0, .998), 2.2);
    const float m = max(v.r, max(v.g, v.b)), most = max(film_back(m.xxx).x, 1e-6);
    float3 c = min(film_back(v), most);
    [unroll] for (int i = 0; i < 3; ++i) {
        const float3 p = c * (2.51 * c + .03), q = c * (2.43 * c + .59) + .14;
        const float3 slope = (1 - hue) * ((5.02 * c + .03) * q - p * (4.86 * c + .59)) / (q * q) + hue * m / most;
        c = clamp(c - ((1 - hue) * p / q + hue * c * m / most - v) / slope, 0, most);
    }
    return c;
}

float3 turned(int2 at, float metres) {   // `facing` for both cameras
    const int2 last = int2(size) - 1;
    const float3 here = point_at(at + .5, metres);
    float3 across[2];
    for (int axis = 0; axis < 2; ++axis) {
        const int2 one = axis ? int2(0, 1) : int2(1, 0);
        const float before = away.Load(int3(max(at - one, 0), 0)), after = away.Load(int3(min(at + one, last), 0));
        across[axis] = after > 0 && (before <= 0 || abs(after - metres) < abs(before - metres)) ? point_at(at + one + .5, after) - here : here - point_at(at - one + .5, before > 0 ? before : metres);
    }
    const float3 n = normalize(cross(across[1], across[0]) + forward * -1e-9);
    return dot(n, ray(at + .5)) > 0 ? -n : n;
}

// The light of our picture, and what the lamps of the effect add to it. a: 1 where they do.
float4 lit(float3 before, float4 at) {
    const int3 pixel = int3(at.xy, 0);
    const float metres = away.Load(pixel);
    if (metres <= 0 || lamps < 1) return float4(before, 0);
    const float3 light = thrown(point_at(at.xy, metres), turned(pixel.xy, metres));
    if (all(light < .0005)) return float4(before, 0);
    const float bright = max(dot(before, float3(.2126, .7152, .0722)), 1e-4);
    return float4(before + before * (clamp(bright, .03, .6) / bright) * light, 1);   // the studio lights a white surface with about 1: what is seen of a surface is its colour. Only in deep shadow and in a shine it is not
}
float4 PSVfxLight(float4 at : SV_Position) : SV_Target { return lit(light_of(picture.Load(int3(at.xy, 0)).rgb), at); }
float4 PSVfxRoom(float4 at : SV_Position) : SV_Target { return lit(picture.Load(int3(at.xy, 0)).rgb, at); }   // the picture is light already

BOUND Texture2D<float4> given SLOT(1);
// t0: our picture as it was; t1: the light that was given; t2: the same with the effect.
BOUND Texture2D<float4> with SLOT(2);
float4 PSVfxFilm(float4 at : SV_Position) : SV_Target {
    const int3 pixel = int3(at.xy, 0);
    const float4 before = given.Load(pixel), now = with.Load(pixel);
    if (before.a < .5 && all(before.rgb == now.rgb)) return picture.Load(pixel);
    const float3 c = max(now.rgb, 0);
    const float most = max(max(c.r, max(c.g, c.b)), 1e-6);
    return float4(pow(max(lerp(film(c), c / most * film(most.xxx), hue), 0), 1 / 2.2) + grain(at.xy), 1);
}

float4 PSVfxPicture(float4 at : SV_Position) : SV_Target {
    const int3 pixel = int3(at.xy, 0);
    const float metres = away.Load(pixel);
    const float4 seen = picture.Load(pixel);
    if (metres <= 0 || lamps < 1) return seen;
    const float3 light = thrown(place(pixel.xy, metres), facing(pixel.xy, metres));
    if (all(light < .0005)) return seen;   // the same value, not one that was turned twice
    const float3 before = straight(seen.rgb), sum = before + before * light * (1 - before);   // never whiter than white
    return float4(screen(sum.r), screen(sum.g), screen(sum.b), seen.a);
}
