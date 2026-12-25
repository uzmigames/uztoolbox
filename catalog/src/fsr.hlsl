// AMD FidelityFX Super Resolution 1 (third_party/fsr1, MIT): a picture drawn small becomes a full-size one. EASU finds the
// edges and enlarges along them, RCAS gives back the contrast that costs. Both want what the lit pass writes: antialiased
// colours, encoded to sRGB.
#define A_GPU 1
#define A_HLSL 1
#include "bindless.hlsli"
#include "../third_party/fsr1/ffx_a.h"

cbuffer Object : BLOCK(1) { float4 sizes; float sharpness; };   // small, full; 0 is the sharpest, each 1 halves it
BOUND Texture2D sourceMap SLOT(7);
SamplerState bilinear : register(s1);   // clamp

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return sourceMap.GatherRed(bilinear, p); }
AF4 FsrEasuGF(AF2 p) { return sourceMap.GatherGreen(bilinear, p); }
AF4 FsrEasuBF(AF2 p) { return sourceMap.GatherBlue(bilinear, p); }
#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return sourceMap.Load(int3(clamp(p, 0, int2(sizes.zw) - 1), 0)); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "../third_party/fsr1/ffx_fsr1.h"

float4 PSEasu(float4 at : SV_Position) : SV_Target {
    AU4 a, b, c, d;
    FsrEasuCon(a, b, c, d, sizes.x, sizes.y, sizes.x, sizes.y, sizes.z, sizes.w);
    AF3 color;
    FsrEasuF(color, AU2(at.xy), a, b, c, d);
    return float4(color, 1);
}
float4 PSRcas(float4 at : SV_Position) : SV_Target {
    AU4 how;
    FsrRcasCon(how, sharpness);
    AF3 color;
    FsrRcasF(color.r, color.g, color.b, AU2(at.xy), how);
    return float4(color, 1);
}
