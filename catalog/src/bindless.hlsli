// How the shaders get what they read. For Direct3D 12 (UZ_BINDLESS, Shader Model 6.6) as UzEngine does it: every texture and buffer lies in one heap, and the root constants at b0 tell where; for Direct3D 11
// everything has its slot. The same places either way: SLOT(8) is what the program binds to slot 8, BLOCK(0) is the first block of constants (behind the root constants: b1 in Direct3D 12).
//     BOUND Texture2D<float> sunMap SLOT(8);     BOUND RWTexture3D<float4> out0 PLACE_TO(0);     cbuffer Frame : BLOCK(0) { ... };
// The samplers are the same for all: s0 anisotropic, wraps; s1 linear, clamps; s2 the nearest, white beyond the edge; s3 compares, white beyond the edge; s4 linear, wraps; s5 linear, wraps to the sides only;
// s6 compares, clamps.
#ifndef BINDLESS_HLSLI
#define BINDLESS_HLSLI
#ifdef UZ_BINDLESS
#define EXACT precise   // DXC puts sums in another order where it may; FXC did not
struct BoundIndices { uint4 a, b, c, d, e; };   // two in each number: 32 to read, then 6 to write to
ConstantBuffer<BoundIndices> boundIndices : register(b0);
uint bound(uint n) {
    const uint4 row = n < 8 ? boundIndices.a : n < 16 ? boundIndices.b : n < 24 ? boundIndices.c : n < 32 ? boundIndices.d : boundIndices.e;
    return row[(n % 8) / 2] >> (n % 2 * 16) & 0xffff;
}
#define BOUND static
#define SLOT(n) = ResourceDescriptorHeap[bound(n)]
#define PLACE_TO(n) = ResourceDescriptorHeap[bound(32 + n)]
#define BLOCK(n) register(BLOCK_##n)
#define BLOCK_0 b1
#define BLOCK_1 b2
#define BLOCK_2 b3
#define BLOCK_3 b4
#else
#define EXACT
#define BOUND
#define SLOT(n) : register(t##n)
#define PLACE_TO(n) : register(u##n)
#define BLOCK(n) register(b##n)
#endif
#endif
