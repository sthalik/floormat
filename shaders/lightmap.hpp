#pragma once

#include "src/light-falloff.hpp"
#include "src/quads.hpp"
#include "texture-unit-cache.hpp"
#include <array>
#include <cr/Optional.h>
#include <cr/StringView.h>
#include <mg/Matrix3.h>
#include <mg/Vector4.h>
#include <mg/AbstractShaderProgram.h>
#include <mg/Framebuffer.h>
#include <mg/Mesh.h>
#include <mg/Texture.h>

namespace floormat {

struct texture_unit_cache;

struct light_s final
{
    Vector2 center;
    float dist = 1;
    float radius = 0;
    Vector4ub color;
    light_falloff falloff = light_falloff::linear;

    bool operator==(const light_s&) const noexcept;
};

class chunk;
class world;
struct chunk_coords_;

struct lightmap_shader final : GL::AbstractShaderProgram
{
    explicit lightmap_shader(texture_unit_cache& tuc);
    ~lightmap_shader() override;

    struct Framebuffer final {
        GL::Framebuffer fb{NoCreate}, accum_fb{NoCreate}, horizontal_blur_fb{NoCreate};
        GL::Texture2D scratch{NoCreate}, accum{NoCreate}, horizontally_blurred_accum{NoCreate};
    };

    struct shadow_vertex {
        Vector4 segment;      // endpoint_a.xy, endpoint_b.xy
        Vector2 shadow_coord; // x: endpoint select (0/1), y: near/far (0/1)
    };

    void begin_occlusion();
    void end_occlusion();
    void add_chunk(Vector2 neighbor_offset, chunk& c);
    void add_light(Vector2 neighbor_offset, const light_s& light);
    void bind();
    void finish();
    static int iter_bounds();

    /// Computes accum_texture() for the chunks covered_world_rect(center) spans, on center's z level.
    /// Needs face culling off and blending on. Leaves the lightmap's framebuffer bound.
    void render_lightmap(world& w, chunk_coords_ center);
    /// World xy of accum_texture() after render_lightmap(w, center), min at texture coordinate (0, 0).
    static Range2D covered_world_rect(chunk_coords_ center);

    GL::Texture2D& accum_texture();

    static constexpr float min_texels_per_pixel = .25f, max_texels_per_pixel = 4;
    /// Computes window_sized_accum_texture(), with texels_per_pixel texels per window pixel on each axis, from
    /// z_level's chunks in visible_chunks and their neighbors. Needs face culling off and blending on.
    void render_window_sized_lightmap(world& w, ArrayView<const chunk_coords_> visible_chunks, Vector2i window_size,
                                      Vector2i camera_offset, i8 z_level, float texels_per_pixel = 1);
    /// GL window coordinates (y up) of window_sized_accum_texture(), min at texture coordinate (0, 0).
    static Range2D covered_window_rect(Vector2i window_size);

    GL::Texture2D& window_sized_accum_texture();

    using Segment    = GL::Attribute<0, Vector4>;
    using ShadowCoord = GL::Attribute<1, Vector2>;

    // for the full-screen light quad (mode 2)
    using Position = GL::Attribute<0, Vector3>;

private:
    enum Uniform : u8 {
        SamplerUniform = 0, ModeUniform = 1, WorldToClipUniform = 2, BlurRadiusUniform = 3, BlurWeightsUniform = 4,
        UNIFORM_COUNT = 5
    };

    // a separate index space from the uniform locations above.
    // GL_MAX_UNIFORM_BUFFER_BINDINGS must be at least 36
    enum BlockBinding : UnsignedInt {
        BlockUniform = 35,
    };

    void setUniform(Uniform u, auto value);

    Int uniform_locations[UNIFORM_COUNT] = {};

    static constexpr StringView uniform_names[UNIFORM_COUNT] = {
        "sampler0"_s,
        "mode"_s,
        "world_to_clip"_s,
        "blur_radius"_s,
        "blur_weights"_s,
    };

    enum ShaderMode : u32
    {
        DrawShadowsMode     = 0,
        BlendLightmapMode   = 2,
        BlurHorizontalMode  = 3,
        BlurVerticalMode    = 4,
    };

    static Framebuffer make_framebuffer(Vector2i size, GL::SamplerWrapping wrapping, GL::SamplerFilter accum_filter);
    GL::Mesh make_occlusion_mesh();

    /// world_to_clip maps world xy relative to the chunk at neighbor_offset 0 to target's clip space.
    void bind(Framebuffer& target, const Matrix3& world_to_clip);
    void add_chunk_lights(Vector2 neighbor_offset, chunk& c);
    void blur_accum_texture(float texels_per_pixel);
    void add_colliders(Vector2 neighbor_offset, chunk& c);
    void add_segment(Vector2 neighbor_offset, Vector2 endpoint_a, Vector2 endpoint_b);
    [[nodiscard]] std::array<shadow_vertex, 4>& alloc_quad();

    texture_unit_cache& tuc; // NOLINT(*-avoid-const-or-ref-data-members)
    GL::Buffer vertex_buf{NoCreate}, index_buf{NoCreate},
               block_uniform_buf{GL::Buffer::TargetHint::Uniform, };
    Array<std::array<shadow_vertex, 4>> vertexes;
    Array<Quads::indexes> indexes;
    u32 count = 0, capacity = 0;
    Framebuffer framebuffer, window_sized_framebuffer;
    Framebuffer* render_target = &framebuffer;
    Matrix3 world_to_clip;
    i32 scratch_texture_unit = 0;
    GL::Mesh occlusion_mesh{NoCreate};
    static constexpr auto starting_capacity = 32;

    GL::Buffer light_vertex_buf{NoCreate};
    GL::Mesh light_mesh{NoCreate};
};

} // namespace floormat
