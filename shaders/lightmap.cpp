#include "lightmap.hpp"
#include "compat/assert.hpp"
#include "compat/zip.hpp"
#include "src/tile-defs.hpp"
#include "src/chunk.hpp"
#include "src/object-storage.inl"
#include "src/tile-bbox.hpp"
#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "src/quads-gl.hpp"
#include "src/object.hpp"
#include "loader/loader.hpp"
#include <utility>
#include <cr/StructuredBindings.h>
#include <cr/ArrayViewStl.h>
#include <cr/Pair.h>
#include <cr/Iterable.h>
#include <mg/Color.h>
#include <mg/Context.h>
#include <mg/MeshView.h>
#include <mg/Range.h>
#include <mg/Shader.h>
#include <mg/GL/Version.h>
#include <mg/Renderer.h>
#include <mg/TextureFormat.h>

namespace floormat {

namespace {

constexpr auto neighbor_count = 4;
constexpr float shadow_wall_depth = 8;
constexpr float real_image_size = 1024;

constexpr auto half_neighbors = (int)Math::ceil(neighbor_count/2.f);

constexpr auto image_size   = chunk_size<Vector2> * neighbor_count;

constexpr auto clip_start = Vector2{-1, -1};
constexpr auto clip_scale = 2/image_size;

constexpr auto image_size_ratio = real_image_size / image_size;

template<typename T, typename U>
GL::Mesh make_light_mesh(T&& vert, U&& index)
{
    GL::Mesh mesh{GL::MeshPrimitive::Triangles};
    mesh.addVertexBuffer(forward<T>(vert), 0, lightmap_shader::Position{})
        .setIndexBuffer(forward<U>(index), 0, Quads::index_gl_type)
        .setCount((i32)Quads::indexes_per_quad);
    return mesh;
}

struct Block final
{
    Vector4 light_color;
    Vector2 scale;
    Vector2 center_fragcoord;
    Vector2 center_clip;
    float range;
    u32 falloff;
    float radius;
    char _pad0[12];
};

} // namespace

auto lightmap_shader::make_framebuffer(Vector2i size) -> Framebuffer
{
    Framebuffer framebuffer;

    framebuffer.scratch = GL::Texture2D{};
    framebuffer.scratch
        .setWrapping(GL::SamplerWrapping::ClampToBorder)
        .setBorderColor(Color4{0, 0, 0, 1})
        .setStorage(1, GL::TextureFormat::RGBA8, size)
        .setMinificationFilter(GL::SamplerFilter::Nearest)
        .setMagnificationFilter(GL::SamplerFilter::Nearest);

    framebuffer.accum = GL::Texture2D{};
    framebuffer.accum
        .setWrapping(GL::SamplerWrapping::ClampToBorder)
        .setBorderColor(Color4{0, 0, 0, 1})
        .setStorage(1, GL::TextureFormat::RGBA8, size)
        .setMinificationFilter(GL::SamplerFilter::Nearest)
        .setMagnificationFilter(GL::SamplerFilter::Nearest);

    framebuffer.fb = GL::Framebuffer{{ {}, size }};
    framebuffer.fb
        .attachTexture(GL::Framebuffer::ColorAttachment{0}, framebuffer.scratch, 0)
        .clearColor(0, Color4{0, 0, 0, 1});

    // TODO: with ARB_texture_barrier, attach accum to fb and use texture barriers instead of accum_fb.
    // Not done because that was slower on the AMD iGPU, though faster on NVIDIA.
    framebuffer.accum_fb = GL::Framebuffer{{ {}, size }};
    framebuffer.accum_fb
        .attachTexture(GL::Framebuffer::ColorAttachment{0}, framebuffer.accum, 0)
        // lightmap.frag writes accum at output location 1.
        .mapForDraw({
            { 0u, GL::Framebuffer::DrawAttachment::None },
            { 1u, GL::Framebuffer::ColorAttachment{0} },
        })
        .clearColor(1, Color4{0, 0, 0, 1});

    return framebuffer;
}

GL::Mesh lightmap_shader::make_occlusion_mesh()
{
    GL::Mesh mesh{GL::MeshPrimitive::Triangles};
    mesh.addVertexBuffer(vertex_buf, 0, Segment{}, ShadowCoord{})
        .setIndexBuffer(index_buf, 0, Quads::index_gl_type)
        .setCount(i32(Quads::indexes_per_quad * capacity));
    return mesh;
}

void lightmap_shader::begin_occlusion()
{
    count = 0;
}

void lightmap_shader::end_occlusion()
{
    bool create_mesh = !vertex_buf.id();

    if (create_mesh)
    {
        occlusion_mesh = GL::Mesh{NoCreate};
        vertex_buf = GL::Buffer{vertexes.prefix(capacity), GL::BufferUsage::DynamicDraw};
        index_buf = GL::Buffer{indexes.prefix(capacity)};
        occlusion_mesh = make_occlusion_mesh();
    }
    else
    {
        if (!occlusion_mesh.id())
            occlusion_mesh = make_occlusion_mesh();
        if (count > 0)
        {
            vertex_buf.setSubData(0, vertexes.prefix(count));
            index_buf.setSubData(0, indexes.prefix(count));
        }
    }
}

std::array<lightmap_shader::shadow_vertex, 4>& lightmap_shader::alloc_quad()
{
    // The cap is checked after the shift, so the shift must not wrap.
    static_assert(Quads::max_quads_per_buffer <= (u32)-1 / 2);

    if (count == capacity)
    {
        if (capacity == 0)
            capacity = starting_capacity;
        else
            capacity <<= 1;
        fm_debug_assert(count < capacity);
        fm_assert(capacity <= Quads::max_quads_per_buffer);

        occlusion_mesh = GL::Mesh{NoCreate};
        vertex_buf = GL::Buffer{NoCreate};
        index_buf = GL::Buffer{NoCreate};
        auto vertexes_ = move(vertexes);
        auto indexes_ = move(indexes);
        vertexes = Array<std::array<shadow_vertex, 4>>{ValueInit, capacity};
        indexes = Array<Quads::indexes>{ValueInit, capacity};
        for (auto i = 0u; i < count; i++)
            vertexes[i] = vertexes_[i];
        for (auto i = 0u; i < count; i++)
            indexes[i] = indexes_[i];
        indexes[count] = Quads::quad_indexes(count);
        auto& ret = vertexes[count];
        count++;
        return ret;
    }
    else
    {
        fm_debug_assert(count < capacity);
        auto& ret = vertexes[count];
        indexes[count] = Quads::quad_indexes(count);
        count++;
        return ret;
    }
}

lightmap_shader::lightmap_shader(texture_unit_cache& tuc) : tuc{tuc}
{
    constexpr auto min_version = GL::Version::GL330;
    const auto version = GL::Context::current().version();

    if (version < min_version)
        fm_abort("floormat requires OpenGL version %d, only %d is supported", (int)min_version, (int)version);

    GL::Shader vert{min_version, GL::Shader::Type::Vertex};
    GL::Shader frag{min_version, GL::Shader::Type::Fragment};

    vert.addSource(loader.shader("shaders/lightmap.vert"));
    frag.addSource(loader.shader("shaders/lightmap.frag"));

    CORRADE_INTERNAL_ASSERT_OUTPUT(vert.compile());
    CORRADE_INTERNAL_ASSERT_OUTPUT(frag.compile());
    attachShaders({vert, frag});
    CORRADE_INTERNAL_ASSERT_OUTPUT(link());

    for (auto& [loc, name] : zip(uniform_locations, uniform_names))
    {
        loc = uniformLocation(name);
        fm_assert(loc != -1);
    }

    framebuffer = make_framebuffer(Vector2i((int)real_image_size));

    auto blend_vertexes = Quads::quad {{
        {  1, -1, 0 }, /* 3--1  1 */
        {  1,  1, 0 }, /* | /  /| */
        { -1, -1, 0 }, /* |/  / | */
        { -1,  1, 0 }, /* 2  2--0 */
    }};
    light_mesh = make_light_mesh(GL::Buffer{blend_vertexes}, GL::Buffer{Quads::quad_indexes(0)});

    setUniform(SamplerUniform, 0);
    setUniform(ModeUniform, DrawShadowsMode);

    Block block {
        .light_color = 0xffffffff_rgbaf,
        .scale = Vector2(1),
        .center_fragcoord = Vector2(0, 0),
        .center_clip = Vector2(-1, -1),
        .range = 1.f,
        .falloff = (u32)light_falloff::constant,
        .radius = 0.f,
        ._pad0 = {},
    };

    setUniformBlockBinding(uniformBlockIndex("Lightmap"_s), BlockUniform);
    block_uniform_buf.setData({&block, 1}, GL::BufferUsage::DynamicDraw);
    block_uniform_buf.bind(GL::Buffer::Target::Uniform, BlockUniform);
}

void lightmap_shader::add_light(Vector2 neighbor_offset, const light_s& light)
{
    neighbor_offset += Vector2((float)half_neighbors);

    float range = 0;

    fm_assert(light.falloff < light_falloff::COUNT);
    switch (light.falloff)
    {
    case light_falloff::COUNT: std::unreachable();
    case light_falloff::constant:
        range = TILE_MAX_DIM;
        break;
    case light_falloff::linear:
    case light_falloff::quadratic:
        range = light.dist;
        break;
    }

    range *= tile_size<float>;
    range = std::fmax(0.f, range);

    auto center_fragcoord = light.center + neighbor_offset * chunk_size<Vector2> + half_tile<Vector2>;
    auto center_clip = clip_start + center_fragcoord * clip_scale;

    // light radius in pixels

    Block block = {
        .light_color = Vector4(light.color)  / 255.f,
        .scale = Vector2(1) / real_image_size,
        .center_fragcoord = center_fragcoord * image_size_ratio,
        .center_clip = center_clip,
        .range = range * image_size_ratio.sum()/2,
        .falloff = (u32)light.falloff,
        .radius = light.radius * image_size_ratio.sum()/2,
        ._pad0 = {},
    };

    block_uniform_buf.setSubData(0, {&block, 1});

    const auto scissor_box = Math::intersect(
        Range2Di{Vector2i{Math::floor(block.center_fragcoord - Vector2{block.range})},
                 Vector2i{Math::ceil(block.center_fragcoord + Vector2{block.range})}}.padded(Vector2i{1}),
        Range2Di{{}, Vector2i{(int)real_image_size}});
    GL::Renderer::setScissor(scissor_box);

    // --- Pass 1: accumulate shadow mask to attachment 0 ---
    framebuffer.fb.bind();

    // clear shadow mask to black (no shadow)
    framebuffer.fb.clearColor(0, Color4{0, 0, 0, 1});

    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::One, BlendFunction::One);

