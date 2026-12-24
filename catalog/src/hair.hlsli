// Hair, for the pictures of this program that show a player (owner 2026-12-24: the quality bar of the players is Character Creator 5). A hair is a thin glass rod with colour in it. It has no
// bright side as a leaf has, but two shines that run across the locks as bands: a white one from its skin, moved a little to the root, and a wide one in its own colour from its inside, moved to
// the tip; and light from behind shines through it. After Marschner and others 2003, in the short form games use (Karis 2016).
// The mesh: its tangent is the way of the hair from root to tip, its normal that of the lock. No textures and no constants here: include it and call it. Linear light.
#ifndef HAIR_HLSLI
#define HAIR_HLSLI

float hair_bell(float width, float x) { return exp(-.5 * x * x / (width * width)) / (2.5066283 * width); }

// Another number, 0 to 1, for each hair: its place in the picture of colours, which has two rows for each line of hairs.
float hair_own(float2 uv) { return frac(uv.x * 977.3 + uv.y * .37); }

// What a lamp gives, to be multiplied by its light and by the part of it that is seen. t: the way of the hair; n: of the lock; rough: how wide the bands are; own: hair_own.
float3 hair_lamp(float3 t, float3 n, float3 v, float3 l, float3 colour, float rough, float own) {
    const float tl = dot(t, l), tv = dot(t, v), sum = tl + tv, wide = clamp(rough * rough, .06, 1), lean = (own - .5) * .10;
    const float cosL = sqrt(saturate(1 - tl * tl)), cosV = sqrt(saturate(1 - tv * tv));
    const float3 lp = (l - t * tl) / max(cosL, 1e-3), vp = (v - t * tv) / max(cosV, 1e-3), dye = max(colour, 1e-4);
    const float turned = clamp(dot(lp, vp), -1, 1), half_ = sqrt(saturate(.5 + .5 * turned)), vh = saturate(dot(v, normalize(l + v)));
    const float fresnel = .046 + .954 * pow(1 - vh, 5), grey = dot(dye, 1 / 3.);
    const float lit = saturate(dot(n, l) * .75 + .35) * grey / (grey + .012);   // a hair that lies deep comes with a darker colour: the light has gone through others before it, so it shines less too
    float3 sum_ = hair_bell(wide * .9, sum + .07 + lean) * .11 * half_ * fresnel * lit;                                   // from its skin
    sum_ += hair_bell(wide * 2, sum - .10 + lean) * .5 * pow(dye, .75) * exp(3.2 * turned - 3.4) * .7 * lit;              // in, mirrored at the back, out again
    sum_ += hair_bell(wide * 1.5, sum - .035 + lean) * .5 * pow(dye, .5 / max(half_, .3)) * exp(-3.65 * turned - 3.98) * .9;   // straight through, seen against the light
    sum_ += colour / 3.14159265 * lerp(saturate(dot(n, l) * .6 + .4), cosL * saturate(dot(vp, l) * .5 + .5), .4);         // thrown about between the hairs
    return max(sum_, 0) * lerp(.6, 1, cosV);
}

#endif
