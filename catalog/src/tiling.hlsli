// Stone that repeats, laid over a piece as the engine lays it (owner 2026-12-24, on the Basalt Wall: "essa aki parece ta lavado de tao baixa a qualidade q ta" - this one looks washed out,
// so low is its quality). A piece of twelve metres has one small square of the shared sheet, which already holds this stone as coarsely as its texels are, with ash, soot and worn edges on
// top. What the stone has beyond those texels is added here from its own pictures: sharp, less as coarse as the sheet has it. From far away both are the same, and nothing is added.
// Three planes in the place where the thing stands, so that its size does not stretch the stone (stone_look.py; ue_materials.py of the Abyssal Dungeon).
Texture2D tileColour : register(t20);
Texture2D tileNormal : register(t21);
Texture2D tileOrm : register(t22);

// lineColor: metres to its repeat, that of the fine relief as a part of it, the strength of both reliefs
void lay_stone(float3 at, float3 flat_, float2 uv, inout float3 colour, inout float rough, inout float occlusion, inout float3 n) {
    const float3 atX = ddx(at), atY = ddy(at), p = float3(at.x, -at.z, at.y) / lineColor.x, pX = float3(atX.x, -atX.z, atX.y) / lineColor.x, pY = float3(atY.x, -atY.z, atY.y) / lineColor.x;   // the pictures were laid with Z up
    const float2 uvX = ddx(uv), uvY = ddy(uv);
    float2 sheet, tile;
    baseMap.GetDimensions(sheet.x, sheet.y);
    tileColour.GetDimensions(tile.x, tile.y);
    const float one = lineColor.x / tile.x;   // metres of one texel of the stone; then of the sheet, and of a pixel
    const float texel = sqrt(length(cross(atX, atY)) / max(abs(uvX.x * uvY.y - uvX.y * uvY.x) * sheet.x * sheet.y, 1e-12)), far = max(length(atX), length(atY)), pixel = max(min(length(atX), length(atY)), far / 16);
    const float seen = max(log2(pixel / one), 0), held = max(log2(texel / one), seen), more = saturate(held - seen);
    float3 w = pow(abs(float3(flat_.x, flat_.z, flat_.y)), 6);
    w /= max(w.x + w.y + w.z, 1e-4);
    w = max(w - .02, 0);
    w /= max(w.x + w.y + w.z, 1e-4);
    float3 sharp = 0, coarse = 0, relief = 0;
    float2 sharpOrm = 0, coarseOrm = 0;
    [loop] for (uint k = 0; k < 3; ++k) {
        [branch] if (w[k] <= 0) continue;
        const float2 q = k == 0 ? float2(p.y, -p.z) : k == 1 ? float2(p.x, -p.z) : p.xy, qX = k == 0 ? float2(pX.y, -pX.z) : k == 1 ? float2(pX.x, -pX.z) : pX.xy, qY = k == 0 ? float2(pY.y, -pY.z) : k == 1 ? float2(pY.x, -pY.z) : pY.xy;
        float2 r = 0;
        [branch] if (more > 0) {
            sharp += tileColour.SampleGrad(aniso, q, qX, qY).rgb * w[k];
            coarse += tileColour.SampleLevel(aniso, q, held).rgb * w[k];
            sharpOrm += tileOrm.SampleGrad(aniso, q, qX, qY).rg * w[k];
            coarseOrm += tileOrm.SampleLevel(aniso, q, held).rg * w[k];
            r = (tileNormal.SampleGrad(aniso, q, qX, qY).xy - tileNormal.SampleLevel(aniso, q, held).xy) * 2 * lineColor.z * more;
        }
        r += (tileNormal.SampleGrad(aniso, q / lineColor.y, qX / lineColor.y, qY / lineColor.y).xy * 2 - 1) * lineColor.w;
        relief += w[k] * (k == 0 ? float3(0, r.x, -r.y) : k == 1 ? float3(r.x, 0, -r.y) : float3(r, 0));
    }
    if (maps & MAP_COLOR) colour *= lerp(1, clamp(sharp / max(coarse, 1e-4), .4, 2.5), more);
    if (maps & MAP_ORM) rough = saturate(rough + (sharpOrm.g - coarseOrm.g) * more);
    if (maps & MAP_AO) occlusion = saturate(occlusion * lerp(1, clamp(sharpOrm.r / max(coarseOrm.r, 1e-3), .4, 2.5), more));
    if (maps & MAP_NORMAL) n = normalize(n + float3(relief.x, relief.z, -relief.y));
}
