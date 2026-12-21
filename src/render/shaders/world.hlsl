// World shader: lit meshes, an auto-repeating world-space grid material for
// architecture (boxes, walls, ground), and unlit colour for effects/overlay.
//
// SDL_GPU binding rules: vertex uniforms are b0 in space1, fragment uniforms
// b0 in space3; vertex inputs use TEXCOORD<location> semantics.
// Only float4 / float4x4 members, so the DX and std140 layouts match.

cbuffer VSUniforms : register(b0, space1)
{
    float4x4 u_mvp;
    float4x4 u_model;
};

cbuffer FSUniforms : register(b0, space3)
{
    float4 u_color;     // rgb + alpha
    float4 u_params;    // x: material (0 lit, 1 grid, 2 unlit), y: grid cell size (m)
    float4 u_lightDir;  // xyz: direction light travels (normalised)
    float4 u_cameraPos; // xyz
    float4 u_fogColor;  // rgb, w: fog start distance
};

struct VSInput
{
    float3 position : TEXCOORD0;
    float3 normal : TEXCOORD1;
};

struct VSOutput
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
};

VSOutput VSMain(VSInput input)
{
    VSOutput o;
    o.position = mul(u_mvp, float4(input.position, 1.0));
    o.worldPos = mul(u_model, float4(input.position, 1.0)).xyz;
    // Fine for rotations and the axis-aligned scaling used by boxes.
    o.normal = mul((float3x3)u_model, input.normal);
    return o;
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
    float material = u_params.x;
    float3 base = u_color.rgb;
    if (material > 1.5)
        return u_color; // unlit

    float3 n = normalize(input.normal);
    if (material > 0.5)
        base = gridMaterial(base, input.worldPos, n, max(u_params.y, 0.01));

    float ndl = saturate(dot(n, -u_lightDir.xyz));
    float sky = 0.5 + 0.5 * n.y; // hemispheric ambient
    float3 lit = base * (0.25 + 0.2 * sky + 0.7 * ndl);

    float dist = length(input.worldPos - u_cameraPos.xyz);
    float fog = saturate((dist - u_fogColor.w) / 250.0);
    return float4(lerp(lit, u_fogColor.rgb, fog * 0.8), u_color.a);
}