    setUniform(ModeUniform, DrawShadowsMode);
    setUniform(SamplerUniform, 0);
    fm_assert(occlusion_mesh.id());
    auto mesh_view = GL::MeshView{occlusion_mesh};
    mesh_view.setCount((i32)(count * Quads::indexes_per_quad));
    AbstractShaderProgram::draw(mesh_view);

    // --- Pass 2: compute light * (1 - shadow), accumulate to accum_fb ---
    framebuffer.accum_fb.bind();

    setUniform(ModeUniform, BlendLightmapMode);
    setUniform(SamplerUniform, scratch_texture_unit);
    AbstractShaderProgram::draw(light_mesh);
}

void lightmap_shader::bind()
{
    framebuffer.accum_fb.bind();
    framebuffer.accum_fb.clearColor(1, Color4{0, 0, 0, 1});
    GL::Renderer::enable(GL::Renderer::Feature::ScissorTest);
    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::One, BlendFunction::One);
    scratch_texture_unit = tuc.bind(framebuffer.scratch);
}

void lightmap_shader::finish()
{
    GL::Renderer::disable(GL::Renderer::Feature::ScissorTest);
    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::SourceAlpha, BlendFunction::OneMinusSourceAlpha);
}

GL::Texture2D& lightmap_shader::accum_texture()
{
    fm_debug_assert(framebuffer.accum.id());
    return framebuffer.accum;
}

