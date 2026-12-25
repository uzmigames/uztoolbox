// The interface (Dear ImGui), as its own backends draw it; and the next smaller level of a texture.
#include "bindless.hlsli"
cbuffer Ui : BLOCK(0) { float4x4 seen; };
BOUND Texture2D picture SLOT(7);
BOUND Texture2DArray layers SLOT(8);
SamplerState bilinear : register(s1);

struct Corner { float4 at : SV_Position; float4 colour : COLOR0; float2 uv : TEXCOORD0; };
Corner VSUi(float2 at : POSITION, float4 colour : COLOR0, float2 uv : TEXCOORD0) {
    Corner o; o.at = mul(seen, float4(at, 0, 1)); o.colour = colour; o.uv = uv; return o;
}
float4 PSUi(Corner i) : SV_Target { return i.colour * picture.SampleLevel(bilinear, i.uv, 0); }   // never a smaller level: the pictures of the list stay sharp

float4 PSSmallerLevel(float4 at : SV_Position, float2 uv : TEXCOORD) : SV_Target { return layers.SampleLevel(bilinear, float3(uv, 0), 0); }   // each texel is the mean of the four it stands for
