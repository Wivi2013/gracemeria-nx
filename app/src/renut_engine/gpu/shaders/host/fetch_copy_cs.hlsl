struct FetchCopyPush
{
    uint source;
    uint sourceOffset;
    uint destOffset;
    uint words;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<FetchCopyPush> g_Push;
#else
ConstantBuffer<FetchCopyPush> g_Push : register(b0, space1);
#endif

RWByteAddressBuffer g_Buffers[4] : register(u0, space0);

uint LoadSource(uint address)
{
    [branch] if (g_Push.source == 0)
        return g_Buffers[0].Load(address);
    [branch] if (g_Push.source == 1)
        return g_Buffers[1].Load(address);
    return g_Buffers[2].Load(address);
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Push.words)
        return;
    g_Buffers[3].Store(g_Push.destOffset + id.x * 4, LoadSource(g_Push.sourceOffset + id.x * 4));
}
