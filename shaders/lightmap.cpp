#include "lightmap.hpp"
#include "compat/assert.hpp"
#include "compat/scratch-buffer.inl"
#include "compat/zip.hpp"
#include "src/tile-defs.hpp"
#include "src/chunk.hpp"
#include "src/world.hpp"
#include "src/light.hpp"
#include "src/object-storage.inl"
#include "src/collision.hpp"
#include "src/pass-through.hpp"
#include "src/spatial-index.hpp"
#include "src/quads-gl.hpp"
#include "loader/loader.hpp"
#include "shader.hpp"
#include <bit>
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
constexpr float real_image_size = 1024;

constexpr auto half_neighbors = (int)Math::ceil(neighbor_count/2.f);

constexpr auto image_size   = chunk_size<Vector2> * neighbor_count;

constexpr auto clip_start = Vector2{-1, -1};
constexpr auto clip_scale = 2/image_size;

constexpr auto world_to_clip_around_center = Matrix3{
    Vector3{clip_scale.x(), 0, 0},
    Vector3{0, clip_scale.y(), 0},
    Vector3{clip_start + (half_tile<Vector2> + Vector2((float)half_neighbors) * chunk_size<Vector2>) * clip_scale, 1},
};

// Window pixels the window-sized lightmap extends past the window's left and bottom edges, then right and top.
// The bottom margin is widest because walls and scenery sample it at their foot, which can be below the window.
constexpr auto window_margin_min = Vector2i{128, 256}, window_margin_max = Vector2i{128, 128};

constexpr GL::Renderer::Feature clip_distance_features[] = {
    GL::Renderer::Feature::ClipDistance0, GL::Renderer::Feature::ClipDistance1,
    GL::Renderer::Feature::ClipDistance2, GL::Renderer::Feature::ClipDistance3,
};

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
    Vector2 light_center;
    float range;
    u32 falloff;
    float radius;
    char _pad0[12];
};

constexpr auto max_blur_weights = 16uz;

// Three 3-texel box blurs in a row have the weights 7, 6, 3 and 1. Interpolating between them at other resolutions
// keeps the blur equally wide in window pixels.
float blur_weight(float distance_in_pixels)
{
    constexpr float weights[] = {7, 6, 3, 1, 0, 0};
    const auto i = (u32)distance_in_pixels;
    return Math::lerp(weights[i], weights[i+1], distance_in_pixels - (float)i);
}

// accum holds linear light. sRGB encoding leaves enough dark levels in 8 bits, unlike RGBA8.
constexpr auto accum_format = GL::TextureFormat::SRGB8Alpha8;

} // namespace

