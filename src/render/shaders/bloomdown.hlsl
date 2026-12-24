// Bloom, going down: each pass halves the image with a 13-tap filter (Jimenez,
// "Next generation post processing in Call of Duty: Advanced Warfare"). The
// first pass, from the HDR scene, averages its groups by brightness (Karis)
// so single bright pixels don't flicker, and clamps them.

#include "fullscreen.hlsli"

cbuffer BloomUniforms : register(b0, space3)
{
    float4 u_params; // xy: one source texel (uv); z: 1 on the first pass
};

Texture2D<float4> t_source : register(t0, space2);
SamplerState s_source : register(s0, space2);

float3 tap(float2 uv)
{
    return t_source.SampleLevel(s_source, uv, 0).rgb;
}

float karis(float3 c)
{
    return 1.0 / (1.0 + dot(c, float3(0.2126, 0.7152, 0.0722)));
}

float3 group(float3 a, float3 b, float3 c, float3 d, bool first)
{
    if (!first)
        return (a + b + c + d) * 0.25;
    const float wa = karis(a), wb = karis(b), wc = karis(c), wd = karis(d);
    return (a * wa + b * wb + c * wc + d * wd) / (wa + wb + wc + wd);
}

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float2 t = u_params.xy;
    const float2 uv = input.uv;
    const float3 a = tap(uv + t * float2(-2, -2)), b = tap(uv + t * float2(0, -2)), c = tap(uv + t * float2(2, -2));
    const float3 d = tap(uv + t * float2(-2, 0)), e = tap(uv), f = tap(uv + t * float2(2, 0));
    const float3 g = tap(uv + t * float2(-2, 2)), h = tap(uv + t * float2(0, 2)), i = tap(uv + t * float2(2, 2));
    const float3 j = tap(uv + t * float2(-1, -1)), k = tap(uv + t * float2(1, -1));
    const float3 l = tap(uv + t * float2(-1, 1)), m = tap(uv + t * float2(1, 1));
    const bool first = u_params.z > 0.5;
    float3 color = group(j, k, l, m, first) * 0.5;
    color += group(a, b, d, e, first) * 0.125;
    color += group(b, c, e, f, first) * 0.125;
    color += group(d, e, g, h, first) * 0.125;
    color += group(e, f, h, i, first) * 0.125;
    if (first)
        color = min(color, 64.0);
    return float4(max(color, 0.0), 1.0);
}
