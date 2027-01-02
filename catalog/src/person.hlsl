// The person beside the model (person.cpp): plain clay under one soft lamp that goes with the camera, on clear ground.
#include "bindless.hlsli"
cbuffer Person : BLOCK(0) {
    float3 right; float half_wide;
    float3 up; float half_high;
    float3 back; float off;
    float3 target; float reach;
    float3 foot; float cosine;
    float3 clay; float sine;
};

struct Skin { float4 at : SV_Position; float3 normal : NORMAL; float high : TEXCOORD0; };

float3 turned(float3 p) { return float3(p.x * cosine + p.z * sine, p.y, p.z * cosine - p.x * sine); }   // +Z goes to where the camera stands

Skin VSPerson(float3 place : PLACE, float4 normal : NORMAL) {
    const float3 away = foot + turned(place) - target, n = turned(normal.xyz);
    const float z = dot(away, back);   // towards the eye
    Skin o;
    o.at.x = dot(away, right) / half_wide;
    o.at.y = dot(away, up) / half_high;
    if (off > 0) {   // as Camera::place: what is nearer than the target is larger
        const float first = off * .01, last = off + reach, deep = off - z;
        o.at.w = deep / off;
        o.at.z = (deep - first) * last / (last - first) / off;
    } else {
        o.at.w = 1;
        o.at.z = .5 - z / (2 * reach);
    }
    o.normal = float3(dot(n, right), dot(n, up), dot(n, back));
    o.high = place.y;
    return o;
}

float4 PSPerson(Skin i) : SV_Target {
    const float3 n = normalize(i.normal);
    const float lamp = saturate(dot(n, normalize(float3(-.45, .62, .64)))), sky = n.y * .5 + .5, rim = pow(1 - saturate(n.z), 3);
    const float light = .34 + .62 * lamp + .16 * sky + .18 * rim;
    return float4(saturate(clay * light * lerp(.82, 1, saturate(i.high / .5))), 1);   // a little darker towards the ground
}
