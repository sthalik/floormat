#include "app.hpp"
#include "src/point.inl"
#include "src/depth.hpp"
#include "src/world.hpp"
#include "src/anim.hpp"
#include "src/anim-atlas.hpp"
#include "src/chunk.hpp"
#include "src/critter.hpp"
#include "src/hole.hpp"
#include "src/light.hpp"
#include "src/quads.hpp"
#include "src/quads-gl.hpp"
#include "src/tile-image.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/spritebatch.hpp"
#include "shaders/shader.hpp"
#include "shaders/lightmap.hpp"
#include "shaders/texture-unit-cache.hpp"
#include "loader/loader.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/non-const.hpp"
#include "compat/variant.hpp"
#include <cr/ArrayViewStl.h>
#include <cr/Pair.h>
#include <cr/StridedArrayView.h>
#include <mg/Buffer.h>
#include <mg/Color.h>
#include <mg/DefaultFramebuffer.h>
#include <mg/Framebuffer.h>
#include <mg/Image.h>
#include <mg/ImageView.h>
#include <mg/Mesh.h>
#include <mg/PixelFormat.h>
#include <mg/Renderbuffer.h>
#include <mg/RenderbufferFormat.h>
#include <mg/Renderer.h>
#include <mg/Shader.h>
#include <mg/Texture.h>
#include <mg/TextureArray.h>
#include <mg/TextureFormat.h>

