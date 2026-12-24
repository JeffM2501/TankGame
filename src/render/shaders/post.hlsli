// What the depth-reading passes (SSAO, its blur) share: the camera, where the
// scene sits in the target, and turning a depth sample back into a world
// position. Matches PostUniforms in Renderer.cpp.

cbuffer PostUniforms : register(b0, space3)
{
    float4x4 u_viewProj;    // world -> clip
    float4x4 u_invViewProj; // clip -> world
    float4 u_camera;        // xyz: the camera's position
    float4 u_forward;       // xyz: the way it looks
    float4 u_rect;          // the scene's rectangle in the target, in uv: xy min, zw size
    float4 u_params;        // x: SSAO radius (m), y: bias (m), z: strength
    float4 u_texel;         // xy: one depth texel (uv); zw: one texel of this pass's output (uv)
};

Texture2D<float> t_depth : register(t0, space2);
SamplerState s_depth : register(s0, space2);

// Target uv -> the scene's normalized device coordinates (y up), and back.
float2 sceneNdc(float2 uv)
{
    const float2 s = (uv - u_rect.xy) / u_rect.zw;
    return float2(s.x * 2.0 - 1.0, 1.0 - s.y * 2.0);
}

float2 ndcToUv(float2 ndc)
{
    return u_rect.xy + float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * u_rect.zw;
}

float3 worldPosition(float2 uv, float depth)
{
    const float4 p = mul(u_invViewProj, float4(sceneNdc(uv), depth, 1.0));
    return p.xyz / p.w;
}

float3 worldPositionAt(float2 uv)
{
    return worldPosition(uv, t_depth.SampleLevel(s_depth, uv, 0));
}

// Distance in front of the camera.
float viewDepth(float3 p)
{
    return dot(p - u_camera.xyz, u_forward.xyz);
}
