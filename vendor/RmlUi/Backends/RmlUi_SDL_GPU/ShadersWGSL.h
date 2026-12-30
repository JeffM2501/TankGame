#pragma once

// TankGame patch: this folder's three shaders in WGSL, for SDL's WebGPU
// backend. It wants a vertex shader's uniforms in group 1, and a fragment
// shader's textures in group 2 with each sampler after its texture.

static const char shader_frag_color_wgsl[] = R"(
@fragment fn main(@location(0) color : vec4f) -> @location(0) vec4f {
    return color;
}
)";

static const char shader_frag_texture_wgsl[] = R"(
@group(2) @binding(0) var image : texture_2d<f32>;
@group(2) @binding(1) var image_sampler : sampler;

@fragment fn main(@location(0) color : vec4f, @location(1) tex_coord : vec2f) -> @location(0) vec4f {
    return color * textureSample(image, image_sampler, tex_coord);
}
)";

static const char shader_vert_wgsl[] = R"(
struct Transform { matrix : mat4x4f }
struct Translate { offset : vec2f }
@group(1) @binding(0) var<uniform> transform : Transform;
@group(1) @binding(1) var<uniform> translate : Translate;

struct Output {
    @location(0) color : vec4f,
    @location(1) tex_coord : vec2f,
    @builtin(position) position : vec4f,
}

@vertex fn main(@location(0) position : vec2f, @location(1) color : vec4f, @location(2) tex_coord : vec2f) -> Output {
    var output : Output;
    output.color = color;
    output.tex_coord = tex_coord;
    output.position = transform.matrix * vec4f(position + translate.offset, 0.0, 1.0);
    return output;
}
)";