namespace floormat::Test {
namespace {

u32 value_at(point p)
{
    return Depth::value_at(p, 0);
}

void test_point()
{
    {
        constexpr auto my_chunk = chunk_size<int> * Vector3i{1, 2, 0};
        constexpr auto my_tile  = iTILE_SIZE * Vector3i{4, 5, 0};
        constexpr auto my_pixel = my_chunk + my_tile + Vector3i{6, 7, 0};

        constexpr auto a = point {{1, 2, 0}, {4, 5}, {6, 7}};
        const auto Va = value_at(a);
        fm_assert(Vector3i(a) == my_pixel);

        constexpr auto b = point {{1, 2, -1}, {4, 5}, {6, 7}};

        const auto Vb = value_at(b);
        fm_assert(Va > Vb);

        constexpr auto c = point {{1, 2, -1}, {4, 5}, {3, 10}};
        const auto Vc = value_at(c);
        fm_assert(Vc == Vb);
        fm_assert_equal(Vector3i{1  * chunk_size<int> + 4 * tile_size_xy + 3,
                                 2  * chunk_size<int> + 5 * tile_size_xy + 10,
                                -1  * tile_size_z},
                        Vector3i(c));

        constexpr auto d = point {{1, 2, 0}, {4, 5}, {6, 5}};
        const auto Vd = value_at(d);
        fm_assert(Vd < Va);
        fm_assert(Vd > Vb);

        constexpr auto e = point {{1, 2, -1}, {4, 5}, {6, 5}};
        const auto Ve = value_at(e);
        fm_assert(Ve < Vb);
    }

    {
        constexpr auto a = point {{1, 2, 0}, {1, 2}, {}};
        const auto Va = value_at(a);
        constexpr auto b = point {{2, 1, 0}, {2, 1}, {}};
        const auto Vb = value_at(b);
        fm_assert(Va == Vb);
        constexpr auto c = point {{2, 1, 0}, {2, 1}, {1, 0}};
        const auto Vc = value_at(c);
        fm_assert(Vc > Vb);
        fm_assert(Va < Vc);
        constexpr auto d = point {{2, 1, 0}, {1, 1}, {}};
        const auto Vd = value_at(d);
        fm_assert(Vd < Vc);
        constexpr auto e = point {{2, 1, 0}, {1, 1}, {1, 0}};
        const auto Ve = value_at(e);
        fm_assert(Ve > Vd);
        fm_assert(Ve < Vc);
    }
    {
        constexpr auto a = point{{11, 22, 0}, {4, 5}, {6, 7}};
        constexpr auto b = point{{22, 11, 0}, {4, 5}, {6, 7}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(b));
        constexpr auto c = point{{22, 11, 0}, {5, 4}, {6, 7}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(c));
        constexpr auto d = point{{11, 22, 0}, {4, 5}, {7, 6}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(d));
        constexpr auto e = point{{13, 20, 0}, {4, 5}, {6, 7}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(e));
        constexpr auto f = point{{13, 20, 0}, {2, 7}, {6, 7}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(f));
        constexpr auto g = point{{13, 20, 0}, {2, 7}, {8, 5}};
        fm_assert_equal(Depth::value_atʹ(a), Depth::value_atʹ(g));
    }

    {
        constexpr auto p = point{{7, -11, 3}, {5, 9}, {13, -17}};
        static_assert(Vector3i(p) == Vector3i{
            chunk_size<int> * 7 + tile_size_xy * 5 + 13,
            chunk_size<int> * -11 + tile_size_xy * 9 - 17,
            tile_size_z * 3,
        });
    }
}

void test_shader_program()
{
    texture_unit_cache tuc;
    tile_shader S{tuc};
    // the only place lightmap_shader's GLSL gets compiled outside the editor
    lightmap_shader L{tuc};
}

void test_tuc_stale_binding()
{
    texture_unit_cache tuc;

    auto make_tex = [] {
        auto tex = GL::Texture2D{};
        tex.setStorage(1, GL::TextureFormat::RGBA8, Vector2i{1, 1});
        return tex;
    };

    auto tex = make_tex();
    const auto unit = tuc.bind(tex);
    fm_assert_equal(1uz, tuc.stats().cache_miss);

    fm_assert_equal(unit, tuc.bind(tex));
    fm_assert_equal(1uz, tuc.stats().cache_hit);
    fm_assert_equal(1uz, tuc.stats().cache_miss);

    // the grow_texture pattern from sprite-atlas.cpp: move-assigning into the
    // same wrapper keeps the address and swaps the GL name
    tex = make_tex();
    fm_assert_equal(unit, tuc.bind(tex));
    fm_assert_equal(2uz, tuc.stats().cache_miss);
}

void test_tuc_rebinds_reused_texture_name()
{
    texture_unit_cache tuc;
    auto tex = GL::Texture2D{};
    tex.setStorage(1, GL::TextureFormat::RGBA8, Vector2i{1, 1});
    const auto unit = tuc.bind(tex);
    tex = GL::Texture2D{NoCreate};
    tex = GL::Texture2D{};
    tex.setStorage(1, GL::TextureFormat::RGBA8, Vector2i{1, 1});
    fm_assert_equal(unit, tuc.bind(tex));

    GLint active = 0, bound = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glActiveTexture((GLenum)active);
    fm_assert_equal(tex.id(), (GLuint)bound);
}

void test_shader_lightmap_binding()
{
    texture_unit_cache tuc;
    tile_shader S{tuc};
    GL::Texture2DArray atlas;
    atlas.setStorage(1, GL::TextureFormat::RGBA8, Vector3i{1});
    GL::Texture2D lightmap;
    lightmap.setStorage(1, GL::TextureFormat::RGBA8, Vector2i{1});
    GL::Mesh mesh;
    mesh.setCount(3);
    // A surfaceless EGL context has no default framebuffer to draw into.
    GL::Renderbuffer color;
    color.setStorage(GL::RenderbufferFormat::RGBA8, Vector2i{1});
    GL::Framebuffer framebuffer{{{}, Vector2i{1}}};
    framebuffer.attachRenderbuffer(GL::Framebuffer::ColorAttachment{0}, color).bind();

    const auto draw = [&](const GL::Texture2D* expected = nullptr) {
        GL::Texture2D::unbind(0);
        S.draw(atlas, mesh);

        GLint program = 0, unit = -1, active = 0, texture = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetUniformiv((GLuint)program, glGetUniformLocation((GLuint)program, "lightmap_sampler"), &unit);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glActiveTexture((GLenum)active);
        fm_assert(texture != 0);
        if (expected)
            fm_assert_equal(expected->id(), (GLuint)texture);
        fm_assert((GL::Texture2D::wrap((GLuint)texture).imageSize(0) > Vector2i{}).all());
        fm_assert(unit != S.sampler());
        fm_assert_equal((GLenum)GL_NO_ERROR, glGetError());
    };

    draw();
    const auto stats = tuc.stats();
    draw();
    fm_assert_equal(stats.cache_miss, tuc.stats().cache_miss);
    S.set_lightmap(&lightmap, {{}, Vector2{1}}, 0);
    draw(&lightmap);
    S.set_lightmap(nullptr, {}, 0);
    draw();
    tuc.invalidate();
    draw();
    GL::defaultFramebuffer.bind();
}

Image2D draw_lightmap(lightmap_shader& L, chunk& c, Vector2 light_pos)
{
    L.begin_occlusion();
    L.add_chunk({}, c);
    L.end_occlusion();
    L.bind();
    L.add_light({}, light_s{.center = light_pos, .dist = TILE_MAX_DIM, .color = Vector4ub{255},
                            .falloff = light_falloff::constant});
    L.finish();
    return L.accum_texture().image(0, Image2D{PixelFormat::RGBA8Unorm});
}

Color4ub texel_at(const Image2D& img, Vector2 pos)
{
    const auto rect = lightmap_shader::covered_world_rect({});
    const auto t = Vector2i((pos - rect.min()) * Vector2(img.size()) / rect.size());
    return img.pixels<Color4ub>()[(usize)t.y()][(usize)t.x()];
}

Pair<Color4ub, Color4ub> lit_behind_object(lightmap_shader& L, pass_mode pass)
{
    constexpr auto light_pos = Vector2(4, 8) * TILE_SIZE2, behind = Vector2(12, 8) * TILE_SIZE2,
                   north = Vector2(4, 0) * TILE_SIZE2;

    auto w = world();
    auto proto = scenery_proto(loader.scenery("table0"));
    proto.offset = {};
    proto.bbox_offset = {};
    proto.bbox_size = Vector2ub(tile_size_xy/2);
    proto.pass = pass;
    w.make_scenery(w.make_id(), {{0, 0, 0}, {8, 8}}, move(proto));

    const auto img = draw_lightmap(L, w[chunk_coords_{0, 0, 0}], light_pos);
    return { texel_at(img, behind), texel_at(img, north) };
}

void test_lightmap_object_shadows()
{
    GL::Renderer::disable(GL::Renderer::Feature::DepthTest);
    GL::Renderer::disable(GL::Renderer::Feature::FaceCulling);
    GL::Renderer::enable(GL::Renderer::Feature::Blending);

    texture_unit_cache tuc;
    lightmap_shader L{tuc};

    const auto [shadow, lit] = lit_behind_object(L, pass_mode::blocked);
    fm_assert_equal(Color4ub{255}, lit);
    fm_assert(shadow.r() < lit.r()/2);
    for (auto pass : { pass_mode::see_through, pass_mode::shoot_through, pass_mode::pass })
    {
        const auto [behind, north] = lit_behind_object(L, pass);
        fm_assert_equal(north, behind);
    }

    GL::Renderer::disable(GL::Renderer::Feature::Blending);
    GL::defaultFramebuffer.bind();
}

void add_wall_with_doorway(world& w)
{
    auto& c = w[chunk_coords_{0, 0, 0}];
    const auto wall = wall_image_proto{ loader.wall_atlas("concrete1"), 0 };
    for (auto x = 0u; x < TILE_MAX_DIM; x++)
        c.set_wall_north({x, 8u}, wall);
    auto proto = hole_proto{};
    proto.offset = {0, (i8)-half_tile<i32>};
    (void)w.make_object<hole>(w.make_id(), {{0, 0, 0}, {8, 8}}, move(proto));
}

void test_lightmap_wall_doorway()
{
    GL::Renderer::disable(GL::Renderer::Feature::DepthTest);
    GL::Renderer::disable(GL::Renderer::Feature::FaceCulling);
    GL::Renderer::enable(GL::Renderer::Feature::Blending);

    texture_unit_cache tuc;
    lightmap_shader L{tuc};

    auto w = world();
    add_wall_with_doorway(w);

    const auto img = draw_lightmap(L, w[chunk_coords_{0, 0, 0}], Vector2(8, 12) * TILE_SIZE2);
    const auto doorway = texel_at(img, Vector2(8, 6) * TILE_SIZE2), wall_shadow = texel_at(img, Vector2(4, 6) * TILE_SIZE2);
    fm_assert_equal(Color4ub{255}, doorway);
    fm_assert(wall_shadow.r() < doorway.r()/2);

    GL::Renderer::disable(GL::Renderer::Feature::Blending);
    GL::defaultFramebuffer.bind();
}

void test_lightmap_light_at_occluder_corner()
{
    GL::Renderer::disable(GL::Renderer::Feature::DepthTest);
    GL::Renderer::disable(GL::Renderer::Feature::FaceCulling);
    GL::Renderer::enable(GL::Renderer::Feature::Blending);

    texture_unit_cache tuc;
    lightmap_shader L{tuc};

    auto w = world();
    auto proto = scenery_proto(loader.scenery("table0"));
    proto.offset = {};
    proto.bbox_offset = {};
    proto.bbox_size = Vector2ub(tile_size_xy/2);
    proto.pass = pass_mode::blocked;
    // The light sits on a corner of the box. The two segments ending there cast no shadow, and lightmap.frag
    // zeroes the shadow of the other two because they face away from the light.
    const auto light_pos = Vector2(8, 8) * TILE_SIZE2 - Vector2(proto.bbox_size)/2;
    w.make_scenery(w.make_id(), {{0, 0, 0}, {8, 8}}, move(proto));
    const auto img = draw_lightmap(L, w[chunk_coords_{0, 0, 0}], light_pos);

    constexpr float range = TILE_MAX_DIM * tile_size_xy;
    const auto rect = lightmap_shader::covered_world_rect({});
    const auto texel_size = rect.size() / Vector2(img.size());
    const auto pixels = img.pixels<Color4ub>();
    for (auto j = 0u; j < (u32)img.size().y(); j++)
        for (auto i = 0u; i < (u32)img.size().x(); i++)
        {
            const auto offset_from_light = rect.min() + (Vector2(Vector2ui{i, j}) + Vector2{.5f}) * texel_size - light_pos;
            if (offset_from_light.length() < range - 2*texel_size.x())
                fm_assert_equal(Color4ub{255}, pixels[j][i]);
        }

    GL::Renderer::disable(GL::Renderer::Feature::Blending);
    GL::defaultFramebuffer.bind();
}

GL::Mesh make_chunk_floor(Vector2i win, Vector2i camera)
{
    const auto depth = Depth::value_atʹ(tile_shader::pixel_to_point(win/2, win, camera, 0));
    const auto ground = Quads::make_vertexes(
        Quads::floor_quad(Vector3{chunk_size<Vector2>/2 - half_tile<Vector2>, 0}, chunk_size<Vector2>), {}, depth);
    GL::Mesh mesh{GL::MeshPrimitive::Triangles};
    mesh.addVertexBuffer(GL::Buffer{ground}, 0, tile_shader::Position{}, tile_shader::TextureCoordinates{},
                         tile_shader::Depth{},
                         tile_shader::LightmapSampleOffset{tile_shader::LightmapSampleOffset::DataType::Short},
                         tile_shader::Ambient{tile_shader::Ambient::DataType::Half},
                         tile_shader::LightCoefficient{tile_shader::LightCoefficient::DataType::Half})
        .setIndexBuffer(GL::Buffer{Quads::quad_indexes(0)}, 0, Quads::index_gl_type)
        .setCount((i32)Quads::indexes_per_quad);
    return mesh;
}

Color4ub pixel_at(GL::Framebuffer& framebuffer, Vector2 world_xy, Vector2i camera)
{
    const auto win = framebuffer.viewport().size();
    const auto px = Vector2i(tile_shader::point_to_pixel(Vector3{world_xy, 0}, win, camera));
    fm_assert(px >= Vector2i{} && px < win);
    const auto rect = Range2Di::fromSize({px.x(), win.y() - 1 - px.y()}, Vector2i{1});
    return framebuffer.read(rect, Image2D{PixelFormat::RGBA8Unorm}).pixels<Color4ub>()[0][0];
}

void test_lightmap_window_sized_doorway(Vector2i win, float texels_per_pixel)
{
    GL::Renderer::disable(GL::Renderer::Feature::DepthTest);
    GL::Renderer::disable(GL::Renderer::Feature::FaceCulling);
    GL::Renderer::enable(GL::Renderer::Feature::Blending);

    constexpr auto camera = Vector2i{0, -512};
    texture_unit_cache tuc;
    lightmap_shader L{tuc};
    tile_shader S{tuc};

    auto w = world();
    add_wall_with_doorway(w);
    auto proto = light_proto{};
    proto.max_distance = TILE_MAX_DIM;
    proto.falloff = light_falloff::constant;
    (void)w.make_object<light>(w.make_id(), {{0, 0, 0}, {8, 12}}, move(proto));
    const chunk_coords_ visible_chunks[] = {{0, 0, 0}};
    L.render_window_sized_lightmap(w, visible_chunks, win, camera, 0, texels_per_pixel);

    GL::Texture2DArray atlas;
    const Color4ub white[] = {Color4ub{255}};
    atlas.setStorage(1, GL::TextureFormat::RGBA8, Vector3i{1})
         .setSubImage(0, {}, ImageView3D{PixelFormat::RGBA8Unorm, Vector3i{1}, white});
    auto mesh = make_chunk_floor(win, camera);

    GL::Renderbuffer color;
    color.setStorage(GL::RenderbufferFormat::RGBA8, win);
    GL::Framebuffer framebuffer{{{}, win}};
    framebuffer.attachRenderbuffer(GL::Framebuffer::ColorAttachment{0}, color)
               .clearColor(0, Color4{0, 0, 0, 1})
               .bind();
    S.set_scale(Vector2(win));
    S.set_camera_offset(Vector2d(camera));
    S.set_lightmap(&L.window_sized_accum_texture(), lightmap_shader::covered_window_rect(win), 0);
    S.draw(atlas, mesh);

    const auto doorway = pixel_at(framebuffer, Vector2(8, 6) * TILE_SIZE2, camera),
               wall_shadow = pixel_at(framebuffer, Vector2(4, 6) * TILE_SIZE2, camera);
    fm_assert_equal(Color4ub{255}, doorway);
    fm_assert(wall_shadow.r() < doorway.r()/2);

    GL::Renderer::disable(GL::Renderer::Feature::Blending);
    GL::defaultFramebuffer.bind();
}

Color4ub encoded_art(Color4ub art, Vector3 light, float gamma)
{
    const auto linear_art = Math::pow(Vector3(art.rgb()) / 255.f, tile_shader::art_gamma);
    const auto encoded = Math::pow(linear_art * light, 1 / gamma);
    return { Color3ub(Math::round(Math::min(encoded, 1.f) * 255.f)), art.a() };
}

void assert_colors_close(Color4ub expected, Color4ub actual, i32 tolerance)
{
    if (Math::abs(Vector4i(expected) - Vector4i(actual)).max() > tolerance)
        fm_assert_equal(expected, actual);
}

struct lit_scene
{
    static constexpr auto win = Vector2i{1024, 768}, camera = Vector2i{0, -512};
    static constexpr auto lamp_tile = Vector2i{8, 8};
    static constexpr auto lamp_pos = Vector2(lamp_tile) * TILE_SIZE2;
    static constexpr auto lamp_color = Color4ub{251, 131, 67, 197};
    static constexpr float lamp_range = 6.5f;

