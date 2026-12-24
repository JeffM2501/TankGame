// HUD rectangles: unit quads placed in clip space by their instance matrix,
// in display colour, straight onto the window after tone mapping.

#include "frame.hlsli"

cbuffer OverlayUniforms : register(b0, space1)
{
    float4x4 u_transform;
};

struct VSOutput
{
    float4 position : SV_Position;
    nointerpolation float4 color : TEXCOORD0;
};

VSOutput VSMain(VSInput input)
{
    VSOutput o;
    o.position = mul(u_transform, instanceWorld(input));
    o.color = input.color;
    return o;
}

float4 PSMain(VSOutput input) : SV_Target
{
    return input.color;
}
