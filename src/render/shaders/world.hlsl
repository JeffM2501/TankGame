// World shader: metallic-roughness (GGX) shading lit by the sun, with its
// cascaded shadows, by up to 16 short-lived point lights (unshadowed), and by the sky (diffuse from its SH9 irradiance,
// reflections from its prefiltered cube); an auto-repeating world-space grid
// material for architecture (boxes, walls, ground); unlit colour for effects.
// Every draw is instanced: the model matrix, colour and shading come from a
// per-instance vertex stream, so many copies of a mesh are one draw call.
//
// Lighting is in linear light into an HDR target (tonemap.hlsl turns it into
// display colour). Instance colours are display (sRGB) colours and are made
// linear here; the material's factors are linear already.
//
// SDL_GPU binding rules: vertex uniforms are b<n> in space1; fragment
// textures t<n> and samplers s<n> in space2, uniforms b<n> in space3; vertex
// inputs use TEXCOORD<location> semantics.

#include "frame.hlsli"

cbuffer VSUniforms : register(b0, space1)
{
    float4x4 u_viewProj;
};

// glTF's metallic-roughness material (Renderer's MaterialUniforms).
cbuffer FSMaterial : register(b1, space3)
{
    float4 u_baseColor;
    float4 u_emissive; // rgb, w: normal scale
    float4 u_material; // x: metallic, y: roughness, z: occlusion strength, w: team paint (<0: where not metal)
};

Texture2D<float4> t_baseColor : register(t0, space2);
SamplerState s_baseColor : register(s0, space2);
Texture2D<float4> t_metallicRoughness : register(t1, space2);
SamplerState s_metallicRoughness : register(s1, space2);
Texture2D<float4> t_normal : register(t2, space2);
SamplerState s_normal : register(s2, space2);
Texture2D<float4> t_occlusion : register(t3, space2);
SamplerState s_occlusion : register(s3, space2);
Texture2D<float4> t_emissive : register(t4, space2);
SamplerState s_emissive : register(s4, space2);
Texture2D<float> t_shadow : register(t5, space2); // the cascades side by side
SamplerComparisonState s_shadow : register(s5, space2);
TextureCube<float4> t_environment : register(t6, space2); // the sky, prefiltered by roughness
SamplerState s_environment : register(s6, space2);

// This frame's point lights (Renderer's LightUniforms, render/Effects).
cbuffer FSLights : register(b2, space3)
{
    float4 u_lightCount;   // x: lights in use
    float4 u_lightPos[16]; // xyz; w: radius
    float4 u_lightColor[16];
};

static const float PI = 3.14159265;

// One light's reflected radiance per unit of its irradiance: GGX distribution,
// height-correlated Smith visibility, Schlick Fresnel; times n.l.
float3 shade(float3 n, float3 v, float3 l, float3 diffuseColor, float3 f0, float roughness)
{
    const float nl = saturate(dot(n, l));
    if (nl <= 0.0)
        return 0.0;
    const float3 h = normalize(v + l);
    const float nv = max(dot(n, v), 1e-4);
    const float nh = saturate(dot(n, h));
    const float vh = saturate(dot(v, h));
    const float a = roughness * roughness;
    const float a2 = a * a;
    const float d = a2 / (PI * pow(nh * nh * (a2 - 1.0) + 1.0, 2.0));
    const float vis = 0.5 / max(nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2), 1e-5);
    const float3 f = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
    return ((1.0 - f) * diffuseColor / PI + d * vis * f) * nl;
}

struct VSOutput
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float4 tangent : TEXCOORD2;
    float2 uv : TEXCOORD3;
    nointerpolation float4 color : TEXCOORD4;
    nointerpolation float4 params : TEXCOORD5;
};

VSOutput VSMain(VSInput input)
{
    VSOutput o;
    const float4 world = instanceWorld(input);
    o.position = mul(u_viewProj, world);
    o.worldPos = world.xyz;
    // Fine for rotations and the axis-aligned scaling used by boxes.
    o.normal = input.model0.xyz * input.normal.x + input.model1.xyz * input.normal.y + input.model2.xyz * input.normal.z;
    o.tangent = float4(input.model0.xyz * input.tangent.x + input.model1.xyz * input.tangent.y +
                           input.model2.xyz * input.tangent.z,
                       input.tangent.w);
    o.uv = input.uv + input.extra.xy;
    o.color = input.color;
    o.params = input.params;
    return o;
}

float3 srgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow(max((c + 0.055) / 1.055, 0.0), 2.4));
}

// How much sunlight reaches this point: 0 in shadow, 1 in the open. 3x3
// filtered taps (each a bilinear comparison), fading out at the shadow
// distance.
float sunVisibility(float3 worldPos, float3 n)
{
    const int count = (int)u_lightDir.w;
    if (count == 0)
        return 1.0;
    const float depth = dot(worldPos - u_cameraPos.xyz, u_cameraForward.xyz);
    if (depth >= u_cameraForward.w)
        return 1.0;
    int c = 0;
    [unroll] for (int i = 0; i < 3; ++i)
        if (i < count - 1 && depth > u_splits[i])
            c = i + 1;
    // Push the lookup off the surface by a texel or two: no shadow acne.
    const float3 p = worldPos + n * (u_cascadeTexel[c] * 1.5);
    const float4 lp = mul(u_cascades[c], float4(p, 1.0));
    float2 uv = float2(lp.x * 0.5 + 0.5, 0.5 - lp.y * 0.5);
    if (any(uv < 0.0) || any(uv > 1.0) || lp.z > 1.0)
        return 1.0;
    const float cascadeTexel = u_horizon.w * count; // one texel, in this cascade's 0..1
    uv.x = clamp(uv.x, cascadeTexel * 1.5, 1.0 - cascadeTexel * 1.5);
    uv.x = (c + uv.x) / count;
    float sum = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            sum += t_shadow.SampleCmpLevelZero(s_shadow, uv + float2(x * u_horizon.w, y * u_ground.w), lp.z);
    const float fade = saturate((u_cameraForward.w - depth) / (u_cameraForward.w * 0.15));
    return lerp(1.0, sum / 9.0, fade);
}