int lightmap_shader::iter_bounds()
{
    return half_neighbors;
}

void lightmap_shader::add_segment(Vector2 neighbor_offset, Vector2 endpoint_a, Vector2 endpoint_b)
{
    auto off = neighbor_offset*chunk_size<Vector2> + half_tile<Vector2>;
    endpoint_a += off;
    endpoint_b += off;

    // convert to clip space for the segment endpoints
    auto a_clip = clip_start + endpoint_a * clip_scale;
    auto b_clip = clip_start + endpoint_b * clip_scale;

    auto seg = Vector4{a_clip.x(), a_clip.y(), b_clip.x(), b_clip.y()};

    auto& verts = alloc_quad();
    // shadow_coord.x = endpoint select (0 = A, 1 = B)
    // shadow_coord.y = near/far (0 = far/projected, 1 = near/at endpoint)
    verts[0] = { seg, Vector2{0, 0} };  // endpoint A, far
    verts[1] = { seg, Vector2{1, 0} };  // endpoint B, far
    verts[2] = { seg, Vector2{0, 1} };  // endpoint A, near
    verts[3] = { seg, Vector2{1, 1} };  // endpoint B, near
}

void lightmap_shader::add_chunk(Vector2 neighbor_offset, chunk& c)
{
    neighbor_offset += Vector2(half_neighbors);

    add_geometry(neighbor_offset, c);
    add_objects(neighbor_offset, c);
}

