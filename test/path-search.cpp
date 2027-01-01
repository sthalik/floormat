#include "app.hpp"
#include "compat/assert.hpp"
#include "compat/function-view.hpp"
#include "compat/pairwise.hpp"
#include "compat/variant.hpp"
#include "loader/loader.hpp"
#include "loader/wall-cell.hpp"
#include "loader/scenery-cell.hpp"
#include "src/world.hpp"
#include "src/scenery-proto.hpp"
#include "src/search.hpp"
#include "src/search-astar.hpp"
#include "src/search-result.hpp"
#include "src/grid-pass.hpp"
#include "src/sweep-aabb.hpp"
#include "src/raycast-line.hpp"
#include "src/chunk.hpp"
#include "src/point.inl"
#include <cr/GrowableArray.h>
#include <mg/Functions.h>
#include <mg/Range.h>

namespace floormat {

using namespace floormat::Search;

namespace {

constexpr int div_factor = 4;
constexpr auto div_size = iTILE_SIZE2 / div_factor;
constexpr auto min_size = Vector2ui(div_size);

constexpr Range2Di get_value(Vector2i sz, Vector2ui div, rotation r)
{
    const int offset_W = iTILE_SIZE2.x()/(int)div.x(), offset_N = iTILE_SIZE2.y()/(int)div.y();

    const auto rʹ = (u8)r;
    [[assume(rʹ <= (u8)rotation_COUNT)]];

    switch (rʹ)
    {
    case (u8)rotation::N: {
        auto min_N = Vector2i(-sz.x()/2,                        -offset_N - sz.y()/2            );
        auto max_N = Vector2i(min_N.x() + sz.x(),               sz.y() - sz.y()/2               );
        return {min_N, max_N};
    }
    case (u8)rotation::S: {
        auto min_S = Vector2i(-sz.x()/2,                        -sz.y()                         );
        auto max_S = Vector2i(min_S.x() + sz.x(),               offset_N + sz.y() - sz.y()/2    );
        return {min_S, max_S};
    }
    case (u8)rotation::W: {
        auto min_W = Vector2i(-offset_W - sz.x()/2,             -sz.y()/2                       );
        auto max_W = Vector2i(sz.x() - sz.x()/2,                min_W.y() + sz.y()              );
        return {min_W, max_W};
    }
    case (u8)rotation::E: {
        auto min_E = Vector2i(-sz.x()/2,                        -sz.y()/2                       );
        auto max_E = Vector2i(offset_W + sz.x() - sz.x()/2,     min_E.y() + sz.y()              );
        return {min_E, max_E};
    }
    case (u8)rotation_COUNT: {
        auto min_C = Vector2i(-sz.x()/2,                        -sz.y()/2                       );
        auto max_C = min_C + Vector2i(sz);
        return {min_C, max_C};
    }
    default:
        fm_abort("wrong 4-way rotation enum '%d'", (int)r);
    }
}

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4189)
#endif

constexpr bool test_offsets()
{
    constexpr auto sz = Vector2i(min_size);
    constexpr Vector2i shift = Vector2i(0, 0) * iTILE_SIZE2 + Vector2i(0, 0);

    [[maybe_unused]] constexpr auto N = get_value(sz, {1,1}, rotation::N);
    [[maybe_unused]] constexpr auto min_N = N.min() + shift, max_N = N.max() + shift;
    [[maybe_unused]] constexpr auto N_min_x = min_N.x(), N_min_y = min_N.y();
    [[maybe_unused]] constexpr auto N_max_x = max_N.x(), N_max_y = max_N.y();

    [[maybe_unused]] constexpr auto E = get_value(sz, {1,1}, rotation::E);
    [[maybe_unused]] constexpr auto min_E = E.min() + shift, max_E = E.max() + shift;
    [[maybe_unused]] constexpr auto E_min_x = min_E.x(), E_min_y = min_E.y();
    [[maybe_unused]] constexpr auto E_max_x = max_E.x(), E_max_y = max_E.y();

    [[maybe_unused]] constexpr auto S = get_value(sz, {1,1}, rotation::S);
    [[maybe_unused]] constexpr auto min_S = S.min() + shift, max_S = S.max() + shift;
    [[maybe_unused]] constexpr auto S_min_x = min_S.x(), S_min_y = min_S.y();
    [[maybe_unused]] constexpr auto S_max_x = max_S.x(), S_max_y = max_S.y();

    [[maybe_unused]] constexpr auto W = get_value(sz, {1,1}, rotation::W);
    [[maybe_unused]] constexpr auto min_W = W.min() + shift, max_W = W.max() + shift;
    [[maybe_unused]] constexpr auto W_min_x = min_W.x(), W_min_y = min_W.y();
    [[maybe_unused]] constexpr auto W_max_x = max_W.x(), W_max_y = max_W.y();

    return true;
}

#ifdef _MSC_VER
#pragma warning(pop)
#endif

constexpr bool test_offsets2()
{
    using enum rotation;
    constexpr auto tile_start = -half_tile<Vector2i>;
    constexpr auto sz = Vector2i(8, 16);

    {
        constexpr auto bb = get_value(sz, Vector2ui(div_factor), N);
        constexpr auto min = tile_start + bb.min(), max = tile_start + Vector2i(bb.max());
        static_assert(min.x() == -32 - sz.x()/2);
        static_assert(max.x() == -32 + sz.x()/2);
        static_assert(min.y() == -48 - sz.y()/2);
        static_assert(max.y() == -32 + sz.y()/2);
    }
    {
        constexpr auto bb = get_value(sz, Vector2ui(div_factor), W);
        constexpr auto min = tile_start + bb.min(), max = tile_start + bb.max();
        static_assert(min.x() == -32 - 16 - sz.x()/2);
        static_assert(max.x() == -32 + sz.x()/2);
        static_assert(min.y() == -32 - sz.y()/2);
        static_assert(max.y() == -32 + sz.y()/2);
    }

    return true;
}

struct neighbors final
{
    std::array<global_coords, 5> data;
    u8 size = 0;
};

auto neighbor_tile_bbox(Vector2i coord, Vector2i own_size, Vector2ui div, rotation r) -> Range2D
{
    own_size = Math::max(own_size, Vector2i(min_size));
    const auto shift = coord * iTILE_SIZE2;
    return Range2D{get_value(own_size, div, r).translated(shift)};
}

auto neighbor_tiles(world& w, global_coords coord, Vector2i size, const pred& p) -> neighbors
{
    auto ch = chunk_coords_{ coord.chunk(), coord.z() };
    auto pos = Vector2i(coord.local());
    size = Math::max(size, div_size);

    neighbors ns;

    using enum rotation;
    constexpr struct {
        Vector2i off;
        rotation r = {};
    } nbs[] = {
        { {  0, -1 }, N },
        { {  1,  0 }, E },
        { {  0,  1 }, S },
        { { -1,  0 }, W },
    };

    for (auto [off, r] : nbs)
    {
        auto range = neighbor_tile_bbox(pos, size, { 1, 1 }, r);
        if (Search::is_passable(w, ch, range, p))
            ns.data[ns.size++] = { coord + off, {} };
    }

    return ns;
}

void test_bbox()
{
    static constexpr auto is_passable_1 = [](chunk& c, Range2D bb) {
        return Search::is_passable_1(c, bb.min(), bb.max());
    };

    static constexpr auto is_passable = [](world& w, chunk_coords_ ch, Range2D bb) {
        return Search::is_passable(w, ch, bb);
    };

    static constexpr auto bbox = [](Vector2i coord, rotation r) {
        return neighbor_tile_bbox(coord, {}, { 1, 1 }, r);
    };

    constexpr auto neighbors = [](world& w, chunk_coords_ ch, Vector2i pos) {
        return neighbor_tiles(w, { ch, pos }, {}, never_continue);
    };

    const auto wall = loader.invalid_wall_atlas().atlas;
    const auto table  = loader.scenery("table1");

    {
        constexpr auto coord1 = chunk_coords_{10, 11, 0},
                       coord2 = chunk_coords_{10, 12, 0};
        constexpr auto _15 = TILE_MAX_DIM-1;
        using enum rotation;
        {
            auto w = world();
            [[maybe_unused]] auto& c12 = w[coord2];
            [[maybe_unused]] auto& c11 = w[coord1];
            c12.set_wall_north({0, 0}, { wall, 0});

            fm_assert( !is_passable_1(c12, bbox({}, N)) );
            fm_assert(  is_passable_1(c12, bbox({}, E)) );
            //fm_assert(  is_passable_1(c12, bbox({}, S)) );
            fm_assert(  is_passable_1(c12, bbox({}, W)) );

            fm_assert(  is_passable(w, coord1, bbox({0, _15}, N)) );
            fm_assert(  is_passable(w, coord1, bbox({0, _15}, E)) );
            fm_assert( !is_passable(w, coord1, bbox({0, _15}, S)) );
            fm_assert(  is_passable(w, coord1, bbox({0, _15}, W)) );
        }
    }
    {
        using enum rotation;
        constexpr auto C = rotation_COUNT;
        constexpr auto ch = chunk_coords_{21, 22, 0};

        auto w = world();
        auto& c = w[ch];

        c.set_wall_north({8, 7}, { wall,0});
        c.set_wall_north({8, 9}, { wall,0});
        fm_assert(  is_passable_1(c, bbox({8, 6}, N)) );
        fm_assert( !is_passable_1(c, bbox({8, 6}, S)) );
        fm_assert( !is_passable_1(c, bbox({8, 7}, N)) );

        fm_assert(  is_passable_1(c, bbox({8, 8}, N)) );
        fm_assert(  is_passable_1(c, bbox({8, 8}, E)) );
        fm_assert( !is_passable_1(c, bbox({8, 8}, S)) );
        fm_assert(  is_passable_1(c, bbox({8, 8}, W)) );

        fm_assert(neighbors(w, ch, {8, 8}).size == 3);

        c.set_wall_north({8, 8}, { wall,0});
        c.mark_passability_modified();
        fm_assert(  is_passable_1(c, bbox({8, 8}, C)) );
        fm_assert( !is_passable_1(c, bbox({8, 7}, S)) );

        fm_assert( !is_passable_1(c, bbox({8, 8}, N)) );
        fm_assert(  is_passable_1(c, bbox({8, 8}, E)) );
        fm_assert( !is_passable_1(c, bbox({8, 8}, S)) );
        fm_assert(  is_passable_1(c, bbox({8, 8}, W)) );

        fm_assert(neighbors(w, ch, {8, 8}).size == 2);
    }
    {
        using enum rotation;
        constexpr auto ch = chunk_coords_{0, 0, 0};
        auto w = world();
        auto& c = Test::make_test_chunk(w, ch);

        constexpr auto is_passable_NESW = [](chunk& c, Vector2i coord, std::array<bool, 4> dirs)
        {
            fm_assert(is_passable_1(c, bbox(coord, N)) == dirs[0]);
            fm_assert(is_passable_1(c, bbox(coord, E)) == dirs[1]);
            //fm_assert(is_passable_1(c, bbox(coord, S)) == dirs[2]);
            fm_assert(is_passable_1(c, bbox(coord, W)) == dirs[3]);
        };

        is_passable_NESW(c, {8, 8}, { false, false, false, false });
        is_passable_NESW(c, {8, 9}, { false, true,  true,  true  });
        is_passable_NESW(c, {2, 4}, { true,  false, true,  true  });
        is_passable_NESW(c, {4, 4}, { true,  true,  true,  false });

        fm_assert(neighbors(w, ch, {8, 8}).size == 0);
        //fm_assert(neighbors(w, ch, {8, 9}).size == 3);
        fm_assert(neighbors(w, ch, {8, 9}).size >= 2);
        fm_assert(neighbors(w, ch, {2, 4}).size == 3);
        fm_assert(neighbors(w, ch, {4, 4}).size == 3);
    }

    fm_assert(test_offsets2());
    fm_assert(test_offsets());

#if 0
    {
        constexpr auto ch = chunk_coords_{};
        auto w = world();
        auto& c = w[ch];
        constexpr usize K = 8;
        const auto wall = tile_image_proto{metal2, 0};
        c.set_wall_north({0,   0  }, wall);
        c.set_wall_west({0,   0  }, wall);
        c.set_wall_north({K,   K  }, { metal2, 0 });
        c.set_wall_west({K,   K  }, { metal2, 0 });
        c.set_wall_north({K,   K+1}, { metal2, 0 });
        c.set_wall_west({K+1, K  }, { metal2, 0 });

        Search search;
        search.ensure_allocated({}, {});
        search.fill_cache_(w, {0, 0, 0}, {}, {});

        constexpr auto check_N = [&](Search& search, chunk_coords ch, local_coords tile, Vector2i subdiv) {
            auto c = search.cache_chunk_index(ch);
            auto t = search.cache_tile_index(tile, subdiv);
            return search.cache.array[c].can_go_north[t];
        };
        constexpr auto check_W = [&](Search& search, chunk_coords ch, local_coords tile, Vector2i subdiv) {
            auto c = search.cache_chunk_index(ch);
            auto t = search.cache_tile_index(tile, subdiv);
            return search.cache.array[c].can_go_west[t];
        };

        static_assert(div == 4);
        constexpr Vector2i s00 = {0,0}, s01 = {0,2}, s10 = {2,0}, s11 = {2,2}, s22 = {3,3};

        fm_assert( !check_N(search, {}, {  0,   0}, s10 ));
        fm_assert( !check_W(search, {}, {  0,   0}, s01 ));
        fm_assert(  check_N(search, {}, {  0,   1}, s10 ));
        fm_assert(  check_W(search, {}, {  1,   0}, s01 ));

        fm_assert( !check_N(search, {}, {  0,   1}, s00 ));
        fm_assert( !check_W(search, {}, {  1,   0}, s00 ));

        fm_assert(  check_W(search, {}, {K-1, K  }, s01 ));
        fm_assert(  check_N(search, {}, {K-1, K  }, s10 ));
        fm_assert(  check_W(search, {}, {K,   K-1}, s01 ));
        fm_assert(  check_N(search, {}, {K,   K-1}, s10 ));

        fm_assert(  check_W(search, {}, {K-1, K  }, s22 ));
        fm_assert(  check_N(search, {}, {K-1, K  }, s22 ));
        fm_assert(  check_W(search, {}, {K,   K-1}, s22 ));
        fm_assert(  check_N(search, {}, {K,   K-1}, s22 ));

        fm_assert( !check_N(search, {}, {K,   K  }, s10 ));
        fm_assert( !check_W(search, {}, {K,   K  }, s01 ));
        fm_assert(  check_N(search, {}, {K,   K  }, s11 ));
        fm_assert(  check_W(search, {}, {K,   K  }, s11 ));

        fm_assert( !check_W(search, {}, {K+1, K  }, s01 ));
        fm_assert(  check_N(search, {}, {K+1, K  }, s10 ));
        fm_assert( !check_N(search, {}, {K,   K+1}, s10 ));
        fm_assert(  check_W(search, {}, {K,   K+1}, s01 ));
        fm_assert(  check_N(search, {}, {K+2, K  }, s10 ));
        fm_assert(  check_W(search, {}, {K+2, K  }, s01 ));
        fm_assert(  check_N(search, {}, {K,   K+2}, s10 ));
        fm_assert(  check_W(search, {}, {K,   K+2}, s01 ));

        fm_assert(  check_N(search, {}, {K+1, K+2  }, s00 ));
        fm_assert(  check_N(search, {}, {K+1, K+2  }, s10 ));
        fm_assert(  check_W(search, {}, {K+1, K+2  }, s00 ));

        fm_assert(  check_N(search, {}, {K+2, K+2  }, s00 ));
        fm_assert(  check_W(search, {}, {K+2, K+2  }, s00 ));
    }
#endif
}

constexpr auto pull_ch = chunk_coords_{0, 0, 0};
constexpr auto pull_bbox = Vector2ui{32};
constexpr u32 pull_max_dist = 4096;

world make_pull_world()
{
    auto w = world();
    for (i16 j = -1; j <= 1; j++)
        for (i16 i = -1; i <= 1; i++)
            (void)w[chunk_coords_{i, j, 0}];
    return w;
}

void add_pillar(world& w, local_coords tile, Vector2ub size, Vector2b offset = {})
{
    scenery_proto p;
    p.atlas       = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype     = generic_scenery_proto{};
    p.bbox_size   = size;
    p.bbox_offset = offset;
    p.pass        = pass_mode::blocked;
    w.make_scenery(w.make_id(), {pull_ch, tile}, move(p));
}

bool is_segment_clear(world& w, point a, point b, Vector2ui size)
{
    const auto ch = a.chunk3();
    const auto origin = point{ch, {}, {}};
    const auto line = Raycast::bresenham_line{a - origin, b - origin};
    return !find_swept_collider(w, ch, line, 0, line.steps(), size, never_continue).has_collider;
}

// Every segment is swept without a pool, so against the R-tree everywhere.
void check_pulled(world& w, const path_search_result& res, Vector2ui size, astar::string_pull_result st)
{
    const auto raw = res.path();
    const auto sp = res.smoothings();
    fm_assert(st && sp.size() >= 2);
    fm_assert(st.corners_added + 2 >= sp.size() && st.los_checks >= st.corners_added);
    fm_assert(sp.front().pt == raw.front() && sp.front().raw_index == 0);
    fm_assert(sp.back().pt == raw.back() && sp.back().raw_index == raw.size() - 1);
    float raw_len = 0, sp_len = 0;
    for (const auto& [a, b] : pairwise(raw))
        raw_len += Vector2(b - a).length();
    for (const auto& [a, b] : pairwise(sp))
    {
        fm_assert(a.raw_index <= b.raw_index);
        fm_assert(is_segment_clear(w, a.pt, b.pt, size));
        sp_len += Vector2(b.pt - a.pt).length();
    }
    fm_assert(sp_len <= raw_len + 1e-3f);
}

path_search_result pull(astar& A, world& w, point from, point to)
{
    auto res = A.Dijkstra(w, from, to, pull_max_dist, pull_bbox, never_continue);
    fm_assert(res.is_found());
    check_pulled(w, res, pull_bbox, A.string_pull(w, res, pull_bbox, never_continue));
    return res;
}

void test_string_pull_open()
{
    auto A = astar{};
    auto w = make_pull_world();
    const auto res = pull(A, w, point{pull_ch, {2, 2}, {3, -5}}, point{pull_ch, {9, 5}, {7, 2}});
    fm_assert(res.smoothings().size() == 2);
}

void test_string_pull_pillar()
{
    auto A = astar{};
    auto w = make_pull_world();
    constexpr auto tile = local_coords{7, 6};
    constexpr auto size = Vector2ub{40, 40};
    add_pillar(w, tile, size);
    w[pull_ch].mark_modified();

    const auto res = pull(A, w, point{pull_ch, {2, 6}, {}}, point{pull_ch, {12, 6}, {}});
    const auto sp = res.smoothings();
    fm_assert(sp.size() == 4);
    const auto origin = point{pull_ch, {}, {}};
    const auto center = Vector2i(tile) * iTILE_SIZE2;
    const auto lo = center - Vector2i(Vector2ui(size)/2u + pull_bbox/2u), hi = center + Vector2i(Vector2ui(size)/2u + pull_bbox/2u);
    const auto c1 = sp[1].pt - origin, c2 = sp[2].pt - origin;
    fm_assert(c1.y() == c2.y() && (c1.y() == lo.y() || c1.y() == hi.y()));
    fm_assert(c1.x() == lo.x() && c2.x() == hi.x());
}

// Walls are one rect per tile. Starting 2 px off the face, the first line that misses the end
// corner crosses all of them, and a corner from the nearest one would be a seam.
void test_string_pull_wall()
{
    auto A = astar{};
    auto w = make_pull_world();
    const auto wall = wall_image_proto{loader.invalid_wall_atlas().atlas, 0};
    for (u8 x = 4; x <= 9; x++)
        w[pull_ch].set_wall_north({x, 6}, wall);
    w[pull_ch].mark_modified();

    const auto origin = point{pull_ch, {}, {}};
    const auto end = Vector2i{9, 6} * iTILE_SIZE2 + Vector2i{half_tile<int>, -half_tile<int>} + Vector2i(pull_bbox/2u);
    const auto res = pull(A, w, origin + Vector2i{230, end.y() + 2}, origin + Vector2i{660, 300});
    const auto sp = res.smoothings();
    fm_assert(sp.size() == 3);
    fm_assert(sp[1].pt - origin == end);
}

// A raw segment that isn't a run of steps is one step, so the triangle Han takes as clear can
// hold a small rect. It doesn't block the line to the goal, only the one to r1's corner.
void test_string_pull_hidden_corner()
{
    auto w = make_pull_world();
    constexpr auto size = Vector2ui{16};
    constexpr auto r1 = Vector2i{400, 400}, r2 = Vector2i{320, 462};
    constexpr auto r1_size = Vector2ub{40, 40}, r2_size = Vector2ub{8, 8};
    add_pillar(w, {6, 6}, r1_size, Vector2b(r1 - Vector2i{6, 6} * iTILE_SIZE2));
    add_pillar(w, {5, 7}, r2_size, Vector2b(r2 - Vector2i{5, 7} * iTILE_SIZE2));
    w[pull_ch].mark_modified();

    const auto origin = point{pull_ch, {}, {}};
    path_search_result res;
    res.set_div_size(16);
    for (auto px : { Vector2i{200, 500}, Vector2i{600, 500}, Vector2i{600, 300} })
        arrayAppend(res.raw_path(), origin + px);
    auto A = astar{};
    check_pulled(w, res, size, A.string_pull(w, res, size, never_continue));

    const auto& sp = res.smoothings();
    fm_assert(sp.size() == 4);
    fm_assert(sp[1].pt - origin == r2 + Vector2i(Vector2ui(r2_size)/2u + size/2u));
    fm_assert(sp[2].pt - origin == r1 + Vector2i(Vector2ui(r1_size)/2u + size/2u));
}

// The path dips past the pillar's corner, so the line to the next step clips it and the corner is
// added. The goal's line passes 3 px above it, so the turn there flips and the corner goes again.
void test_string_pull_truncate()
{
    auto w = make_pull_world();
    constexpr auto size = Vector2ui{16};
    add_pillar(w, {7, 9}, {84, 84}, {14, -14});
    w[pull_ch].mark_modified();

    const auto origin = point{pull_ch, {}, {}};
    path_search_result res;
    res.set_div_size(16);
    for (auto px : { Vector2i{416, 492}, Vector2i{512, 492}, Vector2i{544, 524}, Vector2i{812, 562} })
        arrayAppend(res.raw_path(), origin + px);
    auto A = astar{};
    const auto st = A.string_pull(w, res, size, never_continue);
    check_pulled(w, res, size, st);
    fm_assert(res.smoothings().size() == 2 && st.corners_added >= 1);
}

// Only pixel rounding clears the line to mid past the pillar. The line to the far corner of the
// side it passes rounds into the pillar, and the near corner lies across the line to mid.
void test_string_pull_last_visible()
{
    auto w = make_pull_world();
    constexpr auto size = Vector2ui{16};
    constexpr auto from = Vector2i{200, 400}, mid = from + Vector2i{400, 20}, to = from + Vector2i{500, -100};
    constexpr auto pillar = from + Vector2i{119, -31};
    add_pillar(w, {5, 6}, {2, 58}, Vector2b(pillar - Vector2i{5, 6} * iTILE_SIZE2));
    w[pull_ch].mark_modified();

    const auto origin = point{pull_ch, {}, {}};
    path_search_result res;
    res.set_div_size(16);
    for (auto px : { from, mid, to })
        arrayAppend(res.raw_path(), origin + px);
    auto A = astar{};
    check_pulled(w, res, size, A.string_pull(w, res, size, never_continue));

    const auto& sp = res.smoothings();
    fm_assert(sp.size() == 3);
    fm_assert(sp[1].pt - origin == mid);
}

void test_string_pull_random(u32 cell)
{
    u64 state = 0x9e3779b97f4a7c15;
    const auto rnd = [&](u32 n) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return (u32)(state % n);
    };
    auto A = astar{};
    u32 found = 0;
    for (auto k = 0u; k < 32; k++)
    {
        // odd, so corners are rounded outward
        const auto size = Vector2ui{k % 2 ? 27u : pull_bbox.x()};
        auto w = make_pull_world();
        for (auto i = 0u; i < 14; i++)
            add_pillar(w, {(u8)(2 + rnd(12)), (u8)rnd(16)},
                       {(u8)(2 + 2*rnd(40)), (u8)(2 + 2*rnd(40))},
                       {(i8)((int)rnd(41) - 20), (i8)((int)rnd(41) - 20)});
        w[pull_ch].mark_modified();
        const auto from = point{pull_ch, {1, (u8)rnd(16)}, {(i8)((int)rnd(41) - 20), (i8)((int)rnd(41) - 20)}};
        const auto to = point{pull_ch, {14, (u8)rnd(16)}, {(i8)((int)rnd(41) - 20), (i8)((int)rnd(41) - 20)}};
        auto pool = Pass::Pool{Pass::Params{cell, size.x(), pass_mode::pass}};
        auto res = A.Dijkstra(w, pool, from, to, pull_max_dist, size, without_critters);
        if (!res.is_found())
            continue;
        found++;
        check_pulled(w, res, size, A.string_pull(w, pool, res, size, without_critters));
    }
    fm_assert(found >= 16);
}

