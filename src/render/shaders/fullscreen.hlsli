// One full-target triangle for post-processing passes: no vertex buffers,
// three vertices, uv 0..1 with (0, 0) at the top left.

struct FullscreenOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

FullscreenOutput VSMain(uint id : SV_VertexID)
{
    // (-1,-1), (3,-1), (-1,3): covers the target.
    const float2 ndc = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);
    FullscreenOutput o;
    o.position = float4(ndc, 0.0, 1.0);
    o.uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return o;
}
