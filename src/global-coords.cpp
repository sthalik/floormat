#include "global-coords.hpp"
#include "point.inl"
#include "compat/debug.hpp"
#include "compat/hash.hpp"
#include "compat/stl/algorithm/sort.hpp"
#include <array>

namespace floormat {

Debug& operator<<(Debug& dbg, const chunk_coords& c)
{
    return dbg << cat("chunk{", c.x, ",", c.y, "}");
}

Debug& operator<<(Debug& dbg, const chunk_coords_& c)
{
    if (c.z != 0)
        return dbg << cat("chunk{", c.x, ",", c.y, ",", c.z, "}");
    else
        return dbg << cat("chunk{", c.x, ",", c.y, "}");
}

usize chunk_coords_::hash() const noexcept
{
    i16 buf[3] = { x, y, (i16)z, };
    static_assert(sizeof buf == 6);
    return hash_buf(buf, sizeof buf);
}

usize global_coords::hash() const noexcept
{
    static_assert(sizeof *this == 8);
    return hash_buf(this, sizeof *this);
}

namespace {

static_assert(sizeof(decltype(local_coords::x))*8 == 8);
static_assert(sizeof(decltype(chunk_coords::x))*8 == 16);
static_assert(std::is_same_v<decltype(local_coords::x), decltype(local_coords::y)>);
static_assert(std::is_same_v<decltype(chunk_coords::x), decltype(chunk_coords::y)>);

static_assert(std::is_same_v<decltype(chunk_coords::x), decltype(chunk_coords::y)>);

static_assert(TILE_MAX_DIM <= (1u << 4));
using G = global_coords;
static_assert(u64(chunk_xy_max - chunk_xy_min + 1) * chunk_size_xy <= (G::point_bitmasks[1] >> G::point_shift_counts[1]) + 1);
static_assert(u64(chunk_z_count * tile_size_z) <= (G::point_bitmasks[2] >> G::point_shift_counts[2]) + 1);
static_assert((G::point_bitmasks[0] | G::point_bitmasks[1] | G::point_bitmasks[2]) == ~u64{0}
              && G::point_bitmasks[0] + G::point_bitmasks[1] + G::point_bitmasks[2] == ~u64{0});

static_assert(global_coords{(int)TILE_MAX_DIM-1, (int)TILE_MAX_DIM-1, 0}.chunk() == global_coords{}.chunk());
static_assert(global_coords{(int)TILE_MAX_DIM-1, (int)TILE_MAX_DIM, 0}.chunk() == chunk_coords{0, 1});
static_assert(global_coords{{1, 2}, {3, 4}, -1}.chunk3() == chunk_coords_{1, 2, -1} && global_coords{{1, 2}, {3, 4}, -1}.local() == local_coords{3, 4});

static_assert(global_coords{-123, 456, 1}.z() == 1);
static_assert(global_coords{-123, 511, 5}.chunk() ==
              chunk_coords{i16(floor_div<TILE_MAX_DIM>(-123)), i16(floor_div<TILE_MAX_DIM>(511))});

static_assert(chunk_coords_{(char)10, (char)20, (char)3} + Vector3i(1, 2, 3) == chunk_coords_{(char)11, (char)22, (char)6});
static_assert(chunk_coords_{(char)11, (char)22, (char)6} - Vector3i(1, 2, 3) == chunk_coords_{(char)10, (short)20, (short)3});

static_assert(chunk_coords_{(short)10, (short)20, (char)3} + Vector2i(1, 2) == chunk_coords_{(short)11, (short)22, (char)3});
static_assert(chunk_coords_{(short)11, (short)22, (char)3} - Vector2i(1, 2) == chunk_coords_{(short)10, (short)20, (char)3});

constexpr auto g1 = global_coords{{1, 2, 0}, {3, 0}};
constexpr auto g2 = global_coords{{1, 1, 0}, {3, TILE_MAX_DIM-1}};

static_assert(g1 - g2 == Vector2i(0, 1));
static_assert((g1 + Vector2i(0, -1)).chunk() == g2.chunk());
static_assert(g1 + Vector2i(0, -1) == g2);

constexpr bool test_comparison1()
{
    auto a = point{{2, 8, 2}, {0, 0}};
    auto b = point{{1, 1, 2}, {9, 1}};
    auto c = point{{1, 0, 2}, {1, 2}};
    auto d = point{{1, 9, 1}, {1, 9}};
    auto e = point{{3, 1, 2}, {0, 0}};
    auto f = point{{9, 8, 0}, {9, 9}};
    auto g = point{{1, 9, 1}, {9, 0}};

    const auto sorted = std::array{
        f, g, d, c, b, e, a,
    };
    auto array1 = std::array{
        a, b, c, d, e, f, g,
    };
    auto array2 = std::array {
        a, c, e, g, b, d, f,
    };

    std::sort(array1.begin(), array1.end());
    fm_assert(array1 == sorted);

    std::sort(array2.begin(), array2.end());
    fm_assert(array2 == sorted);

    return true;
}

static_assert(test_comparison1());

} // namespace

usize Hash::chunk_coord_hasher::operator()(chunk_coords_ coord) noexcept { return coord.hash(); }

} // namespace floormat
