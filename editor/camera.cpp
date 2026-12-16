#include "app.hpp"
#include "src/tile-constants.hpp"
#include "src/global-coords.hpp"
#include "src/point.inl"
#include "src/spatial-index.hpp"
#include "src/object.hpp"
#include "src/light.hpp"
#include "src/object-storage.inl"
#include "src/tile-bbox.hpp"
#include "src/world.hpp"
#include "shaders/shader.hpp"
#include "floormat/main.hpp"
#include "compat/enum-bitset.hpp"
#include "compat/borrowed-ptr.h"
#include "compat/timer.hpp"
#include <bit>
#include <mg/Range.h>
#include <mg/Functions.h>

namespace floormat {

void app::do_camera(const Ns& dt, const key_set& cmds, int mods)
{
    if (cmds[key_camera_reset])
    {
        reset_camera_offset();
        update_cursor_tile(cursor.pixel);
        if (!cursor.in_imgui)
            do_mouse_move(mods);
        return;
    }

    Vector2d dir{};

    if (cmds[key_camera_up])
        dir += Vector2d{0, -1};
    else if (cmds[key_camera_down])
        dir += Vector2d{0,  1};
    if (cmds[key_camera_left])
        dir += Vector2d{-1, 0};
    else if (cmds[key_camera_right])
        dir += Vector2d{1,  0};

    if (dir != Vector2d{})
    {
        auto& shader = M->shader();
        const auto sz = M->window_size();
        constexpr double screens_per_second = 0.75;

        const double pixels_per_second = sz.length() / screens_per_second;
        auto camera_offset = shader.camera_offset();
        const auto max_camera_offset = Vector2d(sz * 10);

        camera_offset -= dir.normalized() * (double)Time::to_seconds(dt) * pixels_per_second;
        camera_offset = Math::clamp(camera_offset, -max_camera_offset, max_camera_offset);
        shader.set_camera_offset(camera_offset);

        update_cursor_tile(cursor.pixel);
        if (!cursor.in_imgui)
            do_mouse_move(mods);
    }
}

void app::reset_camera_offset()
{
    M->shader().set_camera_offset(Vector2d(tile_shader::projectʹ(Vector3i{-chunk_size<Vector2i>/2, 0})/2));
    _z_level = 0;
    update_cursor_tile(cursor.pixel);
}

object_id app::get_object_colliding_with_cursor(bool virtual_objects)
{
    const auto chunks = M->drawn_chunks();

    auto& world = M->world();

    using rtree_type = std::decay_t<decltype(*world[{}].rtree())>;
    using rect_type = rtree_type::Rect;

    if (cursor.pixel)
    {
        const auto pt = tile_shader::pixel_to_point(*cursor.pixel, M->drawn_window_size(), M->drawn_camera_offset(), _z_level);

        for (auto ch : chunks)
        {
            if (ch.z != _z_level)
                continue;
            auto* cʹ = world.at(ch);
            if (!cʹ)
                continue;
            auto& c = *cʹ;
            c.ensure_passability();
            auto t0 = Vector2(pt - point{ch, {}, {}});
            auto t1 = t0+Vector2(1e-4f);
            object_id ret = 0;
            const auto pick = [&](u64 data, const rect_type& rect) {
                [[maybe_unused]] auto x = std::bit_cast<collision_data>(data);
                if (x.type == (u64)collision_type::geometry)
                    return true;
                const auto min = Vector2{rect.min()}, max = Vector2{rect.max()};
                if (t0 >= min && t0 < max)
                {
                    if (auto e_ = world.find_object(x.id);
                        e_ && Vector2ui(e_->bbox_size).product() != 0)
                    {
                        ret = x.id;
                        return false;
                    }
                }
                return true;
            };
            if (!virtual_objects)
                c.rtree()->Search(t0.data(), t1.data(), pick);
            else
            {
                c.hole_rtree()->Search(t0.data(), t1.data(), pick);
                if (!ret)
                    for (const light& L : c.objects().list<light>())
                    {
                        if (Vector2ui(L.bbox_size).product() == 0)
                            continue;
                        const auto [min, max] = scenery_tile(L.coord.local(), L.offset, L.bbox_offset, L.bbox_size);
                        const collision_data x{(u64)collision_type::object, (u64)L.pass & 3, L.id & collision_data_id_mask};
                        if (!pick(std::bit_cast<u64>(x), rect_type{Range2Di{min, max}}))
                            break;
                    }
            }
            if (ret)
                return ret;
        }
    }
    return 0;
}

void app::update_cursor_tile(const Optional<Vector2i>& pixel)
{
    cursor.pixel = pixel;
    // assert_invariant !!cursor.tile == !!cursor.subpixel;
    if (pixel)
    {
        const auto pt = M->pixel_to_point(*pixel, _z_level);
        cursor.tile = pt.coord();
        cursor.subpixel = pt.offset();
    }
    else
    {
        cursor.tile = NullOpt;
        cursor.subpixel = NullOpt;
    }
}

void app::center_camera_on(point pt)
{
    _z_level = pt.chunk3().z;
    const auto win = M->window_size();
    const auto target = win/2;
    const auto camera = target - tile_shader::point_to_pixelʹ(Vector3i(pt), win, {});
    M->shader().set_camera_offset(Vector2d(camera));
    update_cursor_tile(target);
}

void app::set_cursor_at(point pt)
{
    fm_assert(pt.chunk3().z == _z_level);
    update_cursor_tile(point_to_pixelʹ(pt));
}

Vector2 app::point_to_pixel(point pt)
{
    return tile_shader::point_to_pixel(Vector3i(pt), M->window_size(), M->shader().camera_offsetʹ());
}

Vector2i app::point_to_pixelʹ(point pt)
{
    return tile_shader::point_to_pixelʹ(Vector3i(pt), M->window_size(), M->shader().camera_offsetʹ());
}

} // namespace floormat
