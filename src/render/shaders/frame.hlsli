// What every world-pass fragment shader sees: the camera, the sun and its
// shadow cascades, the sky, and the sky's ambient light. Matches
// FrameUniforms in Renderer.cpp (only float4 / float4x4 members, so the DX
// and std140 layouts agree).

cbuffer FrameUniforms : register(b0, space3)
{
    float4x4 u_invViewProj;   // clip -> world, for the sky
    float4x4 u_cascades[4];   // world -> each shadow cascade's clip space
    float4 u_lightDir;        // xyz: direction sunlight travels; w: cascades in use (0: no shadows)
    float4 u_cameraPos;       // xyz; w: fog start distance
    float4 u_cameraForward;   // xyz; w: shadow distance
    float4 u_sunColor;        // rgb: the sun's irradiance; w: the disc's brightness as drawn
    float4 u_zenith;          // rgb; w: the environment cube's last mip level
    float4 u_horizon;         // rgb; w: one shadow-map texel across the atlas (u)
    float4 u_ground;          // rgb; w: one shadow-map texel (v)
    float4 u_splits;          // each cascade's far view distance
    float4 u_cascadeTexel;    // each cascade's texel size in metres
    float4 u_sh[9];           // the sky's irradiance, SH9 (render/Sky.cpp)
};

// Keep in step with skyRadiance in render/Sky.cpp.
float3 skyRadiance(float3 dir)
{
    float3 c = dir.y >= 0.0 ? lerp(u_horizon.rgb, u_zenith.rgb, pow(max(dir.y, 1e-6), 0.6))
                            : lerp(u_horizon.rgb, u_ground.rgb, sqrt(min(-dir.y * 3.0, 1.0)));
    float toward = max(dot(dir, -u_lightDir.xyz), 0.0);
    return c + u_sunColor.rgb * (0.02 * pow(max(toward, 1e-6), 8.0) + 0.06 * pow(max(toward, 1e-6), 64.0));
}

// Keep in step with shBasis / evalIrradiance in render/Sky.cpp.
float3 skyIrradiance(float3 n)
{
    float3 e = u_sh[0].rgb * 0.282095 + u_sh[1].rgb * (0.488603 * n.y) + u_sh[2].rgb * (0.488603 * n.z) +
               u_sh[3].rgb * (0.488603 * n.x) + u_sh[4].rgb * (1.092548 * n.x * n.y) +
               u_sh[5].rgb * (1.092548 * n.y * n.z) + u_sh[6].rgb * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
               u_sh[7].rgb * (1.092548 * n.x * n.z) + u_sh[8].rgb * (0.546274 * (n.x * n.x - n.y * n.y));
    return max(e, 0.0);
}

// The vertex stream every world pipeline uses: slot 0 per vertex, slot 1 per
// instance. Every shader declares all of it so the locations agree.
struct VSInput
{
    float3 position : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 tangent : TEXCOORD3; // w: bitangent handedness
    float4 model0 : TEXCOORD4;  // per instance: the model matrix's columns,
    float4 model1 : TEXCOORD5;
    float4 model2 : TEXCOORD6;
    float4 model3 : TEXCOORD7;
    float4 color : TEXCOORD8;   // display rgb + alpha
    float4 params : TEXCOORD9;  // x: shading (0 lit, 1 grid, 2 unlit, 3 tiled, 4 forcefield, 5 beam), y: grid cell or tile size (m), z: team mask
    float4 extra : TEXCOORD10;  // xy: added to uv (sliding treads)
};

float4 instanceWorld(VSInput input)
{
    return input.model0 * input.position.x + input.model1 * input.position.y + input.model2 * input.position.z +
           input.model3;
}