struct pillar { Vector2ub size; Vector2b offset; local_coords tile = {8, 8}; };

void check_seed_search(std::initializer_list<pillar> pillars, Vector2b from_offset, local_coords to_tile, bool found,
                       u32 bbox = pull_bbox.x(), local_coords from_tile = {8, 8}, Vector2b to_offset = {})
{
    auto A = astar{};
    auto w = make_pull_world();
    for (const auto& p : pillars)
        add_pillar(w, p.tile, p.size, p.offset);
    w[pull_ch].mark_modified();
    const auto from = point{pull_ch, from_tile, from_offset};
    const auto to = point{pull_ch, to_tile, to_offset};
    const auto size = Vector2ui{bbox};
    for (auto cell : { 4u, 8u, 16u, 32u, 64u, 128u })
    {
        if (cell > bbox)
            continue;
        auto pool = Pass::Pool{Pass::Params{cell, bbox, pass_mode::pass}};
        auto res = A.Dijkstra<0, true>(w, pool, from, to, pull_max_dist, size, without_critters);
        const auto res2 = A.Dijkstra<0, false>(w, pool, from, to, pull_max_dist, size, without_critters);
        if (res.is_found() != found || res2.is_found() != found)
            fm_abort("seed search to (%d, %d) at cell %u: found %d, without closest %d",
                     (int)to_tile.x, (int)to_tile.y, cell, (int)res.is_found(), (int)res2.is_found());
        if (!found)
            continue;
        fm_assert(res2.cost() == res.cost());
        const auto raw = res.path();
        fm_assert(raw.front() == from && raw.back() == to);
        for (const auto& [a, b] : pairwise(raw))
            fm_assert(is_segment_clear(w, a, b, size));
        check_pulled(w, res, size, A.string_pull(w, pool, res, size, without_critters));
    }
}