auto lightmap_shader::make_framebuffer(Vector2i size, GL::SamplerWrapping wrapping, GL::SamplerFilter accum_filter)
    -> Framebuffer
{
    Framebuffer framebuffer;

    framebuffer.scratch = GL::Texture2D{};
    framebuffer.scratch
        .setWrapping(wrapping)
        .setBorderColor(Color4{0, 0, 0, 1})
        .setStorage(1, GL::TextureFormat::R8, size)
        .setMinificationFilter(GL::SamplerFilter::Nearest)
        .setMagnificationFilter(GL::SamplerFilter::Nearest);

    framebuffer.accum = GL::Texture2D{};
    framebuffer.accum
        .setWrapping(wrapping)
        .setBorderColor(Color4{0, 0, 0, 1})
        .setStorage(1, accum_format, size)
        .setMinificationFilter(accum_filter)
        .setMagnificationFilter(accum_filter);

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

    framebuffer = make_framebuffer(Vector2i((int)real_image_size), GL::SamplerWrapping::ClampToBorder,
                                   GL::SamplerFilter::Nearest);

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
        .light_center = Vector2(0, 0),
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
    fm_assert(light.falloff < light_falloff::COUNT);
    const auto range = std::fmax(0.f, light.dist * tile_size<float>);

    const auto center = light.center + neighbor_offset * chunk_size<Vector2>;
    const auto color = Vector4(light.color) / 255.f;

    Block block = {
        .light_color = {Math::pow(color.rgb(), tile_shader::art_gamma), color.a()},
        .light_center = center,
        .range = range,
        .falloff = (u32)light.falloff,
        .radius = light.radius,
        ._pad0 = {},
    };

    auto& target = *render_target;
    const auto size = target.fb.viewport().size();
    const auto fragcoord_at = [&](Vector2 corner) {
        return (world_to_clip.transformPoint(center + corner * range) + Vector2{1}) * .5f * Vector2(size);
    };
    const auto p00 = fragcoord_at({-1, -1}), p10 = fragcoord_at({1, -1}),
               p01 = fragcoord_at({-1, 1}), p11 = fragcoord_at({1, 1});
    const auto lo = Math::min(Math::min(p00, p10), Math::min(p01, p11)),
               hi = Math::max(Math::max(p00, p10), Math::max(p01, p11));
    const auto scissor_box = Math::intersect(
        Range2Di{Vector2i{Math::floor(lo)}, Vector2i{Math::ceil(hi)}}.padded(Vector2i{1}),
        Range2Di{{}, size});
    if (scissor_box.size().isZero())
        return;
    GL::Renderer::setScissor(scissor_box);
    block_uniform_buf.setSubData(0, {&block, 1});

    // --- Pass 1: accumulate shadow mask to attachment 0 ---
    target.fb.bind();

    // clear shadow mask to black (no shadow)
    target.fb.clearColor(0, Color4{0, 0, 0, 1});

    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::One, BlendFunction::One);

    setUniform(ModeUniform, DrawShadowsMode);
    setUniform(SamplerUniform, 0);
    fm_assert(occlusion_mesh.id());
    auto mesh_view = GL::MeshView{occlusion_mesh};
    mesh_view.setCount((i32)(count * Quads::indexes_per_quad));
    AbstractShaderProgram::draw(mesh_view);

    // --- Pass 2: compute light * (1 - shadow), accumulate to accum_fb ---
    target.accum_fb.bind();

    setUniform(ModeUniform, BlendLightmapMode);
    setUniform(SamplerUniform, scratch_texture_unit);
    AbstractShaderProgram::draw(light_mesh);
}

void lightmap_shader::bind()
{
    bind(framebuffer, world_to_clip_around_center);
}

void lightmap_shader::bind(Framebuffer& target, const Matrix3& target_world_to_clip)
{
    render_target = &target;
    world_to_clip = target_world_to_clip;
    setUniform(WorldToClipUniform, world_to_clip);
    target.accum_fb.bind();
    target.accum_fb.clearColor(1, Color4{0, 0, 0, 1});
    GL::Renderer::enable(GL::Renderer::Feature::FramebufferSrgb);
    GL::Renderer::enable(GL::Renderer::Feature::ScissorTest);
    for (auto f : clip_distance_features)
        GL::Renderer::enable(f);
    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::One, BlendFunction::One);
    scratch_texture_unit = tuc.bind(target.scratch);
}

void lightmap_shader::blur_accum_texture(float texels_per_pixel)
{
    const auto radius = (i32)Math::ceil(4*texels_per_pixel) - 1;
    fm_assert(radius >= 0 && (u32)radius < max_blur_weights);
    float weights[max_blur_weights] = {}, sum = 0;
    for (auto i = 0; i <= radius; i++)
    {
        weights[i] = blur_weight((float)i / texels_per_pixel);
        sum += i == 0 ? weights[i] : 2*weights[i];
    }
    for (auto& x : weights)
        x /= sum;
    setUniform(BlurRadiusUniform, radius);
    setUniform(BlurWeightsUniform, ArrayView<const float>{weights});

    auto& target = *render_target;
    if (!target.horizontally_blurred_accum.id())
    {
        const auto size = target.accum_fb.viewport().size();
        target.horizontally_blurred_accum = GL::Texture2D{};
        target.horizontally_blurred_accum
            .setWrapping(GL::SamplerWrapping::ClampToEdge)
            .setStorage(1, accum_format, size)
            .setMinificationFilter(GL::SamplerFilter::Nearest)
            .setMagnificationFilter(GL::SamplerFilter::Nearest);
        target.horizontal_blur_fb = GL::Framebuffer{{ {}, size }};
        target.horizontal_blur_fb
            .attachTexture(GL::Framebuffer::ColorAttachment{0}, target.horizontally_blurred_accum, 0);
    }

    GL::Renderer::disable(GL::Renderer::Feature::ScissorTest);
    using BlendFunction = Magnum::GL::Renderer::BlendFunction;
    GL::Renderer::setBlendFunction(BlendFunction::One, BlendFunction::Zero);
    const auto accum_unit = tuc.bind(target.accum),
               horizontally_blurred_accum_unit = tuc.bind(target.horizontally_blurred_accum);

    target.horizontal_blur_fb.bind();
    setUniform(ModeUniform, BlurHorizontalMode);
    setUniform(SamplerUniform, accum_unit);
    AbstractShaderProgram::draw(light_mesh);

    target.accum_fb.bind();
    setUniform(ModeUniform, BlurVerticalMode);
    setUniform(SamplerUniform, horizontally_blurred_accum_unit);
    AbstractShaderProgram::draw(light_mesh);
}