void lightmap_shader::add_geometry(Vector2 neighbor_offset, chunk& c)
{
    for (auto i = 0uz; i < TILE_COUNT; i++)
    {
        auto t = c[i];
        if (auto atlas = t.ground_atlas())
            if (atlas->pass_mode() == pass_mode::blocked)
            {
                auto [min, max] = whole_tile(i);
                // 4 edges: N, E, S, W
                add_segment(neighbor_offset, {min.x(), max.y()}, {max.x(), max.y()}); // north edge
                add_segment(neighbor_offset, {max.x(), max.y()}, {max.x(), min.y()}); // east edge
                add_segment(neighbor_offset, {max.x(), min.y()}, {min.x(), min.y()}); // south edge
                add_segment(neighbor_offset, {min.x(), min.y()}, {min.x(), max.y()}); // west edge
            }
        if (auto atlas = t.wall_north_atlas())
            if (atlas->info().passability == pass_mode::blocked)
            {
                auto start = tile_start(i);
                auto min = start - Vector2(0, shadow_wall_depth),
                     max = start + Vector2(TILE_SIZE2[0], 0);
                add_segment(neighbor_offset, {min.x(), max.y()}, {max.x(), max.y()}); // north edge
                add_segment(neighbor_offset, {max.x(), max.y()}, {max.x(), min.y()}); // east edge
                add_segment(neighbor_offset, {max.x(), min.y()}, {min.x(), min.y()}); // south edge
                add_segment(neighbor_offset, {min.x(), min.y()}, {min.x(), max.y()}); // west edge
            }
        if (auto atlas = t.wall_west_atlas())
            if (atlas->info().passability == pass_mode::blocked)
            {
                auto start = tile_start(i);
                auto min = start - Vector2(shadow_wall_depth, 0),
                     max = start + Vector2(0, TILE_SIZE[1]);
                add_segment(neighbor_offset, {min.x(), max.y()}, {max.x(), max.y()}); // north edge
                add_segment(neighbor_offset, {max.x(), max.y()}, {max.x(), min.y()}); // east edge
                add_segment(neighbor_offset, {max.x(), min.y()}, {min.x(), min.y()}); // south edge
                add_segment(neighbor_offset, {min.x(), min.y()}, {min.x(), max.y()}); // west edge
            }
    }
}

void lightmap_shader::add_objects(Vector2 neighbor_offset, chunk& c)
{
    for (const auto& eʹ : c.objects())
    {
        const auto& e = *eʹ;
        if (e.is_virtual())
            continue;
        if (e.pass != pass_mode::blocked)
            continue;
        auto center = Vector2(e.offset) + Vector2(e.bbox_offset) +
                      Vector2(e.coord.local()) * TILE_SIZE2;
        auto min = center - Vector2(e.bbox_size/2), max = min + Vector2(e.bbox_size);

        add_segment(neighbor_offset, {min.x(), max.y()}, {max.x(), max.y()}); // north
        add_segment(neighbor_offset, {max.x(), max.y()}, {max.x(), min.y()}); // east
        add_segment(neighbor_offset, {max.x(), min.y()}, {min.x(), min.y()}); // south
        add_segment(neighbor_offset, {min.x(), min.y()}, {min.x(), max.y()}); // west
    }
}

void lightmap_shader::setUniform(Uniform u, auto value)
{
    fm_assert(u < UNIFORM_COUNT);
    Int loc = uniform_locations[u];
    AbstractShaderProgram::setUniform(loc, value);
}

bool light_s::operator==(const light_s&) const noexcept = default;

lightmap_shader::~lightmap_shader() = default;

} // namespace floormat
