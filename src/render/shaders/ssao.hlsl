// Screen-space ambient occlusion at half resolution: for each pixel, a
// hemisphere of 12 samples around its normal (rebuilt from the depth
// buffer), each counted where the depth buffer shows something in front of
// it within the radius. The pattern turns per pixel; aoblur.hlsl smooths it.

#include "fullscreen.hlsli"
#include "post.hlsli"

static const int kSamples = 12;

float hash(float2 p)
{
    return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453);
}

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float2 uv = input.uv;
    const float depth = t_depth.SampleLevel(s_depth, uv, 0);
    if (depth >= 1.0)
        return 1.0; // the sky

    const float3 p = worldPosition(uv, depth);
    const float pDepth = viewDepth(p);
    // The normal from the nearer neighbour on each axis (no smearing across edges).
    const float2 dx = float2(u_texel.x, 0.0), dy = float2(0.0, u_texel.y);
    const float3 pr = worldPositionAt(uv + dx) - p, pl = p - worldPositionAt(uv - dx);
    const float3 pd = worldPositionAt(uv + dy) - p, pu = p - worldPositionAt(uv - dy);
    const float3 ex = abs(dot(pr, u_forward.xyz)) < abs(dot(pl, u_forward.xyz)) ? pr : pl;
    const float3 ey = abs(dot(pd, u_forward.xyz)) < abs(dot(pu, u_forward.xyz)) ? pd : pu;
    float3 n = normalize(cross(ex, ey));
    if (dot(n, u_camera.xyz - p) < 0.0)
        n = -n;
    const float3 helper = abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 t = normalize(cross(helper, n));
    const float3 b = cross(n, t);

    const float radius = u_params.x;
    const float spin = hash(floor(input.position.xy)) * 6.2831853;
    float occlusion = 0.0;
    [unroll] for (int i = 0; i < kSamples; ++i)
    {
        // A spiral over the hemisphere, denser near the point.
        const float cosTheta = 1.0 - (i + 0.5) / kSamples;
        const float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
        const float phi = i * 2.3999632 + spin;
        const float k = (i + 1.0) / kSamples;
        const float scale = lerp(0.15, 1.0, k * k);
        const float3 dir = t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + n * cosTheta;
        const float3 s = p + dir * (radius * scale);
        const float4 clip = mul(u_viewProj, float4(s, 1.0));
        if (clip.w <= 0.0)
            continue;
        const float2 suv = ndcToUv(clip.xy / clip.w);
        const float sceneDepth = viewDepth(worldPositionAt(suv));
        const float inRange = smoothstep(0.0, 1.0, radius / max(abs(pDepth - sceneDepth), 1e-4));
        occlusion += (sceneDepth <= viewDepth(s) - u_params.y ? 1.0 : 0.0) * inRange;
    }
    return saturate(1.0 - occlusion / kSamples * u_params.z);
}