// The start or the goal is in a corridor 2 px wider than the bbox.
void test_seed_search()
{
    // exit toward the tile centre
    check_seed_search({ {{90, 44}, {-75, -39}}, {{90, 44}, {-75, 39}} }, {-28, 0}, {11, 8}, true);
    // exit away from it
    check_seed_search({ {{90, 44}, {5, -39}}, {{90, 44}, {5, 39}} }, {-28, 0}, {5, 8}, true);
    // free rows 5..7 hold no lattice row
    check_seed_search({ {{90, 44}, {5, -33}}, {{90, 44}, {5, 45}} }, {-28, 6}, {5, 8}, true);
    // closed to the west and east, left north through a gap at x 26..28
    check_seed_search({ {{130, 44}, {-55, -41}}, {{180, 44}, {-30, 37}}, {{40, 122}, {-120, 0}}, {{46, 182}, {67, -30}} },
                      {-28, -2}, {8, 5}, true);
    // the same with the corridor on node row 512 at 4- to 16-px cells
    check_seed_search({ {{130, 44}, {-55, -39}}, {{180, 44}, {-30, 39}}, {{40, 122}, {-120, 0}}, {{46, 182}, {67, -30}} },
                      {-28, 0}, {8, 5}, true);
    check_seed_search({ {{180, 44}, {-30, -39}}, {{180, 44}, {-30, 39}}, {{40, 122}, {-120, 0}}, {{50, 122}, {15, 0}} },
                      {-28, 0}, {8, 5}, false);
    // at 64-px cells the lattice point is mid-cell
    check_seed_search({ {{90, 44}, {-75, -55}}, {{90, 44}, {-75, 55}} }, {-28, 0}, {11, 8}, true, 64);
    // from where the corridor opens into a closed room west of it, which holds the 3x3 seeds
    check_seed_search({ {{90, 44}, {5, -39}}, {{90, 44}, {5, 39}},
                        {{130, 20}, {-31, -71}, {7, 8}}, {{130, 20}, {-31, 71}, {7, 8}}, {{20, 162}, {-76, 0}, {7, 8}} },
                      {9, 0}, {11, 8}, true, pull_bbox.x(), {7, 8});
    // the goal in such a corridor, 100 px from either end
    check_seed_search({ {{200, 44}, {0, -39}}, {{200, 44}, {0, 39}} }, {}, {8, 8}, true, pull_bbox.x(), {4, 8});
    // the goal where the corridor opens into the closed room, whose cells are within goal_radius()
    check_seed_search({ {{90, 44}, {5, -39}}, {{90, 44}, {5, 39}},
                        {{130, 20}, {-31, -71}, {7, 8}}, {{130, 20}, {-31, 71}, {7, 8}}, {{20, 162}, {-76, 0}, {7, 8}} },
                      {}, {7, 8}, true, pull_bbox.x(), {11, 8}, {9, 0});
    // both ends in a corridor closed at either end
    check_seed_search({ {{200, 44}, {0, -39}}, {{200, 44}, {0, 39}}, {{20, 122}, {-110, 0}}, {{20, 122}, {110, 0}} },
                      {-12, 0}, {8, 8}, true, pull_bbox.x(), {8, 8}, {12, 0});
    // a closed U-shaped corridor whose bend lies over seed_search_radius from the goal, so only
    // the start's seed search reaches the goal
    check_seed_search({ {{44, 160}, {-37, -20}}, {{30, 200}, {34, 57}}, {{44, 250}, {105, 25}}, {{186, 44}, {34, -99}},
                        {{108, 44}, {-5, 62}}, {{108, 44}, {73, 88}, {8, 9}} },
                      {2, 0}, {9, 10}, true, pull_bbox.x(), {8, 8}, {2, -28});
    // the same with its arms on node columns 512 and 576 at 4- to 16-px cells
    check_seed_search({ {{44, 160}, {-39, -20}}, {{30, 200}, {32, 57}}, {{44, 250}, {103, 25}}, {{186, 44}, {32, -99}},
                        {{108, 44}, {-7, 62}}, {{108, 44}, {71, 88}, {8, 9}} },
                      {}, {9, 10}, true, pull_bbox.x(), {8, 8}, {0, -28});
    // At 64- and 128-px cells no node column lies in the corridor, so only the goal's seed search
    // reaches the goal, from the node row 32 px north of it where the corridor opens.
    check_seed_search({ {{128, 160}, {-1, 48}, {7, 10}}, {{128, 160}, {1, 48}, {11, 10}} },
                      {}, {9, 9}, true, 128, {2, 4});
}

} // namespace

void Test::test_astar()
{
    test_bbox();
    test_string_pull_open();
    test_string_pull_pillar();
    test_string_pull_wall();
    test_string_pull_hidden_corner();
    test_string_pull_truncate();
    test_string_pull_last_visible();
    for (auto cell : { 4u, 8u, 16u, 32u })
        test_string_pull_random(cell);
    test_seed_search();
}

} // namespace floormat
