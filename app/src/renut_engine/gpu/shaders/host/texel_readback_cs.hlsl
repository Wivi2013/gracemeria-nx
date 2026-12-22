struct TexelReadbackPush
{
    uint textureIndex;
    uint destOffset;
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
    uint pad4;
    uint pad5;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<TexelReadbackPush> g_Push;
#else
ConstantBuffer<TexelReadbackPush> g_Push : register(b0, space2);
#endif

Texture2D<float4> g_Textures[] : register(t0, space0);
RWByteAddressBuffer g_Words : register(u0, space1);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const float4 texel = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(0, 0, 0));
    g_Words.Store(g_Push.destOffset, asuint(texel.r));
}