    texture_unit_cache tuc;
    lightmap_shader L{tuc};
    tile_shader S{tuc};
    GL::Renderbuffer color;
    GL::Framebuffer framebuffer{{{}, win}};

    lit_scene();
    ~lit_scene() noexcept;
    void draw_lightmap(light_falloff falloff);
    Color4ub pixel_at(Vector2 world_xy);
    static Vector3 linear_lamp_color();
};

lit_scene::lit_scene()
{
    GL::Renderer::disable(GL::Renderer::Feature::DepthTest);
    GL::Renderer::disable(GL::Renderer::Feature::FaceCulling);
    S.set_scale(Vector2(win));
    S.set_camera_offset(Vector2d(camera));
    color.setStorage(GL::RenderbufferFormat::RGBA8, win);
    framebuffer.attachRenderbuffer(GL::Framebuffer::ColorAttachment{0}, color).bind();
}

lit_scene::~lit_scene() noexcept { GL::defaultFramebuffer.bind(); }

void lit_scene::draw_lightmap(light_falloff falloff)
{
    auto w = world();
    auto proto = light_proto{};
    proto.max_distance = lamp_range;
    proto.falloff = falloff;
    proto.color = lamp_color;
    (void)w.make_object<light>(w.make_id(), {{0, 0, 0}, {lamp_tile.x(), lamp_tile.y()}}, move(proto));
    const chunk_coords_ visible_chunks[] = {{0, 0, 0}};
    GL::Renderer::enable(GL::Renderer::Feature::Blending);
    L.render_window_sized_lightmap(w, visible_chunks, win, camera, 0);
    GL::Renderer::disable(GL::Renderer::Feature::Blending);
    S.set_lightmap(&L.window_sized_accum_texture(), lightmap_shader::covered_window_rect(win), 0);
    framebuffer.bind();
}

Color4ub lit_scene::pixel_at(Vector2 world_xy) { return Test::pixel_at(framebuffer, world_xy, camera); }

Vector3 lit_scene::linear_lamp_color()
{
    return Math::pow(Vector3(lamp_color.rgb()) / 255.f, tile_shader::art_gamma) * ((float)lamp_color.a() / 255.f);
}

void test_gamma()
{
    constexpr float gammas[] = {1.8f, tile_shader::art_gamma, 2.6f};
    constexpr auto lamp_pos = lit_scene::lamp_pos;
    lit_scene s;
    GL::Texture2DArray atlas;
    atlas.setStorage(1, GL::TextureFormat::RGBA8, Vector3i{1});
    auto mesh = make_chunk_floor(s.win, s.camera);

    const auto draw = [&](Color4ub art) {
        const Color4ub texels[] = {art};
        atlas.setSubImage(0, {}, ImageView3D{PixelFormat::RGBA8Unorm, Vector3i{1}, texels});
        s.S.draw(atlas, mesh);
    };

    for (auto gamma : gammas)
    {
        s.S.set_gamma(gamma);
        for (auto i = 0u; i < 256; i++)
        {
            const auto art = Color4ub{(u8)i, u8(255 - i), u8(i * 7), 255};
            draw(art);
            const auto pixel = s.pixel_at(lamp_pos);
            if (gamma == tile_shader::art_gamma)
                fm_assert_equal(art, pixel);
            else
                assert_colors_close(encoded_art(art, Vector3{1}, gamma), pixel, 1);
        }
    }

    constexpr auto art = Color4ub{199, 127, 61, 255};
    for (auto falloff : { light_falloff::linear, light_falloff::constant, light_falloff::quadratic })
    {
        s.draw_lightmap(falloff);
        for (auto gamma : gammas)
        {
            s.S.set_gamma(gamma);
            draw(art);
            for (float t : { .13f, .37f, .61f, .83f })
            {
                const auto intensity = falloff == light_falloff::constant ? 1
                                     : falloff == light_falloff::linear ? 1 - t : (1 - t) * (1 - t);
                const auto pixel = s.pixel_at(lamp_pos - Vector2{t * s.lamp_range * tile_size_xy, 0});
                assert_colors_close(encoded_art(art, s.linear_lamp_color() * intensity, gamma), pixel, 2);
            }
        }
    }
}

void test_ambient_and_light_coefficient()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    constexpr auto scenery_tile = Vector2i{7, 8}, critter_tile = Vector2i{8, 6};
    lit_scene s;
    s.draw_lightmap(light_falloff::constant);
    s.S.set_gamma(1.8f);

