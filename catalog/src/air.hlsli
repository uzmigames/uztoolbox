// A scene that is lit like a photograph (asset.extras.photo, model.hpp): the damp air that lies over the ground, with the beams the sun makes in it, and the colours of the film.
// photo: 1 in such a scene; how much of the light a metre of the air at the ground takes; the height at which a third of it is left; how dark the corners are.

float forward(float turn, float g) { return (1 - g * g) / (4 * PI * pow(max(1 + g * g - 2 * g * turn, 1e-3), 1.5)); }

// Over the finished picture, before its samples are brought together. Alpha: what the air lets through of what lies behind it.
float4 PSDayAir(Behind i) : SV_Target {
    const float3 way = ahead + across * i.at.x + upward * i.at.y;                            // one metre straight ahead
    const float deep = away_of(depthSeen.Load((int2)i.clip.xy, (uint)before % 4)), metres = length(way), far = min(deep * metres, 160);
    const float3 d = way / metres, u = chance(i.clip.xy + 31);
    const float turn_ = dot(d, sunWay), beam = lerp(forward(turn_, .25), forward(turn_, .72), .45);
    static const uint STEPS_ = 28;
    float3 sum = 0;
    float left = 1, last = 0;
    [loop] for (uint k = 0; k < STEPS_; ++k) {
        const float a = (k + 1.) / STEPS_, next = far * a * sqrt(a), t = lerp(last, next, u.x);
        const float3 at = eye + d * t;
        const float takes = photo.y * exp(-max(at.y - ground, 0) / photo.z) * (next - last), stays = exp(-takes);
        const float4 p = float4(at, 1);
        const float s = sunMap.SampleLevel(outside, float2(dot(sunU, p), dot(sunV, p)), 0);
        const float sunny = s < 1 && dot(sunD, p) - s * sunSpan.z > 0 ? 0 : 1;
        sum += left * (1 - stays) * (sunLight * beam * sunny + openSky / PI * .55);
        left *= stays;
        last = next;
    }
    return float4(sum, left);
}

// The curve of Blender's "AgX - High Contrast", with which the 4K photographs are developed: the small AgX of `developed`, its numbers fitted to the cube of Pipeline/screenshots
// (agx-high-contrast.npz; on 20,000 colours 1.6% apart in the mean).
float3 photographed(float3 c, float2 uv) {
    static const float3x3 into = {.842479062253094, .0423282422610123, .0423756549057051, .0784335999999992, .878468636469772, .0784336, .0792237451477643, .0791661274605434, .879142973793104};
    static const float3x3 back = {1.19687900512017, -.0528968517574562, -.0529716355144438, -.0980208811401368, 1.15190312990417, -.0980434501171241, -.0990297440797205, -.0989611768448433, 1.15107367264116};
    const float2 off = uv - .5;
    c *= 6.4732 * (1 - photo.w * smoothstep(.05, .5, dot(off, off)));
    c = saturate((log2(max(mul(c, into), 1e-10)) + 12.47393) / (4.026069 + 12.47393));
    const float3 c2 = c * c, c4 = c2 * c2;
    c = 15.5 * c4 * c2 - 40.14 * c4 * c + 31.96 * c4 - 6.868 * c2 * c + .4298 * c2 + .1191 * c - .00232;
    c = pow(max(c, 0), 3.6859);
    const float grey = dot(c, float3(.2126, .7152, .0722));
    return saturate(mul(grey + .8805 * (c - grey), back));
}
