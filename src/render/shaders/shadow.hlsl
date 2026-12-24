// Shadow casters: depth only, into one cascade of the shadow atlas (the
// renderer sets the viewport per cascade).

#include "frame.hlsli"

cbuffer ShadowUniforms : register(b0, space1)
{
    float4x4 u_lightViewProj;
};

float4 VSMain(VSInput input) : SV_Position
{
    return mul(u_lightViewProj, instanceWorld(input));
}

void PSMain()
{
}