    // The placeholder sprite is solid magenta.
    constexpr auto art = Color4ub{255, 0, 255, 255};
    const auto static_atlas = loader.make_placeholder_anim_atlas("ambient-test-static", {});
    const auto animated_atlas = loader.make_placeholder_anim_atlas("ambient-test-animated", {.fps = 24});
    non_const(static_atlas->info()).light_coefficient = 4;

    auto w = world();
    scenery_proto sp;
    sp.atlas = static_atlas;
    sp.pass = pass_mode::pass;
    sp.subtype = generic_scenery_proto{};
    const auto scenery = w.make_scenery(w.make_id(), {ch, {scenery_tile.x(), scenery_tile.y()}}, move(sp));
    critter_proto cp;
    cp.atlas = animated_atlas;
    cp.pass = pass_mode::pass;
    cp.light_coefficient = .375f;
    const auto C = w.make_object<critter>(w.make_id(), {ch, {critter_tile.x(), critter_tile.y()}}, move(cp));
    fm_assert(!scenery->is_dynamic() && C->is_dynamic());
    fm_assert_equal(4.f, scenery->light_coefficient);
    fm_assert_equal(.375f, C->light_coefficient);

    for (float ambient : { 0.f, .2f })
    {
        for (const auto& atlas : { static_atlas, animated_atlas })
            non_const(atlas->info()).ambient = ambient;
        w[ch].mark_scenery_modified();
        for (float light_coefficient : { 4.f, 0.f, .25f, 1.f, max_light_coefficient })
        {
            scenery->set_light_coefficient(light_coefficient);
            C->set_light_coefficient(light_coefficient);
            SpriteBatch sb;
            w[ch].ensure_scenery_mesh(sb, false);
            s.framebuffer.clearColor(0, Color4{0, 1, 0, 1});
            sb.draw(s.S);
            const auto light = Vector3{ambient} + s.linear_lamp_color() * light_coefficient;
            const auto expected = encoded_art(art, light, 1.8f);
            for (auto tile : { scenery_tile, critter_tile })
                assert_colors_close(expected, s.pixel_at(Vector2(tile) * TILE_SIZE2), 2);
        }
    }
}

void test_tuc_eviction()
{
    texture_unit_cache tuc;
    constexpr int N = 400;
    fm_assert(GL::Shader::maxTextureImageUnits(GL::Shader::Type::Fragment) < N);
    GL::Texture2D tex[N];
    for (auto& t : tex)
        t.setStorage(1, GL::TextureFormat::RGBA8, Vector2i{1, 1});
    for (int round = 0; round < 3; round++)
        for (int j = 0; j < N; j++)
        {
            auto& t = tex[(j * 7 + round) % N];
            const auto u = tuc.bind(t);
            fm_assert(u > 0);
            fm_assert_equal(u, tuc.bind(t));
        }
    fm_assert(tuc.stats().cache_miss > (usize)N);
    fm_assert(tuc.stats().cache_hit >= 3*(usize)N);
}
} // namespace

void test_shader()
{
    test_point();
    test_shader_program();
    test_shader_lightmap_binding();
    test_tuc_stale_binding();
    test_tuc_rebinds_reused_texture_name();
    test_tuc_eviction();
    test_lightmap_object_shadows();
    test_lightmap_wall_doorway();
    test_lightmap_light_at_occluder_corner();
    for (auto texels_per_pixel : {.25f, .5f, .7f, 1.f, 2.f, 4.f})
        test_lightmap_window_sized_doorway({1024, 768}, texels_per_pixel);
    // With its margins, this window's lightmap would be wider than GL::Texture2D::maxSize().
    test_lightmap_window_sized_doorway({GL::Texture2D::maxSize().x(), 768}, 1);
    test_gamma();
    test_ambient_and_light_coefficient();
}

} // namespace floormat::Test
