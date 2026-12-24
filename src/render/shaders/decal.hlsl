// Hit decals: a scorch over whatever surfaces lie within each decal's radius.
// Each is a cube around the impact (one instance; the model matrix places and
// sizes it, the colour's alpha is its opacity), drawn over the lit scene
// without depth testing; the pixel's position comes back from the depth
// buffer, and the scorch fades from the centre out, broken up by noise.

#include "frame.hlsli"

cbuffer VSUniforms : register(b0, space1)
{
    float4x4 u_viewProj;
};

cbuffer DecalUniforms : register(b1, space3)
{
    float4 u_target; // xy: one pixel of the target (uv)
    float4 u_rect;   // the scene's rectangle in the target, in uv: xy min, zw size
};

Texture2D<float> t_depth : register(t0, space2);
SamplerState s_depth : register(s0, space2);

struct VSOutput
{
    float4 position : SV_Position;
    nointerpolation float4 sphere : TEXCOORD0; // xyz: centre; w: radius
    nointerpolation float opacity : TEXCOORD1;
};

VSOutput VSMain(VSInput input)
{
    VSOutput o;
    o.position = mul(u_viewProj, instanceWorld(input));
    o.sphere = float4(input.model3.xyz, length(input.model0.xyz) * 0.5);
    o.opacity = input.color.a;
    return o;
}

float hash3(float3 p)
{
    return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453);
}

float noise3(float3 p)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(hash3(i), hash3(i + float3(1, 0, 0)), u.x),
                     lerp(hash3(i + float3(0, 1, 0)), hash3(i + float3(1, 1, 0)), u.x), u.y),
                lerp(lerp(hash3(i + float3(0, 0, 1)), hash3(i + float3(1, 0, 1)), u.x),
                     lerp(hash3(i + float3(0, 1, 1)), hash3(i + float3(1, 1, 1)), u.x), u.y),
                u.z);
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float2 uv = input.position.xy * u_target.xy;
    const float depth = t_depth.SampleLevel(s_depth, uv, 0);
    if (depth >= 1.0)
        discard;
    const float2 s = (uv - u_rect.xy) / u_rect.zw;
    const float4 world = mul(u_invViewProj, float4(s.x * 2.0 - 1.0, 1.0 - s.y * 2.0, depth, 1.0));
    const float3 p = world.xyz / world.w;
    const float d = length(p - input.sphere.xyz) / input.sphere.w;
    if (d >= 1.0)
        discard;
    const float grain = noise3(p * 2.5) * 0.6 + noise3(p * 7.0) * 0.4;
    const float alpha = pow(1.0 - d, 1.2) * smoothstep(0.15, 0.6, grain + (1.0 - d) * 0.4) * input.opacity;
    return float4(0.025, 0.021, 0.018, saturate(alpha * 0.9));
}