void lightmap_shader::finish()
{
    GL::Renderer::disable(GL::Renderer::Feature::FramebufferSrgb);
    GL::Renderer::disable(GL::Renderer::Feature::ScissorTest);
    for (auto f : clip_distance_features)
        GL::Renderer::disable(f);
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

Range2D lightmap_shader::covered_world_rect(chunk_coords_ center)
{
    const auto offset = Vector2(Vector2i{center.x, center.y} - Vector2i{half_neighbors});
    return Range2D::fromSize(offset * chunk_size<Vector2> - half_tile<Vector2>, image_size);
}

void lightmap_shader::render_lightmap(world& w, chunk_coords_ center)
{
    const auto [x, y, z] = center;
    const auto for_each_chunk = [&](auto&& fn) {
        for (int j = y - half_neighbors; j < y + half_neighbors; j++)
            for (int i = x - half_neighbors; i < x + half_neighbors; i++)
                if (auto* c = w.at(chunk_coords_{(i16)i, (i16)j, z}))
                    fn(Vector2(Vector2i{i - x, j - y}), *c);
    };

    begin_occlusion();
    for_each_chunk([&](Vector2 offset, chunk& c) { add_chunk(offset, c); });
    end_occlusion();
    bind();
    for_each_chunk([&](Vector2 offset, chunk& c) { add_chunk_lights(offset, c); });
    finish();
}

GL::Texture2D& lightmap_shader::window_sized_accum_texture()
{
    fm_debug_assert(window_sized_framebuffer.accum.id());
    return window_sized_framebuffer.accum;
}

Range2D lightmap_shader::covered_window_rect(Vector2i window_size)
{
    return Range2D{Range2Di{-window_margin_min, window_size + window_margin_max}};
}

void lightmap_shader::render_window_sized_lightmap(world& w, ArrayView<const chunk_coords_> visible_chunks,
                                                   Vector2i window_size, Vector2i camera_offset, i8 z_level,
                                                   float texels_per_pixel)
{
    fm_assert(texels_per_pixel >= min_texels_per_pixel && texels_per_pixel <= max_texels_per_pixel);
    const auto covered_window_size = window_size + window_margin_min + window_margin_max;
    // TODO: split into several textures instead of clamping, which leaves fewer texels than window pixels.
    // Not done because the window's viewport has the same limit on NVIDIA and the AMD iGPU.
    const auto wanted_size = Vector2i{Math::ceil(Vector2(covered_window_size) * texels_per_pixel)};
    const auto texture_size = Math::min(wanted_size, GL::Texture2D::maxSize());
    if (!window_sized_framebuffer.accum.id() || window_sized_framebuffer.fb.viewport().size() != texture_size)
        window_sized_framebuffer = make_framebuffer(texture_size, GL::SamplerWrapping::ClampToEdge,
                                                    GL::SamplerFilter::Linear);

    bool has_visible_chunk = false;
    Vector2i min, max;
    for (auto ch : visible_chunks)
        if (ch.z == z_level)
        {
            const auto xy = Vector2i{ch.x, ch.y};
            min = has_visible_chunk ? Math::min(min, xy) : xy;
            max = has_visible_chunk ? Math::max(max, xy) : xy;
            has_visible_chunk = true;
        }

    ScratchBuffer<chunk*> chunks_near_window;
    if (has_visible_chunk)
    {
        chunks_near_window.reserve((u32)(max - min + Vector2i{3}).product());
        for (int j = min.y() - 1; j <= max.y() + 1; j++)
            for (int i = min.x() - 1; i <= max.x() + 1; i++)
            {
                bool is_near_visible_chunk = false;
                for (auto ch : visible_chunks)
                    if (ch.z == z_level && Math::abs(ch.x - i) <= 1 && Math::abs(ch.y - j) <= 1)
                    {
                        is_near_visible_chunk = true;
                        break;
                    }
                if (is_near_visible_chunk)
                    if (auto* c = w.at(chunk_coords_{(i16)i, (i16)j, z_level}))
                        chunks_near_window.push_back(c);
            }
    }

    // Must match tile_shader's projection of world xy, relative to chunk `min`, onto z_level's floor.
    const auto origin = Vector3i{min * chunk_size<i32>, z_level * tile_size_z};
    const auto origin_pixel = tile_shader::point_to_pixel(origin, window_size, camera_offset);
    const auto origin_fragcoord = Vector2{origin_pixel.x(), (float)window_size.y() - origin_pixel.y()}
                                + Vector2(window_margin_min);
    const auto scale = 2 / Vector2(covered_window_size);
    const auto target_world_to_clip = Matrix3{
        Vector3{scale.x(), -scale.y()/2, 0},
        Vector3{-scale.x(), -scale.y()/2, 0},
        Vector3{origin_fragcoord * scale - Vector2{1}, 1},
    };

    const auto offset_of = [&](const chunk& c) {
        return Vector2(Vector2i{c.coord().x, c.coord().y} - min);
    };

    begin_occlusion();
    for (auto* c : chunks_near_window)
        add_chunk(offset_of(*c), *c);
    end_occlusion();
    bind(window_sized_framebuffer, target_world_to_clip);
    for (auto* c : chunks_near_window)
        add_chunk_lights(offset_of(*c), *c);
    blur_accum_texture(texels_per_pixel);
    finish();
}

void lightmap_shader::add_chunk_lights(Vector2 neighbor_offset, chunk& c)
{
    for (const light& li : c.objects().list<light>())
        if (li.max_distance >= 1e-6f)
            add_light(neighbor_offset, light_s{
                .center = Vector2(li.coord.local()) * tile_size<Vector2> + Vector2(li.offset),
                .dist = li.max_distance,
                .radius = li.radius,
                .color = li.color,
                .falloff = li.falloff,
            });
}

void lightmap_shader::add_segment(Vector2 neighbor_offset, Vector2 endpoint_a, Vector2 endpoint_b)
{
    const auto off = neighbor_offset*chunk_size<Vector2>;
    endpoint_a += off;
    endpoint_b += off;

    auto seg = Vector4{endpoint_a.x(), endpoint_a.y(), endpoint_b.x(), endpoint_b.y()};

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
    add_colliders(neighbor_offset, c);
}

void lightmap_shader::add_colliders(Vector2 neighbor_offset, chunk& c)
{
    constexpr auto lo = Vector2{-2*(float)chunk_size_xy}, hi = Vector2{3*(float)chunk_size_xy};
    c.rtree()->Search(lo.data(), hi.data(), [&](object_id data, const chunk::RTree::Rect& r) {
        const auto x = std::bit_cast<collision_data>(data);
        if (!can_pass_through_mask(can_see_through_mask, (pass_mode)x.pass))
        {
            const auto min = Vector2{r.min()}, max = Vector2{r.max()};
            add_segment(neighbor_offset, {min.x(), max.y()}, {max.x(), max.y()}); // north
            add_segment(neighbor_offset, {max.x(), max.y()}, {max.x(), min.y()}); // east
            add_segment(neighbor_offset, {max.x(), min.y()}, {min.x(), min.y()}); // south
            add_segment(neighbor_offset, {min.x(), min.y()}, {min.x(), max.y()}); // west
        }
        return true;
    });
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
