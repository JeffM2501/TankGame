// Tone mapping: the HDR scene (linear light), with its bloom mixed in, onto
// the window (or FXAA's input) in display (sRGB) colour, as one full-window
// triangle. Khronos PBR Neutral: colours below the highlights come through
// all but unchanged, so a material's base colour is what's seen; brighter
// ones roll off towards white instead of clipping.
//
// SDL_GPU binding rules: fragment textures t<n> and samplers s<n> in space2,
// uniforms b<n> in space3.

cbuffer TonemapUniforms : register(b0, space3)
{
    float4 u_params; // x: exposure, y: bloom strength
};

Texture2D<float4> t_scene : register(t0, space2);
SamplerState s_scene : register(s0, space2);
Texture2D<float4> t_bloom : register(t1, space2); // bloomup.hlsl's result (black with bloom off)
SamplerState s_bloom : register(s1, space2);

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOutput VSMain(uint id : SV_VertexID)
{
    // (-1,-1), (3,-1), (-1,3): covers the window.
    const float2 ndc = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);
    VSOutput o;
    o.position = float4(ndc, 0.0, 1.0);
    o.uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return o;
}

float3 pbrNeutral(float3 color)
{
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return color;
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return lerp(color, newPeak.xxx, g);
}

float3 linearToSrgb(float3 c)
{
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055);
}

float4 PSMain(VSOutput input) : SV_Target
{
    float3 hdr = t_scene.Sample(s_scene, input.uv).rgb;
    hdr = lerp(hdr, t_bloom.Sample(s_bloom, input.uv).rgb, u_params.y) * u_params.x;
    return float4(linearToSrgb(saturate(pbrNeutral(max(hdr, 0.0)))), 1.0);
}
