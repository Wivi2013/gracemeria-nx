struct RcpTablePush
{
    uint count;
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
    uint pad4;
    uint pad5;
    uint pad6;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<RcpTablePush> g_Push;
#else
ConstantBuffer<RcpTablePush> g_Push : register(b0, space2);
#endif

RWByteAddressBuffer g_Words : register(u0, space1);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Push.count)
        return;
    const float n = float(id.x + 1u);
    g_Words.Store(id.x * 4u, asuint(1.0f / n));
}
