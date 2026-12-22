#include "utility.hlsli"

float4 main(float4 position : SV_Position) : SV_Target0
{
    Texture2D<float4> source = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)];
    uint width, height;
    source.GetDimensions(width, height);
    const int2 samples = int2(g_Push.param0, g_Push.param1);
    const int2 origin = (int2(position.xy) + int2(g_Push.translate)) * samples;
    const int2 last = int2(width, height) - 1;
    float4 sum = 0.0;
    for (int y = 0; y < samples.y; ++y)
    {
        for (int x = 0; x < samples.x; ++x)
            sum += source.Load(int3(min(origin + int2(x, y), last), 0));
    }
    return sum / float(samples.x * samples.y) * g_Push.scale.x;
}
