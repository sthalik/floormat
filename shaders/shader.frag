precision highp float;
#ifdef GL_ES
precision highp sampler2DArray;
#endif

uniform vec4 tint;
uniform bool enable_lightmap;
uniform float art_exponent;
uniform float light_exponent;
uniform sampler2DArray sampler;
uniform sampler2D lightmap_sampler;

in vec3 frag_texcoords;
in vec2 frag_light_coord;
flat in float frag_ambient;
flat in float frag_light_coefficient;
out vec4 color;
//layout (depth_greater) out float gl_FragDepth;

void main() {
    vec4 art = texture(sampler, frag_texcoords);
    // art is gamma-encoded and light is linear. This equals decoding art, multiplying by light, then encoding.
    // pow(x, 1.0) isn't always exactly x. On the AMD iGPU it changed a few pixels by one level.
    if (art_exponent != 1.0)
        art.rgb = pow(art.rgb, vec3(art_exponent));
    if (enable_lightmap)
    {
        vec3 light = frag_ambient + frag_light_coefficient * texture(lightmap_sampler, frag_light_coord).rgb;
        art.rgb *= pow(light, vec3(light_exponent));
    }
    color = art * tint;
    //if (color.a == 0)
    //    discard;
}
