#include "quads.hpp"
#include "depth.hpp"
#include "compat/iota.hpp"
#include "compat/map.hpp"
#include <mg/Functions.h>
#include <mg/Vector2.h>
#include <mg/Vector3.h>

namespace floormat::Quads {

static_assert(sizeof(vertex) == 36);

static_assert(sizeof(index_type) <= 4); // GL index types are <= 32-bit

indexes quad_indexes(usize N)
{
    using I = index_type;
    const auto b = N * vertexes_per_quad;
    return {                                        /* 3--1  1 */
        (I)(0+b), (I)(1+b), (I)(2+b),               /* | /  /| */
        (I)(2+b), (I)(1+b), (I)(3+b),               /* |/  / | */
    };                                              /* 2  2--0 */
}

quad floor_quad(const Vector3 center, const Vector2 size)
{
    float x = size.x()*.5f, y = size.y()*.5f;
    return {{
        { x + center.x(), -y + center.y(), center.z()},
        { x + center.x(),  y + center.y(), center.z()},
        {-x + center.x(), -y + center.y(), center.z()},
        {-x + center.x(),  y + center.y(), center.z()},
    }};
}

texcoords texcoords_at(Vector2ui pos_, Vector2ui size_, Vector2ui image_size_)
{
    auto pos = Vector2(pos_), size = Vector2(size_), image_size = Vector2(image_size_);
    auto offset = pos + Vector2(.5f), end = offset + size - Vector2(1);
    auto x0 = offset / image_size, x1 = end / image_size;
    return {{
        { x1.x(), 1.f - x1.y(), 0.f }, // bottom right
        { x1.x(), 1.f - x0.y(), 0.f }, // top right
        { x0.x(), 1.f - x1.y(), 0.f }, // bottom left
        { x0.x(), 1.f - x0.y(), 0.f }, // top left
    }};
}

// Vertex order: {0:BR, 1:TR, 2:BL, 3:TL}. A rotated sprite is stored 90° CCW, pixel (x, y) of a
// W×H sprite at atlas-local (y, W-1-x), so its pixels are rotated before upload. UV permutations,
// mapping each screen vertex to its atlas corner:
//   normal  = {0,1,2,3}
//   mirror  = {2,3,0,1}
//   rotated = {1,3,0,2}
//   both    = {0,2,1,3}
texcoords texcoords_at(Vector2ui pos_, Vector2ui size_, Vector2ui image_size_, bool mirror, bool rotated)
{
    auto pos = Vector2(pos_), size = Vector2(size_), image_size = Vector2(image_size_);
    auto offset = pos + Vector2(.5f), end = offset + size - Vector2(1);
    auto x0 = offset / image_size, x1 = end / image_size;

    const Vector3 corners[4] = {
        { x1.x(), 1.f - x1.y(), 0.f }, // 0: BR
        { x1.x(), 1.f - x0.y(), 0.f }, // 1: TR
        { x0.x(), 1.f - x1.y(), 0.f }, // 2: BL
        { x0.x(), 1.f - x0.y(), 0.f }, // 3: TL
    };

    constexpr struct {
        u8 a:2, b:2, c:2, d:2;
    } perm[4] = {
        {0, 1, 2, 3}, // normal
        {1, 3, 0, 2}, // rotated only
        {2, 3, 0, 1}, // mirrored only
        {0, 2, 1, 3}, // mirror + rotated
    };
    const auto p = perm[(unsigned)mirror << 1 | (unsigned)rotated];
    return {{ corners[p.a], corners[p.b], corners[p.c], corners[p.d] }};
}

template<bool LR_1, bool LR_2, bool LR_3, bool LR_4>
depths depth_quad(point L, point R, i32 depth_offset)
{
    const u32 LR[2] = {
        Depth::value_at(L, depth_offset),
        Depth::value_at(R, depth_offset),
    };

    return {
        LR[LR_1],
        LR[LR_2],
        LR[LR_3],
        LR[LR_4],
    };
}

template depths depth_quad<>(point, point, i32);
template depths depth_quad<0, 1, 0, 1>(point, point, i32);
template depths depth_quad<1, 0, 1, 0>(point, point, i32);
template depths depth_quad<0, 0, 1, 1>(point, point, i32);

vertexes make_vertexes(const quad& q, const texcoords& tc, const depths& d, Vector3 center)
{
    return map([&](u8 j) -> vertex { return { q[j] + center, tc[j], d[j], {} }; },
               iota_array<u8, vertexes_per_quad>);
}

vertexes make_vertexes(const quad& q, const texcoords& tc, u32 depth, Vector3 center)
{
    return map([&](u8 j) -> vertex { return { q[j] + center, tc[j], depth, {} }; },
               iota_array<u8, vertexes_per_quad>);
}

void set_lightmap_sample_point(vertexes& v, Vector2 point)
{
    for (auto& x : v)
        x.lightmap_sample_offset = Vector2s(Math::round(point - x.position.xy()));
}

void set_ambient_and_light_coefficient(vertexes& v, float ambient, float light_coefficient)
{
    const auto ambientʹ = Half{ambient}, light_coefficientʹ = Half{light_coefficient};
    for (auto& x : v)
    {
        x.ambient = ambientʹ;
        x.light_coefficient = light_coefficientʹ;
    }
}

} // namespace floormat::Quads
