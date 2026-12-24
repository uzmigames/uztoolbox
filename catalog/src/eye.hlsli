// An eye, for the pictures of this program that show a player (owner 2026-12-24: the quality bar of the players is Character Creator 5). A painted ball looks dead. What makes an eye alive is that
// its front is a clear window (the cornea) over a sunken iris: the iris is seen bent and moves behind the window, the light that enters gathers on the far side of it, and the window mirrors
// what stands round it.
// The mesh: one smooth surface, the ball with the window that stands out of it. Its tangent is the way the eye looks, the same at every point. Its pictures are seen from the front, `span` metres
// wide and high, the middle of the pupil in their middle; the normal map holds the vessels of the white and the fibres of the iris. No textures and no constants here: include it and call it.
// Linear light, lengths in metres.
#ifndef EYE_HLSLI
#define EYE_HLSLI

static const float EYE_LIMBUS = .0059;   // half the width of the iris
static const float EYE_DEEP = .0026;     // how far behind the top of the window it lies

struct Eye {
    float2 uv;           // where the pictures are seen, through the window
    float iris;          // 0 to 1: the window lies over it
    float3 axis, side, up;
    float2 out_;         // from the middle of the iris to the point that is seen, 1 at its edge
};

Eye eye_seen(float2 uv, float3 n, float3 axis, float3 v, float span) {
    Eye e;
    const float2 p = (uv - .5) * span * float2(1, -1);
    const float r = length(p) / EYE_LIMBUS;
    e.iris = 1 - smoothstep(.93, 1.08, r);
    e.axis = axis;
    e.side = normalize(cross(abs(axis.y) < .95 ? float3(0, 1, 0) : float3(0, 0, 1), axis));
    e.up = cross(axis, e.side);
    const float3 ray = refract(-v, n, 1 / 1.376);
    const float deep = EYE_DEEP * sqrt(saturate(1 - r * r)) + .0003;
    float2 q = p + float2(dot(ray, e.side), dot(ray, e.up)) * deep / max(-dot(ray, axis), .3);
    q *= min(1, EYE_LIMBUS * .985 / max(length(q), 1e-6));
    e.uv = lerp(uv, .5 + q / span * float2(1, -1), e.iris);
    e.out_ = q / EYE_LIMBUS;
    return e;
}

// The surface of the white with the relief of its vessels (relief: x and y of the normal map); the window itself is smooth.
float3 eye_white(Eye e, float3 n, float2 relief) { return normalize(n + (e.side * relief.x + e.up * relief.y) * (1 - e.iris)); }

// The matt part under a lamp, in place of saturate(dot(n, l)). The white is wet flesh: a soft and warm edge to its shade. The iris is a bowl: the side away from the lamp is lit the most.
float3 eye_matt(Eye e, float3 n, float2 relief, float3 l) {
    const float3 reach = float3(.42, .30, .26);
    const float3 white = saturate((dot(eye_white(e, n, relief), l) + reach) / (1 + reach));
    const float3 away = e.side * e.out_.x + e.up * e.out_.y;
    const float3 bowl = normalize(e.axis - away * .55 + e.side * relief.x + e.up * relief.y);
    const float into = saturate(dot(n, l) * .6 + dot(e.axis, l) * .6);
    const float gathered = pow(saturate(-dot(away, l)), 2);
    return lerp(white, into * (saturate(dot(bowl, l)) * 1.15 + gathered * 1.4), e.iris);
}

// The shine of a lamp on the wet surface, to be multiplied by its light. wide: how large the lamp is seen, as a roughness.
float eye_shine(float3 n, float3 v, float3 l, float wide) {
    const float3 h = normalize(l + v);
    const float nh = saturate(dot(n, h)), nl = saturate(dot(n, l)), nv = max(saturate(dot(n, v)), .05), a2 = pow(wide, 4), q = nh * nh * (a2 - 1) + 1;
    return nl * (.027 + .973 * pow(1 - saturate(dot(v, h)), 5)) * a2 / (3.14159265 * q * q) * .25 / max(nl * nv, .02);
}
// How much of what stands round is mirrored.
float eye_mirror(float3 n, float3 v) { return .027 + .60 * pow(1 - saturate(dot(n, v)), 5); }

#endif
