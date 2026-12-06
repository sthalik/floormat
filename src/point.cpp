#include "point.inl"
#include "tile-constants.hpp"
#include "compat/debug.hpp"
#include <cr/StructuredBindings.h>

namespace floormat {

Debug& operator<<(Debug& dbg, const point& pt)
{
    auto c = Vector3i(pt.chunk3());
    auto t = Vector2i(pt.local());
    auto o = pt.offset();
    if (const auto z = (u32)pt.z_offset())
        return dbg << cat("point{{", c.x(), ",", c.y(), ",", c.z(), "},{", t.x(), ",", t.y(), "},{",
                          o.x(), ",", o.y(), "},", z, "}");
    else
        return dbg << cat("point{{", c.x(), ",", c.y(), ",", c.z(), "},{", t.x(), ",", t.y(), "},{",
                          o.x(), ",", o.y(), "}}");
}

point operator+(point pt, Vector2i delta) { return point::normalize_coords(pt, delta); }
point operator+(Vector2i delta, point pt) { return point::normalize_coords(pt, delta); }
point operator-(point pt, Vector2i delta) { return point::normalize_coords(pt, -delta); }
point operator-(Vector2i delta, point pt) { return point::normalize_coords(pt, -delta); }

point point::normalize_coords(global_coords coord, Vector2b cur, u8 z_offset, Vector2i new_off)
{
    fm_debug3_assert(z_offset < tile_size_z);
    const auto [tiles, r] = floor_divmod<tile_size_xy>(Vector2i(cur) + new_off + half_tile<Vector2i>);
    const auto c = coord + tiles;
    // r is in [0, tile_size_xy), so the offset is in range
    const auto offset = r - half_tile<Vector2i>;
    point ret;
    ret._bits = global_coords::pack_point(global_coords::unpack_point(c._bits) + Vector3i{offset, z_offset});
    return ret;
}

point point::normalize_coords(global_coords coord, Vector2b cur, Vector2i new_off)
{
    return normalize_coords(coord, cur, 0, new_off);
}

point point::normalize_coords(point pt, Vector2i delta)
{
    return normalize_coords(pt.coord(), pt.offset(), pt.z_offset(), delta);
}

point point::normalize_coords(point pt, Vector3i delta)
{
    return point{Vector3i(pt) + delta};
}


namespace {
namespace krap {

constexpr auto Ch = chunk_size<Vector2i>;

static_assert(point::distance_l1(
    point{{ 1,  2, 0}, {3, 4}, {31, 31}},
    point{{ 0,  0, 0}, {0, 0}, {31, 31}}
) == (u32)Math::abs((Vector2i(1, 2)*Ch + Vector2i{3, 4} * iTILE_SIZE2 + Vector2i{0, 0}).sum()));

static_assert(point::distance_l1(
    point{{ 0,  0, 0}, {0, 0}, {30, 30}},
    point{{ 1,  2, 0}, {3, 4}, {31, 31}}
) == (u32)Math::abs((Vector2i(1, 2)*Ch + Vector2i{3, 4} * iTILE_SIZE2 + Vector2i{1, 1}).sum()));

static_assert(point::distance_l1(
    point{{ 2,  3, 0}, {4, 5}, {31, 31}},
    point{{ 1,  2, 0}, {3, 4}, {30, 30}}
) == (u32)Math::abs((Vector2i(1, 1)*Ch + Vector2i{1, 1} * iTILE_SIZE2 + Vector2i{1, 1}).sum()));

static_assert(point::distance_l1(
    point{{ 1,  2, 0}, {3, 4}, {30, 30}},
    point{{ 2,  3, 0}, {4, 5}, {31, 31}}
) == (u32)Math::abs((Vector2i(1, 1)*Ch + Vector2i{1, 1} * iTILE_SIZE2 + Vector2i{1, 1}).sum()));

static_assert(point::distance_squared(
    point{{ 1,  2, 0}, {3, 4}, {30, 30}},
    point{{ 0,  0, 0}, {0, 0}, {31, 27}}
) == (u64)(Vector2i(1, 2)*Ch + Vector2i{3, 4} * iTILE_SIZE2 + Vector2i{-1, 3}).dot());

static_assert(point::distance_squared(
    point{{chunk_xy_min, chunk_xy_min, 0}, {}, {}},
    point{{chunk_xy_max, chunk_xy_max, 0}, {}, {}}
) == 2 * (u64)(chunk_xy_max - chunk_xy_min) * Ch.x() * (u64)(chunk_xy_max - chunk_xy_min) * Ch.x());

constexpr auto T = iTILE_SIZE2;
using V2 = Vector2i;
using P = point;

static_assert(P{{}, {}, {}}                  - P{{}, {}, {}}                      == V2{});
static_assert(P{{}, {}, {}}                  - P{{}, {1, 0}, {}}                  == T * V2{-1, 0}                                  );
static_assert(P{{}, {2, 3}, {}}              - P{{}, {4, 6}, {}}                  == T * V2{-2, -3}                                 );
static_assert(P{{}, {6, 4}, {}}              - P{{}, {2, 3}, {}}                  == T * V2{4, 1}                                   );
static_assert(P{{7, 8, 0}, {6, 4}, {}}       - P{{}, {2, 3}, {}}                  == T * V2{4, 1} + Ch * V2{7, 8}                   );
static_assert(P{{7, 8, 0}, {6, 4}, {}}       - P{{9, -11, 0}, {2, 3}, {}}         == T * V2{4, 1} + Ch * V2{-2, 19}                 );
static_assert(P{{7, 8, 1}, {6, 4}, {24, 16}} - P{{9, -11, 1}, {2, 3}, {-16, 24}}  == T * V2{4, 1} + Ch * V2{-2, 19} + V2{40, -8}    );

} // namespace krap
} // namespace

} // namespace floormat
