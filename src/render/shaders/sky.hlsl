// The sky: one full-viewport triangle behind everything, the gradient of
// frame.hlsli plus the sun's disc. Drawn first in the HDR pass, without depth.

#include "frame.hlsli"

struct VSOutput
{
    float4 position : SV_Position;
    float2 ndc : TEXCOORD0;
};

VSOutput VSMain(uint id : SV_VertexID)
{
    const float2 ndc = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);
    VSOutput o;
    o.position = float4(ndc, 0.0, 1.0);
    o.ndc = ndc;
    return o;
}

float4 PSMain(VSOutput input) : SV_Target
{
    float4 far = mul(u_invViewProj, float4(input.ndc, 1.0, 1.0));
    float3 dir = normalize(far.xyz / far.w - u_cameraPos.xyz);
    float3 c = skyRadiance(dir);
    // The disc, about a degree across, with a soft edge.
    float disc = smoothstep(0.99980, 0.99990, dot(dir, -u_lightDir.xyz));
    c += u_sunColor.rgb * (u_sunColor.w * disc / max(max(u_sunColor.r, u_sunColor.g), 1e-3));
    return float4(c, 1.0);
}