// Karis' fit of the split-sum environment BRDF.
float3 environmentBrdf(float3 f0, float roughness, float nv)
{
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    const float4 r = roughness * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    const float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

float3 gridMaterial(float3 base, float3 worldPos, float3 n, float cellSize)
{
    // Triplanar projection: pick the plane facing the normal.
    float3 an = abs(n);
    float2 uv = an.y > 0.5 ? worldPos.xz : (an.x > 0.5 ? worldPos.zy : worldPos.xy);
    uv /= cellSize;

    float2 width = max(fwidth(uv), 1e-4);
    float2 dist = abs(frac(uv) - 0.5);             // 0.5 on grid lines
    float2 lines = smoothstep(0.5 - width * 1.5, 0.5 - width * 0.25, dist);
    float lineMask = max(lines.x, lines.y);

    float checker = abs(fmod(floor(uv.x) + floor(uv.y), 2.0));
    float3 c = base * lerp(0.9, 1.0, checker);
    return lerp(c, c * 0.55, lineMask);
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float shading = input.params.x;
    const float teamMask = input.params.z;
    float4 base = float4(srgbToLinear(input.color.rgb), input.color.a);
    if (shading > 1.5)
        return base; // unlit

    if (teamMask > 0.0)
    {
        // The colour is a team's: it repaints the material's armour at its own
        // brightness and leaves the rest (metal, optics, decals) alone.
        float4 surface = u_baseColor * t_baseColor.Sample(s_baseColor, input.uv);
        const float metal = t_metallicRoughness.Sample(s_metallicRoughness, input.uv).b * u_material.x;
        const float paint = (u_material.w < 0.0 ? 1.0 - smoothstep(0.15, 0.5, metal) : u_material.w) * saturate(teamMask);
        const float3 luma = float3(0.2126, 0.7152, 0.0722);
        const float3 team = base.rgb * (dot(surface.rgb, luma) / max(dot(base.rgb, luma), 1e-4));
        base = float4(lerp(surface.rgb, team, paint), surface.a * base.a);
    }
    else
        base *= u_baseColor * t_baseColor.Sample(s_baseColor, input.uv);

    float3 n = normalize(input.normal);
    if (shading > 0.5)
        base.rgb = gridMaterial(base.rgb, input.worldPos, n, max(input.params.y, 0.01));
    const float3 geometric = n;

    // Normal map (tangent space; flat where there is none).
    float3 tn = t_normal.Sample(s_normal, input.uv).xyz * 2.0 - 1.0;
    tn.xy *= u_emissive.w;
    float3 t = input.tangent.xyz - n * dot(n, input.tangent.xyz);
    if (dot(t, t) > 1e-8)
    {
        t = normalize(t);
        const float3 b = cross(n, t) * (input.tangent.w < 0.0 ? -1.0 : 1.0);
        n = normalize(t * tn.x + b * tn.y + n * tn.z);
    }

    const float2 mr = t_metallicRoughness.Sample(s_metallicRoughness, input.uv).bg * u_material.xy;
    const float metallic = saturate(mr.x);
    const float roughness = clamp(mr.y, 0.045, 1.0);
    const float occlusion = lerp(1.0, t_occlusion.Sample(s_occlusion, input.uv).r, u_material.z);
    const float3 emissive = u_emissive.rgb * t_emissive.Sample(s_emissive, input.uv).rgb;

    const float3 toEye = u_cameraPos.xyz - input.worldPos;
    const float3 v = normalize(toEye);
    const float3 l = -u_lightDir.xyz;
    const float nv = max(dot(n, v), 1e-4);
    const float3 f0 = lerp(0.04, base.rgb, metallic);
    const float3 diffuseColor = base.rgb * (1.0 - metallic);

    // The sun, shadowed.
    const float sun = dot(n, l) > 0.0 ? sunVisibility(input.worldPos, geometric) : 0.0;
    float3 color = shade(n, v, l, diffuseColor, f0, roughness) * u_sunColor.rgb * sun;

    // Point lights: inverse-square, windowed to nothing at their radius.
    const int lights = (int)u_lightCount.x;
    for (int i = 0; i < lights; ++i)
    {
        const float3 toLight = u_lightPos[i].xyz - input.worldPos;
        const float dist2 = dot(toLight, toLight);
        const float radius = u_lightPos[i].w;
        if (dist2 >= radius * radius)
            continue;
        const float window = saturate(1.0 - pow(dist2 / (radius * radius), 2.0));
        const float falloff = window * window / (dist2 + 1.0);
        color += shade(n, v, toLight * rsqrt(max(dist2, 1e-6)), diffuseColor, f0, roughness) * u_lightColor[i].rgb *
                 falloff;
    }

    // The sky: diffuse from its irradiance, reflections from its cube.
    const float3 r = reflect(-v, n);
    const float3 reflected = t_environment.SampleLevel(s_environment, r, roughness * u_zenith.w).rgb;
    color += (diffuseColor * skyIrradiance(n) / PI + reflected * environmentBrdf(f0, roughness, nv)) * occlusion;
    color += emissive;

    // Fog fades to the sky behind the point.
    const float dist = length(toEye);
    const float fog = saturate((dist - u_cameraPos.w) / 250.0);
    return float4(lerp(color, skyRadiance(-v), fog * 0.8), base.a);
}
