// World shader: lit meshes, an auto-repeating world-space grid material for
// architecture (boxes, walls, ground), and unlit colour for effects/overlay.
// Every draw is instanced: the model matrix, colour and shading come from a
// per-instance vertex stream, so many copies of a mesh are one draw call.
//
// Lighting is in linear light into an HDR target (tonemap.hlsl turns it into
// display colour). Instance colours are display (sRGB) colours and are made
// linear here; the material's factors are linear already. HUD rectangles
// (params.z = 1) are drawn straight onto the window in display colour.
//
// SDL_GPU binding rules: vertex uniforms are b<n> in space1; fragment
// textures t<n> and samplers s<n> in space2, uniforms b<n> in space3; vertex
// inputs use TEXCOORD<location> semantics.
// Only float4 / float4x4 members, so the DX and std140 layouts match.

cbuffer VSUniforms : register(b0, space1)
{
    float4x4 u_viewProj;
};

cbuffer FSUniforms : register(b0, space3)
{
    float4 u_lightDir;  // xyz: direction light travels (normalised)
    float4 u_cameraPos; // xyz
    float4 u_fogColor;  // linear rgb, w: fog start distance
};

// glTF's metallic-roughness material (Renderer's MaterialUniforms).
cbuffer FSMaterial : register(b1, space3)
{
    float4 u_baseColor;
    float4 u_emissive; // rgb, w: normal scale
    float4 u_material; // x: metallic, y: roughness, z: occlusion strength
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

struct VSInput
{
    float3 position : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 tangent : TEXCOORD3; // w: bitangent handedness
    // Per instance: the model matrix's columns, colour and shading.
    float4 model0 : TEXCOORD4;
    float4 model1 : TEXCOORD5;
    float4 model2 : TEXCOORD6;
    float4 model3 : TEXCOORD7;
    float4 color : TEXCOORD8;  // display rgb + alpha
    float4 params : TEXCOORD9; // x: shading (0 lit, 1 grid, 2 unlit), y: grid cell size (m), z: 1 for HUD
};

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
    const float4 world = input.model0 * input.position.x + input.model1 * input.position.y +
                         input.model2 * input.position.z + input.model3;
    o.position = mul(u_viewProj, world);
    o.worldPos = world.xyz;
    // Fine for rotations and the axis-aligned scaling used by boxes.
    o.normal = input.model0.xyz * input.normal.x + input.model1.xyz * input.normal.y + input.model2.xyz * input.normal.z;
    o.tangent = float4(input.model0.xyz * input.tangent.x + input.model1.xyz * input.tangent.y +
                           input.model2.xyz * input.tangent.z,
                       input.tangent.w);
    o.uv = input.uv;
    o.color = input.color;
    o.params = input.params;
    return o;
}

float3 srgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow(max((c + 0.055) / 1.055, 0.0), 2.4));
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
    if (input.params.z > 0.5)
        return input.color; // HUD rectangle: display colour, on the window

    float shading = input.params.x;
    float4 base = float4(srgbToLinear(input.color.rgb), input.color.a);
    if (shading > 1.5)
        return base; // unlit

    base *= u_baseColor * t_baseColor.Sample(s_baseColor, input.uv);

    float3 n = normalize(input.normal);
    if (shading > 0.5)
        base.rgb = gridMaterial(base.rgb, input.worldPos, n, max(input.params.y, 0.01));

    // Normal map (tangent space; flat where there is none).
    float3 tn = t_normal.Sample(s_normal, input.uv).xyz * 2.0 - 1.0;
    tn.xy *= u_emissive.w;
    float3 t = input.tangent.xyz - n * dot(n, input.tangent.xyz);
    if (dot(t, t) > 1e-8)
    {
        t = normalize(t);
        float3 b = cross(n, t) * (input.tangent.w < 0.0 ? -1.0 : 1.0);
        n = normalize(t * tn.x + b * tn.y + n * tn.z);
    }

    // Read here so every material input is wired; the PBR lighting that uses
    // metallic and roughness comes with the lighting milestone.
    float2 mr = t_metallicRoughness.Sample(s_metallicRoughness, input.uv).bg * u_material.xy;
    float occlusion = lerp(1.0, t_occlusion.Sample(s_occlusion, input.uv).r, u_material.z);
    float3 emissive = u_emissive.rgb * t_emissive.Sample(s_emissive, input.uv).rgb;

    float ndl = saturate(dot(n, -u_lightDir.xyz));
    float sky = 0.5 + 0.5 * n.y; // hemispheric ambient
    float3 lit = base.rgb * ((0.25 + 0.2 * sky) * occlusion + 0.7 * ndl) * (1.0 - 0.5 * mr.x * (1.0 - mr.y)) +
                 emissive;

    float dist = length(input.worldPos - u_cameraPos.xyz);
    float fog = saturate((dist - u_fogColor.w) / 250.0);
    return float4(lerp(lit, u_fogColor.rgb, fog * 0.8), base.a);
}
