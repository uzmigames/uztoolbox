// Leaves, blades and petals of the mode "render" (extras of the material {"leaf": 0 to 1}: how much): thin things that light goes through. The side that is turned away from the sun is not black but
// shines in the colour the light takes on inside, most of all against the sun; and a crown lets a little of it through from leaf to leaf.
// The normals of such cards are those of the crown or of the turf, not of the card: Pipeline/environment/foliage/README.md.
static const uint MAP_LEAF = 512;   // beside the others of shaders.hlsl

// From far the smaller pictures of a sheet thin out what is narrow, and a flower would stand in the air without its stalk: there the edge is laid further out (Ben Golus, "Anti-aliased alpha test").
float leaf_edge(float a, float2 uv) { return maps & MAP_LEAF ? a * (1 + max(0, baseMap.CalculateLevelOfDetail(aniso, uv)) * .22) : a; }

float3 leaf_through(float3 colour) { return colour * lerp(1, colour / max(most(colour), 1e-3), .55) * 1.7; }   // green turns to yellow-green, a white petal stays white

float4 on_leaf(Stood i, float3 colour, float3 crown, float3 n, float rough, float hollow) {
    const float3 v = normalize(eye - i.at), u = chance(i.clip.xy), up = normalize(n + float3(0, .45, 0)), open = normalize(crown + float3(0, .3, 0)), r = reflect(-v, n);
    const Seen sky = sky_around(i.at, open, up, r, rough, u);
    const float4 parts = quad_mean(float4(sky.sky, sky.mirror), i.clip.xy);
    const Around near_ = around(i.at, open, up, u.yzx, dot(parts.rgb, 1. / 3));
    const float4 back = quad_mean(float4(near_.light, near_.free), i.clip.xy);
    const float3 through = leaf_through(colour) * lineColor.x;
    hollow = min(hollow, lerp(1, back.a, .7));
    float3 light = hollow * parts.rgb * (colour * open_sky(up) + through * .35 * open_sky(-n)) / PI + lerp(hollow, 1, .5) * back.rgb * (colour + through * .3);
    const float gloss = .04 + .5 * pow(1 - saturate(dot(n, v)), 5) * (1 - rough);
    light += sky_at(r, max(rough, .5)) * gloss * parts.a * hollow * .5;
    [branch] if (any(sunLight > 0)) {
        const float seen = sun_seen(i.at, sunWay, u.x, i.clip.xy, .01), nl = dot(n, sunWay), toward = saturate(-dot(v, sunWay));
        const float4 at = float4(i.at, 1);
        const float first = sunMap.SampleLevel(outside, float2(dot(sunU, at), dot(sunV, at)), 0), thick = max(0, dot(sunD, at) - first * sunSpan.z);
        const float some = seen + (1 - seen) * .22 * exp(-thick * 2.5);                      // what came through the leaves before it
        light += sunLight * colour * saturate(nl * .75 + .25) * seen / PI;
        light += sunLight * through * (.30 * saturate(.55 - .6 * nl) + .95 * pow(toward, 5)) * some / PI;
        const float3 h = normalize(sunWay + v);
        light += sunLight * pow(saturate(dot(n, h)), 28) * .05 * (1 - rough) * seen;
    }
    return float4(min(max(hazed(light, i.at), 0), 2000), 1);
}
