// Darkens the lit scene by the blurred SSAO: drawn over the HDR target with
// multiplying blend (the target times this colour).

#include "fullscreen.hlsli"

cbuffer AoApplyUniforms : register(b0, space3)
{
    float4 u_rect; // the scene's rectangle in the target, in uv: xy min, zw size
};

Texture2D<float> t_ao : register(t0, space2);
SamplerState s_ao : register(s0, space2);

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float2 s = (input.uv - u_rect.xy) / u_rect.zw;
    if (any(s < 0.0) || any(s > 1.0))
        return 1.0;
    return float4(t_ao.SampleLevel(s_ao, input.uv, 0).xxx, 1.0);
}
