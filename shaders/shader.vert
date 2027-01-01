precision highp float;

uniform vec2 scale;
uniform vec2 offset;
uniform uint camera_depth;
uniform vec2 lightmap_origin;
uniform vec2 lightmap_size;
uniform float lightmap_floor_z;

in vec4 position;
in vec3 texcoords;
in vec2 lightmap_sample_offset;
in uint depth;
in float ambient;
in float light_coefficient;

out vec3 frag_texcoords;
out vec2 frag_light_coord;
flat out float frag_ambient;
flat out float frag_light_coefficient;

vec2 project_to_clip(vec3 p) {
    const float factor = 0.5;
    float x = -p.y, y = -p.x, z = p.z;
    return vec2((x-y+offset.x)*scale.x, ((x+y+z*2.0)*factor-offset.y)*scale.y);
}

void main() {
    float d = float(int(depth - camera_depth)) * (1.0/1048576.0);
    gl_Position = vec4(project_to_clip(position.xyz), d, 1);
    frag_texcoords = texcoords;
    frag_ambient = ambient;
    frag_light_coefficient = light_coefficient;
    // The lightmap holds light on the floor at lightmap_floor_z, as this projection draws it.
    vec2 sample_clip = project_to_clip(vec3(position.xy + lightmap_sample_offset, lightmap_floor_z));
    frag_light_coord = ((sample_clip + 1.0) / scale - lightmap_origin) / lightmap_size;
}
