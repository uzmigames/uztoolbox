// A hue on what is painted (Docs/analysis/player-equipment/04-hues-and-skins.md): the light of the paint chooses the place in a strip of 64 steps, so the folds, the wear and the dirt of the paint stay.
// Whoever includes this has `uint4 hues; float4 middles;` in its block for one object: the number of the hue of each channel of the mask (0: as painted), and the light in the middle of that area.
BOUND Texture2D dyeMask SLOT(25);      // one area a channel
BOUND Texture2D hueStrips SLOT(26);    // 64 wide, two rows a hue: linear colour and its glow; what is added to rough and to metal
static const float HUE_STEPS = 64, HUE_STOPS = 6;   // from the darkest to the lightest step

float3 hued(const float4 mask, inout float3 colour, inout float rough, inout float metal) {   // returns the light of its own
    const float light = max(dot(colour, float3(.2126, .7152, .0722)), 1e-6);
    float3 glow = 0;
    [unroll] for (uint k = 0; k < 4; ++k) [branch] if (hues[k] > 0 && mask[k] > 0) {
        const float at = saturate(.5 + log2(light / middles[k]) / HUE_STOPS) * (HUE_STEPS - 1);
        const int step = min((int)at, (int)HUE_STEPS - 2), row = 2 * ((int)hues[k] - 1);
        const float4 dye = lerp(hueStrips.Load(int3(step, row, 0)), hueStrips.Load(int3(step + 1, row, 0)), at - step);
        const float2 more = lerp(hueStrips.Load(int3(step, row + 1, 0)).rg, hueStrips.Load(int3(step + 1, row + 1, 0)).rg, at - step);
        colour = lerp(colour, dye.rgb, mask[k]);
        rough = saturate(rough + more.x * mask[k]);
        metal = saturate(metal + more.y * mask[k]);
        glow += dye.rgb * dye.a * mask[k];
    }
    return glow;
}
