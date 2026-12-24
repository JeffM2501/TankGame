// Smooths the SSAO (ssao.hlsl) over 4x4 texels at its own half resolution,
// weighting each by how near its depth is to the centre's, so occlusion
// doesn't bleed across silhouettes.

#include "fullscreen.hlsli"
#include "post.hlsli"

Texture2D<float> t_ao : register(t1, space2);
SamplerState s_ao : register(s1, space2);

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float centerZ = viewDepth(worldPositionAt(input.uv));
    float sum = 0.0, weights = 0.0;
    [unroll] for (int y = -2; y < 2; ++y)
        [unroll] for (int x = -2; x < 2; ++x)
        {
            const float2 uv = input.uv + (float2(x, y) + 0.5) * u_texel.zw;
            const float z = viewDepth(worldPositionAt(uv));
            const float w = 1.0 / (1.0 + abs(z - centerZ) * 4.0 / max(centerZ * 0.05, 0.1));
            sum += t_ao.SampleLevel(s_ao, uv, 0) * w;
            weights += w;
        }
    return sum / max(weights, 1e-4);
}
