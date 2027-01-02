precision highp float;
precision highp int;

uniform sampler2D sampler0;
uniform uint mode;
uniform int blur_radius;
uniform float blur_weights[16];

layout (std140)
uniform Lightmap {
    vec4 light_color;
    vec2 light_center;
    float range;
    uint falloff;
    float radius;
    float _pad0, _pad1, _pad2;
};

in vec4 v_penumbras;
in vec3 v_edges;
in vec3 v_proj_pos;
in vec4 v_endpoints;
in vec2 v_offset_from_light;

layout (location = 0) out vec4 color0;
layout (location = 1) out vec4 color1;

vec3 blurred(int radius) {
    ivec2 pos = ivec2(gl_FragCoord.xy);
    ivec2 last = textureSize(sampler0, 0) - 1;
    ivec2 dir = mode == 3u ? ivec2(1, 0) : ivec2(0, 1);
    vec3 sum = blur_weights[0] * texelFetch(sampler0, pos, 0).rgb;
    for (int i = 1; i <= radius; i++)
        sum += blur_weights[i] * (texelFetch(sampler0, max(pos - i * dir, ivec2(0)), 0).rgb
                                + texelFetch(sampler0, min(pos + i * dir, last), 0).rgb);
    return sum;
}

void main() {
    if (mode == 0u) // shadow mode: output shadow contribution
    {
        // penumbra evaluation
        vec2 penumbras = smoothstep(-1.0, 1.0, v_penumbras.xz / v_penumbras.yw);
        float penumbra = dot(penumbras, step(v_penumbras.yw, vec2(0.0)));
        penumbra -= 1.0/64.0; // precision fudge factor

        // edge clipping: mask out backward-projected shadows
        float edge_clip = step(v_edges.z, 0.0);

        // light penetration: soften near edge
        float intersection_t = clamp(v_edges.x / abs(v_edges.y), -0.5, 0.5);
        vec2 intersection_point = (0.5 - intersection_t) * v_endpoints.xy
                                + (0.5 + intersection_t) * v_endpoints.zw;
        vec2 penetration_delta = intersection_point - v_proj_pos.xy / v_proj_pos.z;
        float bleed = min(dot(penetration_delta, penetration_delta), 1.0);

        // bleed is dropped: it comes out 0 over the whole quad rather than only at the occluder,
        // which multiplied every shadow in the scene away. v_proj_pos, v_endpoints and v_edges.xy
        // feed nothing else now.
        float shadow = (1.0 - penumbra) * edge_clip;
        color0 = vec4(vec3(shadow), 1.0);
    }
    else if (mode == 2u) // light+blend mode: compute light * (1 - shadow_mask)
    {
        float shadow_mask = texelFetch(sampler0, ivec2(gl_FragCoord.xy), 0).r;
        float mask = clamp(1.0 - shadow_mask, 0.0, 1.0);

        float L = range;
        float dist = length(v_offset_from_light);
        float A = 1.0;
        if (falloff == 0u) // linear
            A = max(0.0, (L - dist) / L);
        else if (falloff == 1u) // constant
            A = step(dist, L);
        else if (falloff == 2u) // quadratic
        {
            float tmp = max(0.0, L - dist);
            A = tmp * tmp / (L * L);
        }

        color1 = vec4(light_color.rgb * light_color.a * A * mask, 1.0);
    }
    else // blur modes: 3 is horizontal, 4 vertical
    {
        // The HD 630 is slower with a loop count that isn't constant.
        vec3 sum = blur_radius == 3 ? blurred(3) : blurred(blur_radius);
        color0 = vec4(sum, 1.0);
        color1 = color0;
    }
}
