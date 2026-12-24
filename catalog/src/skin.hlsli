// Bare skin, for every picture of this program that shows a player (owner 2026-12-24: "ele precisa ficar relativamente igual independente da iluminacao" - he has to look much the same
// whatever the light is). Light goes a little way into skin and comes out beside the place where it went in, red the farthest. So the edge of its shade is wide and red, small relief is
// soft, a thin part lets light through, and a shadow on it is never black. No textures, no constants: include it and call it. Linear light, lengths in metres.
#ifndef SKIN_HLSLI
#define SKIN_HLSLI

static const float3 SKIN_WRAP = float3(.28, .18, .13);      // how far round a form the light still reaches, as a cosine
static const float3 SKIN_SOFT = float3(.75, .50, .35);      // how much of the fine relief is lost in each colour
static const float3 SKIN_DEPTH = float3(.0045, .0016, .0009);
static const float3 SKIN_WARM = float3(1.04, 1, .88);       // the light in which its colour is meant to be seen
static const float SKIN_F0 = .028;

float skin_grey(float3 c) { return dot(c, float3(.2126, .7152, .0722)); }

// 0 to 1: whether this place of a skin material is skin. Dark cloth, hair and the black of an eye in the same picture are not as red, or much darker. The white of an eye counts as skin:
// light goes into it too, and it must not be brighter than the face round it. colour: linear.
float skin_part(float3 colour, float metal) {
    const float grey = skin_grey(colour);
    return max(smoothstep(1.7, 2.2, colour.r / max(colour.b, 1e-4)) * smoothstep(.02, .06, grey), smoothstep(.28, .42, grey)) * (1 - saturate(metal * 4));
}

// What a lamp gives to the matt part, in place of saturate(dot(n, l)). n: with the relief; flat_: without it.
float3 skin_wrapped(float3 n, float3 flat_, float3 l) {
    const float3 nl = lerp(dot(n, l), dot(flat_, l), SKIN_SOFT);
    const float3 reach = saturate((nl + SKIN_WRAP) / (1 + SKIN_WRAP));
    return reach * lerp(reach, 1, .55);
}
// The part of a lamp that is seen, 0 to 1, with the red of the flesh in the edge of the shadow.
float3 skin_edge(float seen) { return pow(saturate(seen), float3(.65, .9, 1)); }
// What comes through from a lamp behind it: way is how long the light goes inside.
float3 skin_through(float3 flat_, float3 l, float way) { return exp(-way / SKIN_DEPTH) * saturate(.25 - dot(flat_, l)); }

// The light that falls on it, evened out. usual: how strong it is on the bright side of a form in this weather; meant: how strong that side is to look, in any; keeps: how much of the
// difference between light and shade stays, 0 to 1; tint: how much of the colour of the light stays.
float3 skin_evened(float3 light, float usual, float meant, float keeps, float tint) {
    const float strong = max(skin_grey(light), 1e-6);
    return meant * pow(max(strong / max(usual, 1e-6), 1e-6), keeps) * lerp(SKIN_WARM, light / strong, tint);
}

// The shine of a lamp, to be multiplied by its light: most of it dull, a little of it from the film of grease on top, never a mirror.
float skin_gloss(float nh, float nl, float nv, float rough) {
    const float a2 = pow(rough, 4), q = nh * nh * (a2 - 1) + 1;
    return a2 / (3.14159265 * q * q) * .5 / max(nl * sqrt(a2 + (1 - a2) * nv * nv) + nv * sqrt(a2 + (1 - a2) * nl * nl), 1e-4);
}
float skin_shine(float3 n, float3 v, float3 l, float rough) {
    const float3 h = normalize(l + v);
    const float nl = saturate(dot(n, l)), nv = max(saturate(dot(n, v)), .05), nh = saturate(dot(n, h)), f = SKIN_F0 + (1 - SKIN_F0) * pow(1 - saturate(dot(v, h)), 5);
    const float gloss = lerp(skin_gloss(nh, nl, nv, clamp(rough * 1.25, .5, 1)), skin_gloss(nh, nl, nv, clamp(rough * .8, .34, 1)), .3);
    return nl * f * gloss / (1 + gloss * .35);   // it never grows into a white spot
}
#endif
