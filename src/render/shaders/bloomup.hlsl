// Bloom, coming back up: each pass spreads the smaller image with a 3x3 tent
// and adds it onto the next larger one (additive blend).

#include "fullscreen.hlsli"

cbuffer BloomUniforms : register(b0, space3)
{
    float4 u_params; // xy: one source texel (uv); z: tent radius in texels
};

Texture2D<float4> t_source : register(t0, space2);
SamplerState s_source : register(s0, space2);

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float2 t = u_params.xy * u_params.z;
    const float2 uv = input.uv;
    float3 c = t_source.SampleLevel(s_source, uv, 0).rgb * 4.0;
    c += (t_source.SampleLevel(s_source, uv + float2(-t.x, 0), 0).rgb + t_source.SampleLevel(s_source, uv + float2(t.x, 0), 0).rgb +
          t_source.SampleLevel(s_source, uv + float2(0, -t.y), 0).rgb + t_source.SampleLevel(s_source, uv + float2(0, t.y), 0).rgb) * 2.0;
    c += t_source.SampleLevel(s_source, uv + float2(-t.x, -t.y), 0).rgb + t_source.SampleLevel(s_source, uv + float2(t.x, -t.y), 0).rgb +
         t_source.SampleLevel(s_source, uv + float2(-t.x, t.y), 0).rgb + t_source.SampleLevel(s_source, uv + float2(t.x, t.y), 0).rgb;
    return float4(c / 16.0, 1.0);
}
