struct PresentLutPush
{
    uint textureIndex;
    uint width;
    uint height;
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
    uint pad4;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<PresentLutPush> g_Push;
#else
ConstantBuffer<PresentLutPush> g_Push : register(b0, space3);
#endif

Texture2D<float4> g_Textures[] : register(t0, space0);
RWByteAddressBuffer g_Table : register(u0, space1);
[[vk::image_format("rgba8")]] RWTexture2D<float4> g_Out : register(u0, space2);

groupshared uint s_table[256];

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    const uint li = gid.y * 16u + gid.x;
    s_table[li] = g_Table.Load(li * 4u);
    GroupMemoryBarrierWithGroupSync();
    const uint2 base = group.xy * 64u + gid.xy;
    for (uint y = 0; y < 4u; ++y)
    {
        for (uint x = 0; x < 4u; ++x)
        {
            const uint2 p = base + uint2(x, y) * 16u;
            if (p.x >= g_Push.width || p.y >= g_Push.height)
                continue;
            const float4 color = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(p), 0));
            const uint3 n = uint3(round(saturate(color.rgb) * 255.0));
            const uint r = s_table[n.r] & 0xFFu;
            const uint g = (s_table[n.g] >> 8) & 0xFFu;
            const uint b = (s_table[n.b] >> 16) & 0xFFu;
            g_Out[p] = float4(float(r), float(g), float(b), 255.0) / 255.0;
        }
    }
}
