precision highp float;

uniform uint mode;
uniform mat3 world_to_clip;

// World xy is relative to the origin of the chunk at neighbor offset 0.
layout (std140)
uniform Lightmap {
    vec4 light_color;
    vec2 light_center;
    float range;
    uint falloff;
    float radius;
    float _pad0, _pad1, _pad2;
};

// shadow geometry attributes
layout (location = 0) in vec4 a_segment;      // endpoint_a.xy, endpoint_b.xy
layout (location = 1) in vec2 a_shadow_coord;  // x: endpoint select, y: near/far

// light quad attribute (reuses location 0 as vec3)
// layout (location = 0) in vec3 position;

// Perspective-correct: the far vertices have w = 0, and the fragment shader uses only
// ratios of these, which cancel the interpolated w. noperspective comes out NaN on Mesa.
out vec4 v_penumbras;
out vec3 v_edges; // z = edge clip, xy = light penetration
out vec3 v_proj_pos;
out vec4 v_endpoints;
out vec2 v_offset_from_light;

mat2 adjugate(mat2 m) {
    return mat2(m[1][1], -m[0][1], -m[1][0], m[0][0]);
}

float distance_to_segment(vec2 p, vec2 a, vec2 b) {
    vec2 ab = b - a;
    float t = clamp(dot(p - a, ab) / max(dot(ab, ab), 1e-30), 0.0, 1.0);
    return distance(p, a + t * ab);
}

void main() {
    v_offset_from_light = vec2(0);
    // Every enabled clip distance must be written, and only shadow mode clips.
    gl_ClipDistance[0] = 1.0;
    gl_ClipDistance[1] = 1.0;
    gl_ClipDistance[2] = 1.0;
    gl_ClipDistance[3] = 1.0;

    if (mode == 0u &&
        distance_to_segment(light_center, a_segment.xy, a_segment.zw) > max(range, radius) + 1.0)
    {
        v_penumbras = vec4(0);
        v_edges = vec3(0);
        v_proj_pos = vec3(0);
        v_endpoints = vec4(0);
        gl_Position = vec4(2, 2, 0, 1);
    }
    else if (mode == 0u) // shadow mode
    {
        vec2 endpoint_a = a_segment.xy;
        vec2 endpoint_b = a_segment.zw;
        vec2 endpoint = mix(endpoint_a, endpoint_b, a_shadow_coord.x);

        // deltas from endpoints to light center
        vec2 delta_a = endpoint_a - light_center;
        vec2 delta_b = endpoint_b - light_center;
        vec2 delta   = endpoint   - light_center;

        // perpendicular offsets for penumbra expansion
        float lr = radius;

        // Cap lr so the shadow quad's angular span stays under 180°, past which its far
        // vertices cross and the quad degenerates. The break point is lr_max = min_dist *
        // tan((π - α) / 2) = min_dist * (1 + cos α) / sin α, α being the segment's angular span
        // from the light, and 0.98 keeps below it. No acos()/tan(): acos() rounds α to 0 for a
        // segment seen edge-on, and tan(float(π)/2) < 0.
        float len_a = length(delta_a);
        float len_b = length(delta_b);
        float min_dist = min(len_a, len_b);
        vec2 dir_a = delta_a / len_a, dir_b = delta_b / len_b;
        float cos_alpha = dot(dir_a, dir_b);
        float sin_alpha = abs(dir_a.x * dir_b.y - dir_a.y * dir_b.x);
        float max_lr = 0.98 * min_dist * (1.0 + cos_alpha);
        lr = min(lr, max_lr / max(sin_alpha, 1e-30));

        vec2 offset_a = vec2(-lr,  lr) * normalize(delta_a).yx;
        vec2 offset_b = vec2( lr, -lr) * normalize(delta_b).yx;

        // Quads without area are dropped. With the light on the segment, clipping between opposite far vertices
        // gives a direction set by rounding error. With it at an endpoint, that far vertex has no direction.
        vec2 far_a = delta_a - offset_a, far_b = delta_b - offset_b;
        if (endpoint_a == light_center || endpoint_b == light_center ||
            dot(far_a, far_b) < 0.0 &&
            abs(far_a.x * far_b.y - far_a.y * far_b.x) < 1e-5 * length(far_a) * length(far_b))
        {
            gl_Position = vec4(2, 2, 0, 1);
            return;
        }

        // The edge clip in lightmap.frag leaves no shadow of a segment that faces away from the light.
        vec2 seg_delta  = endpoint_b - endpoint_a;
        vec2 seg_normal = seg_delta.yx * vec2(-1.0, 1.0);
        if (dot(seg_normal, far_a) > 0.0 && dot(seg_normal, far_b) > 0.0)
        {
            gl_Position = vec4(2, 2, 0, 1);
            return;
        }

        vec2 offset   = mix(offset_a, offset_b, a_shadow_coord.x);

        // project: w=1 for near vertices, w=0 for far (projected to infinity)
        float w = a_shadow_coord.y;
        vec2 proj_pos_2d = mix(delta - offset, endpoint, w);

        // penumbra gradient coordinates via adjugate matrix
        vec2 penumbra_a = adjugate(mat2( offset_a, -delta_a)) * (delta - mix(offset, delta_a, w));
        vec2 penumbra_b = adjugate(mat2(-offset_b,  delta_b)) * (delta - mix(offset, delta_b, w));

        v_penumbras = (lr > 0.0) ? vec4(penumbra_a, penumbra_b) : vec4(0, 1, 0, 1);

        // edge clipping (prevents backward shadow projection)
        v_edges.z = dot(seg_normal, delta - offset) * (1.0 - w);

        // light penetration
        float light_penetration = 0.01;
        v_edges.xy = -adjugate(mat2(seg_delta, delta_a + delta_b)) * (delta - offset * (1.0 - w));
        v_edges.y *= 2.0;

        v_proj_pos = vec3(proj_pos_2d, w * light_penetration);
        v_endpoints = vec4(endpoint_a, endpoint_b) / light_penetration;

        // The light pass reads the shadow mask only inside the light's range square.
        vec2 from_light = proj_pos_2d - light_center * w;
        gl_ClipDistance[0] = range * w - from_light.x;
        gl_ClipDistance[1] = range * w + from_light.x;
        gl_ClipDistance[2] = range * w - from_light.y;
        gl_ClipDistance[3] = range * w + from_light.y;

        // world_to_clip is affine, so the far vertices stay at infinity.
        gl_Position = vec4((world_to_clip * vec3(proj_pos_2d, w)).xy, 0, w);
    }
    else
    {
        v_penumbras = vec4(0);
        v_edges = vec3(0);
        v_proj_pos = vec3(0);
        v_endpoints = vec4(0);
        // a_segment.xy is actually the position.xy for the light quad
        if (mode == 2u) // light+blend mode
        {
            v_offset_from_light = a_segment.xy * range;
            gl_Position = vec4((world_to_clip * vec3(light_center + v_offset_from_light, 1)).xy, 0, 1);
        }
        else // blur modes
            gl_Position = vec4(a_segment.xy, 0, 1);
    }
}
