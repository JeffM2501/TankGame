// FXAA (after Lottes' FXAA 3.11, its PC quality path cut down): finds edges
// by luma contrast, walks along each to its ends, and blends across it by how
// far the pixel is from the nearer end. Runs on the tone-mapped image.

#include "fullscreen.hlsli"

cbuffer FxaaUniforms : register(b0, space3)
{
    float4 u_texel; // xy: one pixel (uv)
};

Texture2D<float4> t_image : register(t0, space2);
SamplerState s_image : register(s0, space2);

float luma(float3 c)
{
    return dot(c, float3(0.299, 0.587, 0.114));
}

float lumaAt(float2 uv)
{
    return luma(t_image.SampleLevel(s_image, uv, 0).rgb);
}

float4 PSMain(FullscreenOutput input) : SV_Target
{
    const float2 uv = input.uv;
    const float2 px = u_texel.xy;
    const float4 center = t_image.SampleLevel(s_image, uv, 0);
    const float m = luma(center.rgb);
    const float n = lumaAt(uv + float2(0, -px.y)), s = lumaAt(uv + float2(0, px.y));
    const float e = lumaAt(uv + float2(px.x, 0)), w = lumaAt(uv + float2(-px.x, 0));
    const float hi = max(m, max(max(n, s), max(e, w)));
    const float lo = min(m, min(min(n, s), min(e, w)));
    const float range = hi - lo;
    if (range < max(0.0312, hi * 0.125))
        return center;

    const float nw = lumaAt(uv + float2(-px.x, -px.y)), ne = lumaAt(uv + float2(px.x, -px.y));
    const float sw = lumaAt(uv + float2(-px.x, px.y)), se = lumaAt(uv + float2(px.x, px.y));
    // Subpixel blend: how much the centre stands out from its neighbourhood.
    const float average = (2.0 * (n + s + e + w) + nw + ne + sw + se) / 12.0;
    float sub = saturate(abs(average - m) / range);
    sub = smoothstep(0.0, 1.0, sub);
    sub = sub * sub * 0.75;

    const float edgeH = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
    const float edgeV = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
    const bool horizontal = edgeH >= edgeV;
    float step = horizontal ? px.y : px.x;
    const float l1 = horizontal ? n : w, l2 = horizontal ? s : e;
    const float g1 = abs(l1 - m), g2 = abs(l2 - m);
    const bool steeper1 = g1 >= g2;
    const float gradient = 0.25 * max(g1, g2);
    float edgeLuma;
    if (steeper1) { step = -step; edgeLuma = 0.5 * (l1 + m); }
    else edgeLuma = 0.5 * (l2 + m);

    float2 edgeUv = uv;
    if (horizontal) edgeUv.y += step * 0.5; else edgeUv.x += step * 0.5;
    const float2 along = horizontal ? float2(px.x, 0) : float2(0, px.y);
    float2 uv1 = edgeUv - along, uv2 = edgeUv + along;
    float end1 = lumaAt(uv1) - edgeLuma, end2 = lumaAt(uv2) - edgeLuma;
    bool done1 = abs(end1) >= gradient, done2 = abs(end2) >= gradient;
    static const float kSteps[10] = {1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 4.0, 8.0, 8.0};
    [unroll] for (int i = 0; i < 10; ++i)
    {
        if (done1 && done2)
            break;
        if (!done1) { uv1 -= along * kSteps[i]; end1 = lumaAt(uv1) - edgeLuma; done1 = abs(end1) >= gradient; }
        if (!done2) { uv2 += along * kSteps[i]; end2 = lumaAt(uv2) - edgeLuma; done2 = abs(end2) >= gradient; }
    }
    const float d1 = horizontal ? uv.x - uv1.x : uv.y - uv1.y;
    const float d2 = horizontal ? uv2.x - uv.x : uv2.y - uv.y;
    const bool nearer1 = d1 < d2;
    const float nearest = min(d1, d2);
    const float length = d1 + d2;
    const bool centerSmaller = m < edgeLuma;
    const bool goodSpan = ((nearer1 ? end1 : end2) < 0.0) != centerSmaller;
    float offset = goodSpan ? 0.5 - nearest / length : 0.0;
    offset = max(offset, sub);

    float2 finalUv = uv;
    if (horizontal) finalUv.y += offset * step; else finalUv.x += offset * step;
    return float4(t_image.SampleLevel(s_image, finalUv, 0).rgb, 1.0);
}
