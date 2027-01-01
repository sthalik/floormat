#include "app.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/combinations.hpp"
#include "compat/container-traits.inl"
#include "compat/contains.hpp"
#include "compat/count-if.hpp"
#include "compat/erase-if.hpp"
#include "compat/floor-divmod.hpp"
#include "compat/function-view.hpp"
#include "compat/nanosecond.inl"
#include "compat/pairwise.hpp"
#include "compat/variant.hpp"
#include "compat/zip.hpp"
#include "loader/loader.hpp"
#include "loader/scenery-cell.hpp"
#include "src/critter.hpp"
#include "src/critter-script.hpp"
#include "src/critter-script-cover-movement-range.hpp"
#include "src/critter-script-cover.hpp"
#include "src/critter-script-cover-point.hpp"
#include "src/critter-script-cover-retreat-finder.hpp"
#include "src/critter-script-cover-search.hpp"
#include "src/critter-script-cover-spot-tests.hpp"
#include "src/critter-script-cover-unreachable-spots.hpp"
#include "src/critter-walk.hpp"
#include "src/anim-atlas.hpp"
#include "src/grid-cover.hpp"
#include "src/grid-object.hpp"
#include "src/grid-pass.hpp"
#include "src/grid-registry.hpp"
#include "src/intra-coord.inl"
#include "src/point.inl"
#include "src/raycast.hpp"
#include "src/spatial-index.hpp"
#include "src/search.hpp"
#include "src/search-astar.hpp"
#include "src/search-result.hpp"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/scenery-proto.hpp"
#include "src/scenery.hpp"
#include "src/tile-defs.hpp"
#include <algorithm>
#include <cmath>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>
#include <mg/Constants.h>
#include <mg/Functions.h>
#include <mg/Range.h>

namespace floormat {
namespace {

constexpr chunk_coords_ ch{0, 0, 0};
constexpr auto body = Vector2ui{24, 24};

void add_ground(world& w, chunk_coords_ coord = ch)
{
    const auto floor = tile_image_proto{ loader.ground_atlas("tiles"), 0 };
    auto& c = w[coord];
    for (auto j = 0u; j < TILE_MAX_DIM; j++)
        for (auto i = 0u; i < TILE_MAX_DIM; i++)
            c.set_ground({i, j}, floor);
}

bptr<scenery> add_blocker(world& w, global_coords pos, Vector2ub bbox_size, Vector2b bbox_offset = {},
                          pass_mode pass = pass_mode::blocked)
{
    scenery_proto p;
    p.atlas       = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype     = generic_scenery_proto{};
    p.bbox_size   = bbox_size;
    p.bbox_offset = bbox_offset;
    p.pass        = pass;
    return w.make_scenery(w.make_id(), pos, move(p));
}

bptr<scenery> add_blocker(world& w, local_coords tile, Vector2ub bbox_size, Vector2b bbox_offset = {},
                          pass_mode pass = pass_mode::blocked)
{
    return add_blocker(w, global_coords{ch, tile}, bbox_size, bbox_offset, pass);
}

void rebuild(world& w)
{
    auto& c = w[ch];
    c.mark_passability_modified();
    c.ensure_passability();
}

bool is_passable(world& w, point pt, Vector2ui size, const Search::pred& pred = Search::without_critters)
{
    const auto min = Vector2(pt.intra().center_shifted() - Vector2i(size/2u));
    return Search::is_passable(w, pt.chunk3(), Range2D::fromSize(min, Vector2(size)), pred);
}

Cover::Point::result find(world& w, point npc, point threat, u32 radius, u32 div_size, Vector2ui size = body,
                        const Search::pred& pred = Search::without_critters, bool list_spots = false,
                        u8 octants = 0, u32 max_cover_end_dist = 0)
{
    static Cover::Point::finder finder;
    Grid::GridRegistry pools;
    return finder.find(w, pools, Grid::Cover::Params{div_size}, {npc, size, threat, radius, octants, max_cover_end_dist},
                                   pred, list_spots);
}

bptr<critter> add_critter(world& w, point pos, Vector2ui size = body)
{
    critter_proto p;
    p.name = "npc"_s;
    p.bbox_size = Vector2ub(size);
    p.offset = pos.offset();
    p.z_offset = pos.z_offset();
    return w.make_object<critter>(w.make_id(), pos.coord(), move(p));
}

// Shoots from threat at the pixels of critter id, whose box is centred on pos, passing through
// critter threat_id. What a ray hits changes only at the slope of a pixel square's corner, so rays
// at each corner's slope and between each adjacent pair cover every aim.
bool is_safe_from_shots_at(world& w, point threat, object_id threat_id, point pos, Vector2ui size, object_id id)
{
    const auto c = w.find_object(id);
    fm_assert(c && c->position() == pos);
    Grid::Pass::Pool pool{Pass::Params{8, pass_mode::shoot_through}};
    Grid::Object::Pool objects{pool};
    const auto T = Vector3i(threat).xy();
    const auto shot = [&](Vector2i to) {
        const auto r = raycast(w, threat, threat + (to - T), threat_id, objects, Search::never_continue);
        return !r.success && r.collider.id == id;
    };
    const auto lo = Vector3i(pos).xy() - Vector2i(size/2u), hi = lo + Vector2i(size) - Vector2i{1};
    for (auto y = lo.y(); y <= hi.y(); y++)
        for (auto x = lo.x(); x <= hi.x(); x++)
            if (shot({x, y}))
                return false;

    const auto v = Vector3i(pos).xy() - T;
    const auto m = Math::abs(v.x()) >= Math::abs(v.y()) ? 0u : 1u, n = 1 - m;
    const auto sign = v[m] > 0 ? 1 : -1;
    struct slope { i64 a, d; };
    const auto less = [](slope x, slope y) { return x.a*y.d < y.a*x.d; };
    // Corners in doubled coordinates from the threat, so the half-pixel edges are odd integers.
    Array<slope> slopes;
    arrayReserve(slopes, 16);
    const auto add_box = [&](Vector2i pmin, Vector2i pmax) {
        const auto c0 = (pmin - T)*2 - Vector2i{1}, c1 = (pmax - T)*2 - Vector2i{1};
        for (const auto c : { c0, c1, Vector2i{c0.x(), c1.y()}, Vector2i{c1.x(), c0.y()} })
            if (c[m]*sign > 0)
                arrayAppend(slopes, slope{c[n], c[m]*sign});
    };
    add_box(lo, hi + Vector2i{1});
    fm_assert(slopes.size() == 4);
    const auto [bmin, bmax] = std::minmax_element(slopes.begin(), slopes.end(), less);
    const auto smin = *bmin, smax = *bmax;
    i64 dmax = 0;
    for (const auto& s : slopes)
        dmax = Math::max(dmax, s.d);
    // The test worlds hold one chunk, at the origin.
    const auto qlo = Vector2{-(float)chunk_size_xy}, qhi = Vector2{2*(float)chunk_size_xy};
    w[ch].rtree()->Search(qlo.data(), qhi.data(), [&](object_id, const chunk::RTree::Rect& r) {
        add_box(Vector2i(r.min()), Vector2i(r.max()));
        return true;
    });
    erase_if(slopes, [&](const slope& s) { return less(s, smin) || less(smax, s); });
    std::sort(slopes.begin(), slopes.end(), less);

    const auto cast = [&](slope s) {
        const auto k = dmax / s.d + 1;
        Vector2i to;
        to[m] = T[m] + (int)(sign*s.d*k);
        to[n] = T[n] + (int)(s.a*k);
        return shot(to);
    };
    for (auto i = 0u; i < slopes.size(); i++)
        if (cast(slopes[i]) || i + 1 < slopes.size() && cast({slopes[i].a + slopes[i+1].a, slopes[i].d + slopes[i+1].d}))
            return false;
    return true;
}

// Puts a critter at pos and shoots at it.
bool is_safe_from_shots_at(world& w, point threat, point pos, Vector2ui size = body)
{
    return is_safe_from_shots_at(w, threat, 0, pos, size, add_critter(w, pos, size)->id);
}

void test_hides_behind_wall(local_coords npc_tile, local_coords threat_tile, local_coords wall_tile,
                            Vector2ub wall_size, Vector2i axis, u32 radius = 3*tile_size_xy,
                            Vector2ui size = body)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, wall_tile, wall_size);
    rebuild(w);

    const point npc{ch, npc_tile, {}}, threat{ch, threat_tile, {}};
    const auto r = find(w, npc, threat, radius, 8, size);
    fm_assert(r.found);
    fm_assert(r.axis == axis);
    fm_assert(is_passable(w, r.pos, size));
    fm_assert(!is_passable(w, r.pos + r.axis, size));

    const auto wall_min = Vector2i(wall_tile)*tile_size_xy - Vector2i(wall_size/2), wall_max = wall_min + Vector2i(wall_size);
    const auto px = Vector3i(r.pos).xy();
    const auto lo = Vector2i(size/2u), hi = Vector2i(size) - lo;
    const auto gap = axis.x() > 0 ? wall_min.x() - (px.x() + hi.x())
                   : axis.x() < 0 ? px.x() - lo.x() - wall_max.x()
                   : axis.y() > 0 ? wall_min.y() - (px.y() + hi.y())
                   :                px.y() - lo.y() - wall_max.y();
    fm_assert_equal(0, gap);
    const auto across = axis.x() != 0 ? 1u : 0u;
    // Parallax lets a hidden body stick out past the wall's ends, up to 2 px in these scenes.
    constexpr auto fuzz = 2;
    fm_assert(px[across] - lo[across] >= wall_min[across] - fuzz && px[across] + hi[across] <= wall_max[across] + fuzz);
    fm_assert(point::distance(npc, r.pos) <= radius + tile_size_xy);

    auto A = astar{};
    const auto path = A.Dijkstra<0, false>(w, npc, r.pos, chunk_size_xy, size, Search::never_continue);
    fm_assert(path.is_found());
    fm_assert(path.path().back() == r.pos);
    fm_assert(is_safe_from_shots_at(w, threat, r.pos, size));
}

// From radius 32768 the loop reaches tile {513, 513}, whose squared distance of 2151680000 passes INT32_MAX.
void test_nearest_tiles_large_radius()
{
    constexpr u32 radius = 32768;
    Array<Vector2i> tiles;
    Cover::Point::nearest_tiles(radius, tiles);
    fm_assert_equal(825641u, (u32)tiles.size());
    for (const auto& t : tiles)
    {
        const auto gap = Math::max(Math::abs(t*tile_size_xy) - Vector2i{half_tile<int>}, Vector2i{});
        fm_assert((i64)gap.x()*gap.x() + (i64)gap.y()*gap.y() <= (i64)radius*radius);
    }
}

// R*R overflows int from radius 46341. The area keeps the candidates near the npc.
void test_find_large_radius()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);
    const auto npc = point{ch, {4, 8}, {}}, threat = point{ch, {12, 8}, {}};
    const auto area = Range2Di{Vector2i{-2, -2}*tile_size_xy, Vector2i{6, 2}*tile_size_xy};
    Cover::Point::finder finder;
    Grid::GridRegistry pools;
    const auto find_within = [&](u32 radius) {
        return finder.find(w, pools, Grid::Cover::Params{16}, {npc, body, threat, radius, 0, 0, area},
                           Search::without_critters);
    };
    const auto near = find_within(5*tile_size_xy);
    fm_assert(near.found);
    const auto far = find_within(46341);
    fm_assert(far.found);
    fm_assert(far.pos == near.pos && far.axis == near.axis);
}

void test_open_ground_has_no_cover()
{
    auto w = world();
    add_ground(w);
    rebuild(w);

    const auto r = find(w, point{ch, {4, 8}, {}}, point{ch, {12, 8}, {}}, 3*tile_size_xy, 16);
    fm_assert(!r.found);
    fm_assert_equal(0u, r.candidates);
}

void test_narrow_pillar_rejected(Vector2ui size = body)
{
    auto w = world();
    add_ground(w);
    // The pass grid clears each 8 px cell the pillar touches, so the cover grid sees it 32 px wide.
    // Cell-centred bodies fit that shadow, but a corner sticks out past the real 18 px.
    add_blocker(w, {7, 8}, {16, 18});
    rebuild(w);

    const auto r = find(w, point{ch, {6, 8}, {}}, point{ch, {14, 8}, {}}, 48, 8, size);
    fm_assert(!r.found);
    fm_assert(r.candidates > 0);
    fm_assert_equal(r.candidates, r.rejected);
}

void test_gap_between_pillars_rejected(Vector2ui size = body)
{
    auto w = world();
    add_ground(w);
    // 6 px apart: the pass grid closes the gap. Neither pillar hides the body alone.
    add_blocker(w, {7, 8}, {16, 16}, {0, -11});
    add_blocker(w, {7, 8}, {16, 16}, {0, 11});
    rebuild(w);

    const auto r = find(w, point{ch, {6, 8}, {}}, point{ch, {14, 8}, {}}, 48, 8, size);
    fm_assert(r.candidates > 0);
    fm_assert(!r.found);
    fm_assert_equal(r.candidates, r.rejected);
}

void test_side_wall_corner_seen(Vector2ui size = body)
{
    auto w = world();
    add_ground(w);
    // The wall's north face is the body's south face and reaches 4 px past its east face. The pillar
    // ahead ends 6 px north of the wall, and the threat sees the body between them.
    const auto d = Vector2i(size - size/2u) - Vector2i(body/2u);
    add_blocker(w, {6, 8}, {100, 16}, {(i8)(18 + d.x()), (i8)(32 + d.y())});
    add_blocker(w, {7, 8}, {16, 64}, {(i8)(8 + d.x()), (i8)(-14 + d.y())});
    rebuild(w);

    const point npc{ch, {7, 8}, {-12, 12}}, threat{ch, {12, 10}, {-20, -24}};
    const auto r = find(w, npc, threat, 48, 8, size);
    fm_assert(r.candidates > 0);
    fm_assert(!r.found || is_safe_from_shots_at(w, threat, r.pos, size));
}

// The pillar is as tall as the body, and a wall along its south end stops the body going past it.
void test_shift_to_only_spot(i8 pillar_dy, bool split = false, Vector2ui size = body)
{
    auto w = world();
    add_ground(w);
    if (split)
    {
        add_blocker(w, {7, 8}, {16, 17}, {8, (i8)(pillar_dy - 4)});
        add_blocker(w, {7, 8}, {16, 7}, {8, (i8)(pillar_dy + 8)});
    }
    else
        add_blocker(w, {7, 8}, {16, (u8)size.y()}, {8, pillar_dy});
    add_blocker(w, {5, 8}, {192, 16}, {32, (i8)(pillar_dy + (int)(size.y() - size.y()/2) + 8)});
    rebuild(w);

    const point npc{ch, {6, 8}, {20, -4}}, threat{ch, {14, 8}, {}};
    const auto r = find(w, npc, threat, 48, 8, size);
    fm_assert(r.found);
    fm_assert(is_safe_from_shots_at(w, threat, r.pos, size));
}

void test_pillar_pair(u8 far_x, u8 near_h, i8 near_dy, u8 far_h, i8 far_dy, bool must_find)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, near_h}, {8, near_dy});
    add_blocker(w, {far_x, 8}, {16, far_h}, {8, far_dy});
    rebuild(w);

    const point npc{ch, {6, 8}, {20, -4}}, threat{ch, {14, 8}, {}};
    const auto r = find(w, npc, threat, 48, 8);
    fm_assert(r.candidates > 0);
    fm_assert(r.found || !must_find);
    fm_assert(!r.found || is_safe_from_shots_at(w, threat, r.pos));
}

point at_px(Vector2i px) { return point{Vector3i{px, 0}}; }

// Found only when each cell reads both octants beside the threat's bearing, not only the nearest.
void test_octants_beside_bearing()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const auto threat = at_px({574, 667});
    const auto r = find(w, at_px({438, 468}), threat, 48, 8);
    fm_assert(r.found);
    fm_assert(is_safe_from_shots_at(w, threat, r.pos));
}

void test_nearest_octant_of_zero()
{
    fm_assert_equal(0u, Cover::Point::nearest_octant(Vector2{}));
    fm_assert_equal(1u, Cover::Point::nearest_octant(Grid::Cover::octant_direction(1)));
}

// Three 16 px blocks corner to corner. The spot is hidden only where two blocks' slope ranges from
// the threat meet at the corner they share.
void test_touching_blockers()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 16});
    add_blocker(w, {7, 8}, {16, 16}, {16, 16});
    add_blocker(w, {7, 8}, {16, 16}, {32, 32});
    rebuild(w);

    const auto threat = at_px({454, 567});
    const auto r = find(w, at_px({455, 484}), threat, 48, 8);
    fm_assert(r.found);
    fm_assert(is_safe_from_shots_at(w, threat, r.pos));
}

void test_wall_out_of_radius()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {9, 8}, {16, 96});
    rebuild(w);

    const auto r = find(w, point{ch, {4, 8}, {}}, point{ch, {13, 8}, {}}, tile_size_xy, 16);
    fm_assert(!r.found);
}

// A critter stands on the spot found on empty ground, so the body has to fit somewhere else.
void test_spot_taken()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point npc{ch, {4, 8}, {}}, threat{ch, {12, 8}, {}};
    const auto spot = find(w, npc, threat, 3*tile_size_xy, 8);
    fm_assert(spot.found);
    const auto other = add_critter(w, spot.pos);
    const auto r = find(w, npc, threat, 3*tile_size_xy, 8, body, Search::never_continue);
    fm_assert(r.found);
    fm_assert(is_passable(w, r.pos, body, Search::never_continue));
    w[ch].remove_object(*other, other->index());
    fm_assert(is_safe_from_shots_at(w, threat, r.pos));
}

// Returns the search for npc and threat with its spots listed, after checking that a search
// without them returns the same fields. The spots are valid until the next find().
Cover::Point::result find_listed(world& w, point npc, point threat, u32 radius)
{
    const auto r0 = find(w, npc, threat, radius, 8);
    const auto r = find(w, npc, threat, radius, 8, body, Search::without_critters, true);
    fm_assert(r.found == r0.found);
    fm_assert(r.pos == r0.pos && r.axis == r0.axis);
    fm_assert_equal(r0.candidates, r.candidates);
    fm_assert_equal(r0.rejected, r.rejected);
    fm_assert(r.spots.isEmpty() == !r.found);
    fm_assert(!r.found || r.spots[0].pos == r.pos && r.spots[0].axis == r.axis);
    for (const auto& [a, b] : combinations(r.spots))
        fm_assert(a.pos != b.pos);
    for (const auto [pos, axis] : r.spots)
    {
        fm_assert(is_passable(w, pos, body));
        // flush against its blocker
        fm_assert(!is_passable(w, pos + axis, body));
        // Removed after the shot, so it can't stop the rays aimed at the next spot.
        const auto c = add_critter(w, pos);
        fm_assert(is_safe_from_shots_at(w, threat, 0, pos, body, c->id));
        w[ch].remove_object(*c, c->index());
    }
    return r;
}

// The scene of test_hides_behind_wall's first call, where the wall hides the body at more than
// one spot.
void test_lists_cover_spots()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point npc{ch, {4, 8}, {}}, threat{ch, {12, 8}, {}};
    constexpr auto radius = 3*tile_size_xy;
    Cover::Point::finder fresh;
    Grid::GridRegistry pools;
    const auto r1 = fresh.find(w, pools, Grid::Cover::Params{8}, {npc, body, threat, radius},
                                           Search::without_critters, true);
    // Spots left over from a search on the other side of the wall would show in the next list.
    const auto other = find(w, point{ch, {10, 8}, {}}, point{ch, {2, 8}, {}}, radius, 8, body, Search::without_critters, true);
    fm_assert(!other.spots.isEmpty());
    const auto r = find_listed(w, npc, threat, radius);
    fm_assert(r.spots.size() > 1);
    fm_assert_equal(r1.spots.size(), r.spots.size());
    for (const auto& [s, s1] : zip(r.spots, r1.spots))
        fm_assert(s.pos == s1.pos && s.axis == s1.axis);
}

// test_lists_cover_spots' scene on fresh pools, searched with max_fills = 1 until a call finds
// cover. Each call fills one octant, and together they fill the octants of one unlimited search and
// find its spot.
void test_max_fills()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point npc{ch, {4, 8}, {}}, threat{ch, {12, 8}, {}};
    constexpr auto radius = 3*(u32)tile_size_xy;
    Cover::Point::finder finder;
    Cover::Point::query q{npc, body, threat, radius, 3};
    const auto whole = [&] {
        Grid::GridRegistry pools;
        return finder.find(w, pools, Grid::Cover::Params{8}, q, Search::without_critters);
    }();
    fm_assert(whole.found && !whole.out_of_fills);
    fm_assert(whole.fills > 2);

    Grid::GridRegistry pools;
    q.max_fills = 1;
    auto calls = 0u, fills = 0u;
    Cover::Point::result r;
    do
    {
        r = finder.find(w, pools, Grid::Cover::Params{8}, q, Search::without_critters);
        fm_assert(r.fills <= 1);
        fm_assert(!r.out_of_fills || r.fills == 1 && !r.found);
        fills += r.fills;
        calls++;
        fm_assert(calls <= whole.fills + 1);
    }
    while (r.out_of_fills);
    fm_assert(calls > 1);
    fm_assert_equal(whole.fills, fills);
    fm_assert(r.found && r.pos == whole.pos && r.axis == whole.axis);

    q.max_fills = 0;
    const auto warm = finder.find(w, pools, Grid::Cover::Params{8}, q, Search::without_critters);
    fm_assert(warm.found && !warm.out_of_fills && warm.fills == 0 && warm.pos == whole.pos);
}

// A body_checker made for threats on all sides of the body gives each the answer is_hidden_at() gives it alone.
void test_body_checker()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    add_blocker(w, {9, 4}, {96, 16});
    add_blocker(w, {4, 11}, {16, 16});
    add_blocker(w, {11, 11}, {48, 24}, {5, -7});
    // reaches past the chunk's east edge
    add_blocker(w, {15, 6}, {40, 40}, {20, 0});
    rebuild(w);

    Array<point> threats;
    arrayReserve(threats, 11*11);
    for (auto y = -37; y < 1024 + 64; y += 107)
        for (auto x = -53; x < 1024 + 64; x += 109)
            arrayAppend(threats, at_px({x, y}));
    Cover::Point::finder finder;
    auto num_hidden = 0u, num_seen = 0u;
    for (auto y = 19; y < 1024; y += 163)
        for (auto x = 11; x < 1024; x += 149)
        {
            const auto pos = at_px({x, y});
            Cover::Point::body_checker checker{w, pos, body, threats};
            for (const auto& threat : threats)
                for (const auto axis : { Cover::Point::axis_toward(threat - pos), Vector2i{1, 0}, Vector2i{0, -1} })
                {
                    const auto is_hidden = finder.is_hidden_at(w, threat, {pos, axis}, body);
                    fm_assert(checker.is_hidden_from(threat, axis) == is_hidden);
                    (is_hidden ? num_hidden : num_seen)++;
                }
        }
    fm_assert(num_hidden > 100 && num_seen > 100);
}

// test_narrow_pillar_rejected's pillar, then a wall the npc is nearer to. The pillar's candidates
// are tried after the wall's first spot, so the list's search rejects them past pos.
void test_lists_past_rejected()
{
    const point npc{ch, {6, 6}, {}}, threat{ch, {14, 8}, {}};
    constexpr auto radius = 3*tile_size_xy;
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 18});
    rebuild(w);
    const auto p = find(w, npc, threat, radius, 8);
    fm_assert(!p.found && p.rejected > 0);

    add_blocker(w, {7, 5}, {16, 64});
    rebuild(w);
    const auto r = find_listed(w, npc, threat, radius);
    fm_assert(r.found);
    fm_assert(r.spots.size() > 1);
}

// Searches of the tiles around npc, each with its area, try the candidates of one search over
// radius once each and together list its spots, of which there are more than min_spots. With npc on
// a cell center, the edges of the tiles around it pass through cell centers.
void check_lists_by_area(world& w, point npc, point threat, u8 octants, u32 max_cover_end_dist, u32 min_spots)
{
    constexpr auto radius = 4*(u32)tile_size_xy;
    Cover::Point::finder finder;
    Grid::GridRegistry pools;
    const auto search = [&](Optional<Range2Di> area) {
        return finder.find(w, pools, Grid::Cover::Params{8}, {npc, body, threat, radius, octants, max_cover_end_dist, area},
                                       Search::without_critters, true);
    };
    const auto whole = search({});
    Array<Cover::Point::spot> spots;
    arrayAppend(spots, whole.spots);
    fm_assert(spots.size() > min_spots);

    Array<point> tiled;
    arrayReserve(tiled, spots.size());
    u32 candidates = 0;
    constexpr auto n = (int)radius/tile_size_xy + 1;
    for (auto y = -n; y <= n; y++)
        for (auto x = -n; x <= n; x++)
        {
            const auto mid = Vector2i{x, y}*tile_size_xy;
            const auto r = search(Range2Di::fromCenter(mid, Vector2i{half_tile<int>}));
            candidates += r.candidates;
            for (const auto& s : r.spots)
                if (!contains(tiled, s.pos))
                    arrayAppend(tiled, s.pos);
        }
    fm_assert_equal(whole.candidates, candidates);
    fm_assert_equal(spots.size(), tiled.size());
    for (const auto& s : spots)
        fm_assert(contains(tiled, s.pos));
}

// A search of one tile gives the same result on cover grids whose octants are filled as on new ones, for two body
// sizes that share them, and also once a wall stands beside a tile that had no candidate.
void test_area_search_on_filled_grids()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    add_blocker(w, {9, 4}, {96, 16});
    rebuild(w);
    const point npc{ch, {6, 7}, {}}, threat{ch, {12, 8}, {}};
    constexpr auto radius = 5*(u32)tile_size_xy;
    Cover::Point::finder finder, finder_on_new_grids;
    Grid::GridRegistry pools;
    const auto check_tiles = [&] {
        auto num_without_candidates = 0u, num_with_candidates = 0u;
        for (auto y = -3; y <= 3; y++)
            for (auto x = -3; x <= 3; x++)
                for (const auto size : { body, Vector2ui{100, 60} })
                {
                    const auto area = Range2Di::fromCenter(Vector2i{x, y}*tile_size_xy, Vector2i{half_tile<int>});
                    const Cover::Point::query q{npc, size, threat, radius, 3, 0, area};
                    const Grid::Cover::Params params{8};
                    (void)finder.find(w, pools, params, q, Search::without_critters, true);
                    const auto r = finder.find(w, pools, params, q, Search::without_critters, true);
                    Grid::GridRegistry new_pools;
                    const auto expected = finder_on_new_grids.find(w, new_pools, params, q,
                                                                   Search::without_critters, true);
                    fm_assert(!r.fills && !r.out_of_fills);
                    fm_assert_equal(expected.candidates, r.candidates);
                    fm_assert_equal(expected.rejected, r.rejected);
                    fm_assert_equal((u32)expected.spots.size(), (u32)r.spots.size());
                    for (const auto& [a, b] : zip(expected.spots, r.spots))
                        fm_assert(a.pos == b.pos && a.axis == b.axis);
                    (r.candidates ? num_with_candidates : num_without_candidates)++;
                }
        fm_assert(num_with_candidates && num_without_candidates);
        return num_without_candidates;
    };
    const auto num_without_candidates = check_tiles();
    add_blocker(w, {5, 5}, {64, 16});
    rebuild(w);
    fm_assert(check_tiles() < num_without_candidates);
}

// Spots moved along one face end at its two ends, so there are fewer of them.
void test_lists_by_area(u8 octants, u32 max_cover_end_dist = 0)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    add_blocker(w, {9, 4}, {96, 16});
    add_blocker(w, {4, 11}, {16, 16});
    rebuild(w);
    check_lists_by_area(w, point{ch, {6, 7}, {4, 4}}, point{ch, {12, 8}, {}}, octants, max_cover_end_dist, max_cover_end_dist ? 1 : 3);
}

// A wall of eight blockers 64 px long end to end, x [440, 456) and y [224, 736), between the npc
// and the threat. A search of one tile collects the rects of the blockers near that tile, and a
// move of 2 tiles along the wall reaches blockers past them, which hide the body there.
void test_lists_by_area_long_wall()
{
    auto w = world();
    add_ground(w);
    for (auto y = 4; y <= 11; y++)
        add_blocker(w, {7, (u8)y}, {16, 64});
    rebuild(w);
    check_lists_by_area(w, point{ch, {6, 8}, {4, 4}}, point{ch, {12, 8}, {}}, 0, 2*tile_size_xy, 1);
}

// Where find puts the threat in octant j beside its own, at its distance from pos, rounded to whole px. It
// rounds float math, so each component must lie at least 1e-3 px from a half pixel.
Vector2i threat_in_neighbor_octant(Vector2i threat, Vector2i pos, int j)
{
    const auto v = Vector2d(threat - pos);
    const auto a = j * 2 * Math::Constants<double>::pi() / Grid::Cover::octant_count;
    const auto t = Vector2d{v.x()*std::cos(a) - v.y()*std::sin(a), v.x()*std::sin(a) + v.y()*std::cos(a)};
    fm_assert((Math::abs(Math::fract(t) - Vector2d{.5}) >= Vector2d{1e-3}).all());
    return pos + Vector2i(Math::round(t));
}

// True when no ray from threat hits a critter of size body centered on pos, put there for the
// shots. It is removed afterwards, so it can't stop the rays aimed at the next spot.
bool is_hidden_from(world& w, Vector2i threat, point pos)
{
    const auto c = add_critter(w, pos);
    const auto ret = is_safe_from_shots_at(w, at_px(threat), 0, pos, body, c->id);
    w[ch].remove_object(*c, c->index());
    return ret;
}

Array<point> copy_spots(const Cover::Point::result& r)
{
    Array<point> ret;
    arrayReserve(ret, r.spots.size());
    for (const auto& s : r.spots)
        arrayAppend(ret, s.pos);
    return ret;
}

// test_hides_behind_wall's first scene. With 3 octants, the spots listed are those listed without octants that
// the threat in the octant on either side of its own doesn't see, and some near the wall's ends are left out.
// Both take the same first spot, behind the wall's middle.
void test_octants_wall_middle()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point npc{ch, {4, 8}, {}}, threat{ch, {12, 8}, {}};
    const auto T = Vector3i(threat).xy();
    constexpr auto radius = 3*tile_size_xy;
    const auto r0 = find(w, npc, threat, radius, 8, body, Search::without_critters, true);
    fm_assert(r0.found);
    const auto spots0 = copy_spots(r0);
    const auto pos0 = r0.pos;
    const auto r3 = find(w, npc, threat, radius, 8, body, Search::without_critters, true, 3);
    fm_assert(r3.found && r3.pos == pos0);
    const auto spots3 = copy_spots(r3);

    auto kept = 0u;
    for (const auto p : spots0)
    {
        const auto v = Vector3i(p).xy();
        fm_assert(is_hidden_from(w, T, p));
        const auto hidden = is_hidden_from(w, threat_in_neighbor_octant(T, v, -1), p) &&
                            is_hidden_from(w, threat_in_neighbor_octant(T, v, 1), p);
        const auto listed = contains(spots3, p);
        fm_assert(listed == hidden);
        kept += hidden;
    }
    fm_assert_equal(kept, (u32)spots3.size());
    fm_assert(kept < spots0.size());
}

// The npc stands west of the wall near its north end, and the threat east of it, a little south.
// Without octants, each spot found lies at the north end, which the threat in the octant north of its own sees.
// Spots farther south hidden from all three lie past the radius, and with 3 octants the test of the threat in a
// neighbor octant rejects every candidate the cover grid passes.
void test_octants_threat_in_neighbor_octant_sees()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point npc{ch, {4, 6}, {}};
    const auto T = Vector2i{634, 499};
    constexpr auto radius = 3*tile_size_xy;
    const auto r0 = find(w, npc, at_px(T), radius, 8, body, Search::without_critters, true);
    fm_assert(r0.found);
    const auto spots0 = copy_spots(r0);
    const auto r3 = find(w, npc, at_px(T), radius, 8, body, Search::without_critters, true, 3);
    fm_assert(!r3.found);
    fm_assert_equal(r3.candidates, r3.rejected);
    for (const auto p : spots0)
    {
        fm_assert(is_hidden_from(w, T, p));
        fm_assert(!is_hidden_from(w, threat_in_neighbor_octant(T, Vector3i(p).xy(), -1), p));
    }
}

// True when neither the threat nor the threat in each of the octants/2 octants on either side of its own, at
// its distance from pos, hits a body centered on pos.
bool is_hidden_from_threat_in_own_and_neighbor_octants(world& w, Vector2i threat, point pos, u8 octants)
{
    const auto v = Vector3i(pos).xy();
    if (!is_hidden_from(w, threat, pos))
        return false;
    for (auto j = 1; j <= octants/2; j++)
        if (!is_hidden_from(w, threat_in_neighbor_octant(threat, v, -j), pos) ||
            !is_hidden_from(w, threat_in_neighbor_octant(threat, v, j), pos))
            return false;
    return true;
}

// A wall 32 px long hides a body from the threat, but not from both of the threat's positions in the neighbor
// octants. A blocker near each of the two does, outside the box from the threat to the bodies within radius.
void test_octants_blockers_near_threat_in_neighbor_octants()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {4, 8}, {16, 32});
    rebuild(w);

    const point npc{ch, {4, 8}, {-24, 0}}, threat{ch, {14, 8}, {}};
    constexpr auto radius = tile_size_xy/2;
    fm_assert(find(w, npc, threat, radius, 8, body, Search::without_critters, true).found);
    fm_assert(!find(w, npc, threat, radius, 8, body, Search::without_critters, true, 3).found);

    add_blocker(w, {13, 6}, {16, 56}, {0, 9});
    add_blocker(w, {13, 10}, {16, 56}, {0, -9});
    rebuild(w);
    const auto r = find(w, npc, threat, radius, 8, body, Search::without_critters, true, 3);
    fm_assert(r.found);
    for (const auto p : copy_spots(r))
        fm_assert(is_hidden_from_threat_in_own_and_neighbor_octants(w, Vector3i(threat).xy(), p, 3));
}

// A wall 160 px long, x [440, 456) and y [432, 592), with the threat east of its middle and the
// npc west of it, 12 px north of its middle. The spot behind the wall moves north, to the nearer
// end, up to where the body 1 px farther north is hit from the threat in its own or a neighbor octant. With
// north_leg, a wall going west from the north end stops that, and the spot moves to the south end.
void test_moves_to_cover_end(u8 octants, bool north_leg)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 160});
    if (north_leg)
        add_blocker(w, {7, 7}, {48, 16}, {-32, -8});
    rebuild(w);

    const point npc{ch, {6, 8}, {0, -12}}, threat{ch, {12, 8}, {}};
    const auto T = Vector3i(threat).xy();
    constexpr auto radius = 3*(u32)tile_size_xy, max_cover_end_dist = 2*(u32)tile_size_xy;
    const auto r0 = find(w, npc, threat, radius, 8, body, Search::without_critters, false, octants);
    const auto r = find(w, npc, threat, radius, 8, body, Search::without_critters, false, octants, max_cover_end_dist);
    fm_assert(r0.found && r.found && r.axis == r0.axis && r.axis == Vector2i{1, 0});
    const auto p0 = Vector3i(r0.pos).xy(), p = Vector3i(r.pos).xy();
    fm_assert(p.x() == p0.x());
    fm_assert(north_leg ? p.y() > p0.y() : p.y() < p0.y());
    fm_assert(Math::abs(p.y() - p0.y()) <= (int)max_cover_end_dist);
    fm_assert(is_passable(w, r.pos, body) && !is_passable(w, r.pos + r.axis, body));
    const auto farther = r.pos + Vector2i{0, north_leg ? 1 : -1};
    fm_assert(is_hidden_from_threat_in_own_and_neighbor_octants(w, T, r.pos, octants));
    fm_assert(!is_hidden_from_threat_in_own_and_neighbor_octants(w, T, farther, octants));
}

// test_moves_to_cover_end's wall. The end lies d px from the spot, and steps are half the body. A limit
// from d + 1 to one step past d reaches the end. A limit below d + 1 leaves the spot in place.
void test_cover_end_limit_between_steps(u8 octants)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 160});
    rebuild(w);

    const point npc{ch, {6, 8}, {0, -12}}, threat{ch, {12, 8}, {}};
    constexpr auto radius = 3*(u32)tile_size_xy;
    const auto at_limit = [&](u32 limit) {
        const auto r = find(w, npc, threat, radius, 8, body, Search::without_critters, false, octants, limit);
        fm_assert(r.found);
        return r.pos;
    };
    const auto start = at_limit(0), end = at_limit(2*(u32)tile_size_xy);
    const auto d = (u32)Math::abs(Vector3i(end).y() - Vector3i(start).y());
    fm_assert(d > 0);
    const auto step = body.y()/2;
    for (auto limit = 1u; limit <= d; limit++)
        fm_assert(at_limit(limit) == start);
    for (auto limit = d + 1; limit <= d + step; limit++)
        fm_assert(at_limit(limit) == end);
}

// test_cover_script's wall and threat. The npc hid at hidden, where the threat sees no pixel of its body.
// 1 px farther along the wall on one side, a point within threat_reach px of the threat's cell sees one.
void test_cover_script_at_wall_end(point hidden)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);
    const auto T = Vector3i(point{ch, {12, 8}, {}}).xy();
    fm_assert(is_hidden_from(w, T, hidden));
    constexpr auto n = (2*tile_size_xy + 16)/8;
    const auto seen = [&](point pos) {
        for (auto j = -n; j <= n; j++)
            for (auto i = -n; i <= n; i++)
                if (i*i + j*j <= n*n && !is_hidden_from(w, T + Vector2i{i, j}*8, pos))
                    return true;
        return false;
    };
    fm_assert(seen(hidden + Vector2i{0, 1}) || seen(hidden - Vector2i{0, 1}));
}

struct cover_cycle { point hidden, peek; };

// Where cover_script puts the gun of a body centered on pos: offset px to the right of pos as it
// faces threat, rounded to whole px. gun_point() in src/critter-script-cover-peek-spot.cpp has the same float
// expression, whose last bits may differ under fast math, so each component must lie at least
// 1e-4 px from a half pixel.
point gun_at(point pos, point threat, int offset)
{
    if (pos == threat)
        return pos;
    const auto f = Vector2(threat - pos);
    const auto v = f.perpendicular() * ((float)offset / f.length());
    fm_assert((Math::abs(Math::fract(v) - Vector2{.5f}) >= Vector2{1e-4f}).all());
    return pos + Vector2i(Math::round(v));
}

void step_critter(world& w, const bptr<critter>& c, Ns dt)
{
    w.increment_frame_no();
    w.advance_game_time(dt);
    auto i = c->index();
    c->update(c, i, dt);
}

// The npc walks behind the wall, stays hidden for 2 s, then peeks along the wall the least that
// lets a ray from the threat reach its gun. It stays out 2 s and walks back to the same spot, with
// another critter at other_pos throughout.
cover_cycle test_cover_script(const Optional<point>& other_pos = {}, u8 npc_z_offset = 0, u8 threat_z_offset = 0)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);

    const point threat_pos{ch, {12, 8}, {}, threat_z_offset};
    const auto threat = add_critter(w, threat_pos);
    auto npc = add_critter(w, point{ch, {4, 8}, {}, npc_z_offset});
    const auto other = other_pos ? add_critter(w, *other_pos) : bptr<critter>{};
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);

    const auto fps = npc->atlas->info().fps;
    const auto frame = Second / fps;
    struct rest { point pos; u32 frames; };
    Array<rest> rests;
    arrayReserve(rests, 4);
    auto last = npc->position();
    auto still = 0u;
    // Shot at while the npc stands on its first rest, as a rest is recorded only once the npc has left it.
    Optional<bool> hidden_unshot;
    for (auto frames = 0u; rests.size() < 4; frames++)
    {
        fm_assert(frames < 60*fps);
        step_critter(w, npc, frame);
        fm_assert(npc->z_offset == npc_z_offset);
        if (npc->position() == last)
        {
            if (++still == fps && rests.isEmpty())
                hidden_unshot = is_safe_from_shots_at(w, threat_pos, threat->id, last, body, npc->id);
            continue;
        }
        if (still >= fps)
            arrayAppend(rests, rest{last, still});
        last = npc->position();
        still = 0;
    }

    if (other)
        w[ch].kill_object(*other, other->index());

    const auto [hidden, peek, back, peek2] = std::array{rests[0], rests[1], rests[2], rests[3]};
    // each wait may end a frame early or late, and the walk's arrival frame counts as still
    const auto near_2s = [&](u32 n) { return n + 2 >= 2*fps && n <= 2*fps + 2; };
    fm_assert(near_2s(hidden.frames) && near_2s(peek.frames) && near_2s(back.frames));
    fm_assert(hidden_unshot && *hidden_unshot);
    fm_assert(back.pos == hidden.pos && peek2.pos == peek.pos);

    const auto peek_offset = Vector3i(peek.pos).xy() - Vector3i(hidden.pos).xy();
    fm_assert(peek_offset.x() == 0 && peek_offset.y() != 0);
    Grid::Pass::Pool pool{Pass::Params{8, pass_mode::shoot_through}};
    // The peek is along y, so the body's width along the wall is body.y().
    const auto seen = [&](point p) {
        const auto gun = gun_at(p, threat_pos, (int)body.y()/2);
        return raycast(w, threat_pos, gun, threat->id, pool, Search::without_critters).success;
    };
    fm_assert(seen(peek.pos));
    fm_assert(!seen(peek.pos - Vector2i{0, peek_offset.y() > 0 ? 1 : -1}));
    w.finish_scripts();
    return { hidden.pos, peek.pos };
}

// The wall and the npc of test_cover_script, with the threat at threat_pos and another critter at
// other_pos when given. The npc's bbox_size is npc_size while it faces north, as it starts, and
// its gun is gun_offset px to its right, or where the 3-argument make_cover_script puts it when
// gun_offset is empty.
struct cover_scene
{
    world w;
    astar A;
    Grid::Pass::Pool ray_pool{Pass::Params{8, pass_mode::shoot_through}};
    bptr<critter> threat, npc;
    bptr<scenery> wall;
    u32 fps = 0;
    Ns frame;
    bptr<critter> moving_critter;

    explicit cover_scene(point threat_pos = point{ch, {12, 8}, {}}, Optional<int> gun_offset = 0,
                         const Optional<point>& other_pos = {}, Vector2ui npc_size = body);
    ~cover_scene() noexcept;
    void step();
    bool seen_from(point threat_pos, point pos);
    point next_stop();
    u32 stay(u32 max, Vector2i threat_step = {});
    void move_threat(point pos);
    Cover::Script::status status();
    void step_until(point pos);
    void step_until(Cover::Script::status::state st);
    u32 finish_search();
    // Steps the npc until an update leaves counter unchanged, at most max_updates times. Returns how many updates
    // changed it.
    u32 step_until_unchanged(u32 Cover::Script::counters::* counter, u32 max_updates = 10);
};

cover_scene::cover_scene(point threat_pos, Optional<int> gun_offset, const Optional<point>& other_pos,
                         Vector2ui npc_size)
{
    add_ground(w);
    wall = add_blocker(w, {7, 8}, {16, 96});
    rebuild(w);
    threat = add_critter(w, threat_pos);
    npc = add_critter(w, point{ch, {4, 8}, {}}, npc_size);
    if (other_pos)
        add_critter(w, *other_pos);
    w.init_scripts();
    auto script = gun_offset ? critter_script::make_cover_script(A, threat->id, 8, *gun_offset)
                             : critter_script::make_cover_script(A, threat->id, 8);
    npc->script.do_reassign(move(script), npc);
    fps = npc->atlas->info().fps;
    frame = Second / fps;
}

cover_scene::~cover_scene() noexcept { w.finish_scripts(); }

void cover_scene::step()
{
    if (moving_critter)
    {
        auto i = moving_critter->index();
        const auto dx = w.frame_no() % 2 ? -1 : 1;
        moving_critter->teleport_to(i, moving_critter->position() + Vector2i{dx, 0}, rotation_COUNT);
    }
    step_critter(w, npc, frame);
}

bool cover_scene::seen_from(point threat_pos, point pos)
{
    return raycast(w, threat_pos, pos, threat->id, ray_pool, Search::without_critters).success;
}

void cover_scene::move_threat(point pos)
{
    auto i = threat->index();
    threat->teleport_to(i, pos, rotation_COUNT);
}

Cover::Script::status cover_scene::status()
{
    const auto s = Cover::Script::get_status(*npc);
    fm_assert(s);
    return *s;
}

void cover_scene::step_until(point pos)
{
    for (auto frames = 0u; npc->position() != pos; frames++)
    {
        fm_assert(frames < 60*fps);
        step();
    }
}

void cover_scene::step_until(Cover::Script::status::state st)
{
    for (auto frames = 0u; status().st != st; frames++)
    {
        fm_assert(frames < 60*fps);
        step();
    }
}

// Steps while the npc searches for a retreat, or for cover, also during the retreat walk, and returns the
// number of updates that started in state::find_retreat.
u32 cover_scene::finish_search()
{
    using state = Cover::Script::status::state;
    const auto num_searches = status().counters.num_searches;
    const auto searching = [&] {
        const auto t = status();
        return t.st == state::search || t.st == state::find_retreat ||
               t.st == state::retreat && t.counters.num_searches == num_searches;
    };
    auto retreat_updates = 0u;
    for (auto frames = 0u; searching(); frames++)
    {
        fm_assert(frames < 60*fps);
        const auto t0 = status();
        step();
        const auto num_dijkstra_calls = status().counters.num_dijkstra_calls - t0.counters.num_dijkstra_calls;
        if (t0.st == state::find_retreat)
        {
            retreat_updates++;
            fm_assert(num_dijkstra_calls <= 4);
            fm_assert(t0.retreat.num_spots > 0 && t0.retreat.spot <= t0.retreat.num_spots);
            fm_assert(t0.retreat.num_failed_dijkstra_calls <= 8);
            // The panel's progress only moves forward, except when the threat's octant changes.
            const auto t = status();
            fm_assert(t.counters.num_retreat_restarts - t0.counters.num_retreat_restarts <= 1);
            if (t.st == state::find_retreat && t.counters.num_retreat_restarts == t0.counters.num_retreat_restarts)
                fm_assert(t.retreat.all && !t0.retreat.all || t.retreat.all == t0.retreat.all &&
                          t.retreat.spot > t0.retreat.spot);
        }
        else
            fm_assert(num_dijkstra_calls <= 1);
    }
    return retreat_updates;
}

u32 cover_scene::step_until_unchanged(u32 Cover::Script::counters::* counter, u32 max_updates)
{
    for (auto k = 0u; ; k++)
    {
        fm_assert(k < max_updates);
        const auto n = status().counters.*counter;
        step();
        if (status().counters.*counter == n)
            return k;
    }
}

// Steps until the npc holds a position for a second, a stop as in test_cover_script, and returns
// it while the npc still stands there.
point cover_scene::next_stop()
{
    auto last = npc->position();
    for (auto frames = 0u, still = 0u; still < fps; frames++)
    {
        fm_assert(frames < 60*fps);
        step();
        if (npc->position() != last)
        {
            last = npc->position();
            still = 0;
        }
        else
            still++;
    }
    return last;
}

// The number of updates the npc stays where it stands, at most max. The threat moves by
// threat_step before each one.
u32 cover_scene::stay(u32 max, Vector2i threat_step)
{
    const auto pos = npc->position();
    for (auto frames = 0u; ; frames++)
    {
        if (threat_step != Vector2i{})
        {
            auto i = threat->index();
            threat->teleport_to(i, threat->position() + threat_step, rotation_COUNT);
        }
        step();
        if (npc->position() != pos)
            return frames;
        fm_assert(frames < max);
    }
}

// Half a second after the npc reaches peek, the threat moves to the wall's west side, from where
// the cover spot is in the open. The npc walks around the wall to a spot east of it that the
// threat sees, stays there for the rest of its 2 s out, which the walk doesn't spend, and hides.
void test_cover_script_keeps_peeking(point hidden, point peek)
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.search_every_move = true});
    for (auto frames = 0u; s.npc->position() != peek; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
    }
    // The walk to peek is a straight line, which arrives on the update that reaches it.
    const auto out = s.fps/2;
    for (auto k = 0u; k < out; k++)
        s.step();
    fm_assert(s.npc->position() == peek);

    const point threat_pos{ch, {2, 8}, {}};
    auto i = s.threat->index();
    s.threat->teleport_to(i, threat_pos, rotation_COUNT);
    fm_assert(s.seen_from(threat_pos, hidden));

    // The npc is seen all the way around the wall's north end, and its first step back toward
    // cover takes its center out of sight. still counts the updates since the npc last moved.
    auto peek2 = peek;
    auto seen = 0u, still = 0u;
    for (;;)
    {
        fm_assert(seen < 60*s.fps);
        s.step();
        const auto pos = s.npc->position();
        if (!s.seen_from(threat_pos, pos))
            break;
        still = pos == peek2 ? still + 1 : 0;
        peek2 = pos;
        seen++;
    }
    fm_assert(peek2 != peek);
    // The first update after the teleport started with the npc standing at peek, so it spent a
    // frame of the wait. That frame and a wait ending a frame early or late are far less than the
    // walk's half second, so the check fails when the walk spends the wait.
    const auto standing = out + 1 + still;
    fm_assert(standing + 2 >= 2*s.fps && standing <= 2*s.fps + 2);
    fm_assert(seen - still >= s.fps/2);
    const auto hidden2 = s.next_stop();
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, hidden2, body, s.npc->id));
}

// The threat moves to the wall's west side as in test_cover_script_keeps_peeking, and stays there. No update
// makes more than one Dijkstra search, and the npc peeks from a new spot.
void test_cover_script_follow_path_calls(point peek)
{
    using state = Cover::Script::status::state;
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.search_every_move = true});
    s.step_until(state::exposed);
    fm_assert(s.npc->position() == peek);
    s.move_threat(point{ch, {2, 8}, {}});
    auto peeked = false;
    for (auto n = 0u; n < 10*s.fps; n++)
    {
        const auto t0 = s.status();
        s.step();
        const auto t = s.status();
        fm_assert(t.counters.num_dijkstra_calls - t0.counters.num_dijkstra_calls <= 1);
        peeked |= t.st == state::exposed && s.npc->position() != peek;
    }
    fm_assert(peeked);
}

// As test_cover_script_follow_path_calls, up to the update whose search stores path_to_found_cover. Walls closing
// the npc in stop it before its first step along that path, and critters in their place once it bumps into one.
void test_cover_script_path_to_found_cover_blocked(point peek, bool critter_walls)
{
    using state = Cover::Script::status::state;
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.search_every_move = true});
    s.step_until(state::exposed);
    fm_assert(s.npc->position() == peek);
    s.move_threat(point{ch, {2, 8}, {}});
    for (auto n = 0u; ; n++)
    {
        fm_assert(n < 10*s.fps);
        const auto t0 = s.status();
        s.step();
        const auto t = s.status();
        if (t.st == state::search && t.counters.num_searches != t0.counters.num_searches)
            break;
    }
    const auto pos = s.npc->position();
    const Vector2i walls[][2] = {
        {{92, 16}, {0, -38}}, {{92, 16}, {0, 38}}, {{16, 92}, {-38, 0}}, {{16, 92}, {38, 0}},
    };
    for (const auto& [size, off] : walls)
    {
        const auto p = pos + off;
        if (critter_walls)
            add_critter(s.w, p, Vector2ui(size));
        else
            add_blocker(s.w, p.local(), Vector2ub(size), p.offset());
    }
    rebuild(s.w);
    s.step();
    if (!critter_walls)
        fm_assert(s.npc->position() == pos);
    else
    {
        for (auto frames = 0u; s.status().st == state::to_cover; frames++)
        {
            fm_assert(frames < s.fps);
            s.step();
        }
        fm_assert(s.npc->position() != pos);
    }
    fm_assert(s.status().st == state::seek);
}

// Half a second after the npc is back at cover from its first peek, the threat moves north-east of
// the wall, from where it can shoot the npc at the cover spot. The npc walks past the wall's south
// end to a spot the wall hides from there, stays there for the rest of its 2 s hidden, which the
// walk doesn't spend, then steps out. The wall is too narrow for that spot to hide the npc from the threat
// in the octant on either side of its own, or after it walks 2 tiles, so octants and threat_reach are 0.
void test_cover_script_follows_while_hidden()
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.search_every_move = true, .octants = 0, .threat_reach = 0});
    const auto hidden = s.next_stop();
    (void)s.stay(2*s.fps);
    (void)s.next_stop();
    (void)s.stay(2*s.fps);
    // The walk back from peek is a straight line, which arrives on the update that reaches it.
    for (auto frames = 0u; s.npc->position() != hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
    }
    const auto before = s.fps/2;
    for (auto k = 0u; k < before; k++)
        s.step();
    fm_assert(s.npc->position() == hidden);

    const point threat_pos{ch, {9, 2}, {}};
    auto i = s.threat->index();
    s.threat->teleport_to(i, threat_pos, rotation_COUNT);
    fm_assert(!is_safe_from_shots_at(s.w, threat_pos, s.threat->id, hidden, body, s.npc->id));

    // Diagonal steps cost more than a frame, so some updates of a walk don't move the npc. The
    // loop ends at the npc's first move after a second without one, which is it stepping out.
    auto spot = hidden;
    auto walk = 0u, still = 0u;
    auto spot_hidden = false;
    for (;;)
    {
        fm_assert(walk + still < 60*s.fps);
        s.step();
        if (s.npc->position() == spot)
        {
            if (++still == s.fps)
                spot_hidden = is_safe_from_shots_at(s.w, threat_pos, s.threat->id, spot, body, s.npc->id);
            continue;
        }
        if (still >= s.fps)
            break;
        spot = s.npc->position();
        walk += still + 1;
        still = 0;
    }
    // The first update after the teleport spent a frame of the wait. The slack and the walk's
    // least length are test_cover_script_keeps_peeking's.
    const auto standing = before + 1 + still;
    fm_assert(standing + 2 >= 2*s.fps && standing <= 2*s.fps + 2);
    fm_assert(walk >= s.fps/2);
    fm_assert(spot_hidden);
}

// The threat stands 56 px east of the wall's east face, and the npc's cover 28 px west of it, so a
// ray to a spot the npc peeks from passes the face's corner two thirds of the way, and the spot
// moves 1 px for each 2 px the threat moves along the wall. With a second of its 2 s out left, the
// threat walks 1 px per frame along the wall, away from the peeking side and back, over 4 px. The
// npc follows the spot and still turns back to cover when its 2 s are up.
void test_cover_script_threat_walks_along_wall(bool search_every_move)
{
    cover_scene s{point{ch, {8, 8}, {}}};
    // From 56 px, the threat could walk around either end of the wall within threat_reach.
    Cover::Script::set_options(*s.npc, {.search_every_move = search_every_move, .threat_reach = 0});
    const auto hidden = s.next_stop();
    (void)s.stay(2*s.fps);
    const auto peek = s.next_stop();
    const auto peek_offset = Vector3i(peek).xy() - Vector3i(hidden).xy();
    fm_assert(peek_offset.x() == 0 && peek_offset.y() != 0);
    const auto side = peek_offset.y() > 0 ? 1 : -1;
    const auto num_searches = s.status().counters.num_searches;

    // next_stop() returned after a second at peek.
    const auto left = s.fps;
    constexpr auto amplitude = 4u;
    auto farthest = 0;
    for (auto frames = 0u; ; frames++)
    {
        const auto dir = frames % (2*amplitude) < amplitude ? -side : side;
        s.move_threat(s.threat->position() + Vector2i{0, dir});
        s.step();
        const auto past = (Vector3i(s.npc->position()).y() - Vector3i(peek).y())*side;
        // The spots it peeks from lie on the far side of peek from the cover, so this is the walk back.
        if (past < 0)
        {
            // Those spots span less than amplitude px, and the walk back is 1 px per frame along
            // the face, so it crosses peek within amplitude + 1 frames.
            fm_assert(frames + 2 >= left && frames <= left + amplitude + 2);
            break;
        }
        farthest = Math::max(farthest, past);
        fm_assert(frames <= left + amplitude + 2);
        fm_assert(search_every_move || s.status().counters.num_searches == num_searches);
    }
    fm_assert(farthest > 0);
}

// From the npc's arrival at cover, by the wall's north end, the threat walks north 2 px per frame. The npc walks
// along the face toward canonical, never in the threat's shots, and steps out after standing hidden for 2 s.
void test_cover_script_walking_threat(point hidden)
{
    using state = Cover::Script::status::state;
    cover_scene s;
    for (auto frames = 0u; s.npc->position() != hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
    }
    const auto& c = *s.status().cover;
    const auto canonical = c.canonical;
    const auto toward = Vector3i(canonical).y() - Vector3i(hidden).y();
    fm_assert(toward != 0);
    auto standing = 0u, walking = 0u;
    auto last = hidden;
    for (;;)
    {
        s.move_threat(s.threat->position() + Vector2i{0, -2});
        s.step();
        const auto st = s.status().st;
        if (st == state::to_peek)
            break;
        fm_assert(st == state::hidden || st == state::to_cover);
        (st == state::hidden ? standing : walking)++;
        fm_assert(standing < 2*s.fps + 2 && walking < s.fps);
        const auto& cover = *s.status().cover;
        fm_assert(cover.canonical == canonical);
        last = s.npc->position();
        fm_assert(Vector3i(last).x() == Vector3i(hidden).x());
        fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, last, body, s.npc->id));
    }
    fm_assert(standing + 2 >= 2*s.fps);
    // It moved toward canonical, and no farther.
    const auto moved = Vector3i(last).y() - Vector3i(hidden).y();
    fm_assert(walking > 0 && moved*toward > 0 && Math::abs(moved) <= Math::abs(toward));
}

// The npc's cover and peek spots in a cover_scene made with these arguments, after asserting that
// the threat sees the gun at the peek spot and not with the peek 1 px shorter. gun_offset is as in
// cover_scene.
cover_cycle peek_with_gun(Optional<int> gun_offset, const Optional<point>& other_pos = {}, Vector2ui npc_size = body,
                          u32 max_cover_end_dist = Cover::Script::options{}.max_cover_end_dist)
{
    cover_scene s{point{ch, {12, 8}, {}}, gun_offset, other_pos, npc_size};
    Cover::Script::set_options(*s.npc, {.max_cover_end_dist = max_cover_end_dist});
    const auto hidden = s.next_stop();
    // The peek is along y, so the default is half of bbox_size.y(). find_peek_pos() reads bbox_size
    // at hidden, and each walk turns the npc, which rotates bbox_size.
    const auto offset = gun_offset ? *gun_offset : (int)s.npc->bbox_size.y()/2;
    (void)s.stay(2*s.fps);
    const auto peek = s.next_stop();
    const auto peek_offset = Vector3i(peek).xy() - Vector3i(hidden).xy();
    fm_assert(peek_offset.x() == 0 && peek_offset.y() != 0);
    const auto side = peek_offset.y() > 0 ? 1 : -1;
    const auto threat = s.threat->position();
    fm_assert(s.seen_from(threat, gun_at(peek, threat, offset)));
    fm_assert(!s.seen_from(threat, gun_at(peek - Vector2i{0, side}, threat, offset)));
    return { hidden, peek };
}

// The npc faces the threat in the east, and north is -y, so its right is +y. Compared with a gun at
// its center, a gun to its right shortens the peek to its right and lengthens the one to its left,
// and a gun to its left does the reverse. The default is half the body's width to its right, which
// peek_with_gun tells from half its depth, since a 30 by 24 px body's two differ.
void test_cover_script_gun_offset()
{
    constexpr auto right = 1, left = -1;
    const auto hidden = peek_with_gun(0, {}, body, 0).hidden;
    // A critter stands 1 px past the body at hidden on the side not tested.
    const auto peek_dist = [&](int offset, int side) {
        const auto c = peek_with_gun(offset, hidden - Vector2i{0, side*((int)body.y() + 1)}, body, 0);
        fm_assert(c.hidden == hidden);
        const auto dy = Vector3i(c.peek).y() - Vector3i(c.hidden).y();
        fm_assert(dy*side > 0);
        return Math::abs(dy);
    };
    const auto r0 = peek_dist(0, right), l0 = peek_dist(0, left);
    const auto r7 = peek_dist(7, right), l7 = peek_dist(7, left);
    const auto r11 = peek_dist(-11, right), l11 = peek_dist(-11, left);
    fm_assert(r7 < r0 && r0 < r11);
    fm_assert(l7 > l0 && l0 > l11);

    const auto d = peek_with_gun({}, {}, body, 0);
    fm_assert(d.hidden == hidden);
    fm_assert(d.peek == peek_with_gun((int)body.y()/2, {}, body, 0).peek);
    fm_assert(Vector3i(d.peek).y() > Vector3i(hidden).y());
    (void)peek_with_gun({}, {}, Vector2ui{30, 24}, 0);
}

// A critter stands 1 px past the body at the npc's peek spot, on the far side from the cover. The
// peek distance there, 44 px, is no multiple of find_peek_pos's step of half the body, so the first
// step past it is blocked, and the npc still peeks from that spot.
void test_cover_script_peek_beside_critter()
{
    const auto c = peek_with_gun({}, {}, body, 0);
    const auto side = Vector3i(c.peek).y() > Vector3i(c.hidden).y() ? 1 : -1;
    const auto c2 = peek_with_gun({}, c.peek + Vector2i{0, side*((int)body.y() + 1)}, body, 0);
    fm_assert(c2.hidden == c.hidden && c2.peek == c.peek);
}

// Whether a ray from threat reaches the gun of a body centered on pos, where the 3-argument
// make_cover_script puts it for a cover spot with its axis along x.
bool gun_seen(world& w, point threat, point pos)
{
    Grid::Pass::Pool pool{Pass::Params{8, pass_mode::shoot_through}};
    return raycast(w, threat, gun_at(pos, threat, (int)body.y()/2), 0, pool, Search::without_critters).success;
}

// Checks the walk from spot to its peek with the default gun point, cover script and threat at threat_pos.
// The threat sees the gun at the peek spot, and not at spot or 1 px back toward it.
Vector2i peek_walk(world& w, const Cover::Point::spot& spot, point threat_pos)
{
    rebuild(w);
    const auto threat = add_critter(w, threat_pos);
    const auto npc = add_critter(w, spot.pos);
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);
    Cover::Script::set_options(*npc, {.max_cover_end_dist = 0});
    const auto p = Cover::Script::find_peek(*npc, spot);
    w.finish_scripts();
    fm_assert(p);
    const auto& peek = *p;
    const auto d = Vector3i(peek.pos).xy() - Vector3i(spot.pos).xy();
    const auto back = Math::sign(d);
    fm_assert(gun_seen(w, threat_pos, peek.pos));
    fm_assert(!gun_seen(w, threat_pos, peek.pos - back) && !gun_seen(w, threat_pos, spot.pos));
    return d;
}

// A 64 px pillar, and a spot flush against its west face, 48 px north of its south-west corner.
// The threat stands 4 tiles to the south-east. The gun's ray to the threat clears that corner after
// about 23 px of a walk south, 27 px west and 18 px south-west, so the npc peeks south-west.
void test_cover_script_peeks_diagonally()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {8, 8}, {64, 64});
    const Cover::Point::spot spot{point{ch, {7, 8}, {20, -16}}, {1, 0}};
    const auto threat = spot.pos + Vector2i{256, 256};
    const auto d = peek_walk(w, spot, threat);
    fm_assert(d.x() < 0 && d.y() == -d.x());
    for (auto i = 1; i*i <= 2*d.y()*d.y(); i++)
    {
        fm_assert(!gun_seen(w, threat, spot.pos + Vector2i{0, i}));
        fm_assert(!gun_seen(w, threat, spot.pos - Vector2i{i, 0}));
    }
}

// An L: a wall 192 px long from north to south, and one 32 px long west from its south end. The
// spot is in the corner, flush against both, with its axis toward the long wall in the east. The
// threat stands 2 tiles east and 4 tiles south, so the short wall hides the gun, and only a walk
// west or north-west clears it, the west one sooner.
void test_cover_script_peeks_from_corner()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {8, 7}, {16, 192});
    add_blocker(w, {8, 8}, {32, 16}, {-24, 24});
    const Cover::Point::spot spot{point{ch, {8, 8}, {-20, 4}}, {1, 0}};
    const auto d = peek_walk(w, spot, spot.pos + Vector2i{128, 256});
    fm_assert(d.x() < 0 && d.y() == 0);
}

// The one of the 8 rotations nearest v's direction, from v's angle clockwise from north, which is
// -y. The angle must lie at least 1° from a boundary between two of them, so that atan2's rounding
// can't change the result.
rotation nearest_of_8(Vector2i v)
{
    const auto octants = std::atan2((double)v.x(), (double)-v.y()) / (Math::Constants<double>::pi()/4);
    const auto k = std::round(octants);
    fm_assert(.5 - std::abs(octants - k) >= 1./45);
    return rotation((u8)(((int)k + 8) % 8));
}

// The npc's gun is 23 px to its left, and a critter stands 1 px north of the body at hidden, so the
// npc peeks past the wall's south end. Half a second after it arrives there, the threat moves to 13
// px east and 3 px north of the wall's south-east corner, where the same gun spot is still the
// first the threat sees. The npc stays, faces the threat's new direction until its 2 s out are up,
// and casts two rays, to its gun and its cover, only in the update after the move, never searching.
void test_cover_script_faces_threat()
{
    constexpr auto gun_offset = -23;
    const auto hidden = peek_with_gun(0, {}, body, 0).hidden;
    const auto north = hidden - Vector2i{0, (int)body.y() + 1};
    const auto peek = peek_with_gun(gun_offset, north, body, 0).peek;
    cover_scene s{point{ch, {12, 8}, {}}, gun_offset, north};
    // From threat_pos below, the threat could walk around the wall's end.
    Cover::Script::set_options(*s.npc, {.max_cover_end_dist = 0, .threat_reach = 0});
    for (auto frames = 0u; s.npc->position() != peek; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
    }
    const auto r1 = nearest_of_8(s.threat->position() - peek);
    fm_assert(s.npc->r == r1);
    const auto out = s.fps/2;
    // The npc's arrival moved it, so the update after it casts a ray to its gun.
    s.step();
    const auto t0 = s.status();
    const auto& c0 = *t0.cover;
    const auto& p0 = *c0.peek;
    const auto threat0 = s.threat->position();
    fm_assert(p0.gun_ray_from == threat0);
    fm_assert(p0.gun == gun_at(peek, threat0, gun_offset));
    for (auto k = 1u; k < out; k++)
    {
        s.step();
        fm_assert(s.npc->position() == peek && s.npc->r == r1);
        fm_assert_equal(t0.counters.num_rays, s.status().counters.num_rays);
    }

    const point threat_pos{ch, {7, 9}, {21, -19}};
    s.move_threat(threat_pos);
    const auto r2 = nearest_of_8(threat_pos - peek);
    fm_assert(r2 != r1);
    const auto gun2 = gun_at(peek, threat_pos, gun_offset);
    fm_assert(gun2 != p0.gun);
    auto frames = 0u;
    for (;;)
    {
        s.step();
        const auto t = s.status();
        fm_assert_equal(t0.counters.num_searches, t.counters.num_searches);
        fm_assert_equal(t0.counters.num_rays + 1, t.counters.num_rays);
        fm_assert_equal(t0.counters.num_body_checks + 1, t.counters.num_body_checks);
        if (s.npc->position() != peek)
            break;
        fm_assert(s.npc->r == r2);
        const auto& c = *t.cover;
        const auto& p = *c.peek;
        fm_assert(p.gun_ray_from == threat_pos && p.gun == gun2);
        fm_assert(++frames <= 2*s.fps + 2);
    }
    // As in test_cover_script, a wait may end a frame early or late. The update in which the wait
    // runs out starts the walk back without a move, so frames counts it.
    const auto standing = out + frames;
    fm_assert(standing + 2 >= 2*s.fps && standing <= 2*s.fps + 2);
}

using state = Cover::Script::status::state;
using counters = Cover::Script::counters;

// The npc of cover_scene hides at the wall and stays without searching while the threat walks east 1 px per frame.
// When the threat moves north-west of the wall, the npc retreats at once and hides at cover its search finds.
void test_cover_script_hidden_checks(u32 threat_reach)
{
    cover_scene s;
    fm_assert(!Cover::Script::get_status(*s.threat));
    Cover::Script::set_options(*s.npc, {.threat_reach = threat_reach});
    s.step_until(state::hidden);
    const auto hidden = s.npc->position();
    const auto t0 = s.status();
    fm_assert(t0.cover);
    const auto& c0 = *t0.cover;
    fm_assert(c0.pos == hidden && !c0.peek);
    fm_assert_equal(1u, t0.counters.num_searches);
    fm_assert_equal(1u, t0.counters.num_dijkstra_calls);
    // The npc tests its new cover against reach_positions() over one or more updates.
    fm_assert(s.step_until_unchanged(&counters::num_body_checks) > 0);
    const auto t1 = s.status();
    fm_assert(s.npc->position() == hidden && t1.st == state::hidden);
    for (auto k = 0u; k < 10; k++)
    {
        s.step();
        fm_assert_equal(t1.counters.num_body_checks, s.status().counters.num_body_checks);
    }
    for (auto k = 1u; k <= 15; k++)
    {
        s.move_threat(s.threat->position() + Vector2i{1, 0});
        s.step();
        const auto t = s.status();
        fm_assert(s.npc->position() == hidden && t.st == state::hidden);
        fm_assert_equal(1u, t.counters.num_searches);
        fm_assert_equal(t0.counters.num_rays, t.counters.num_rays);
        fm_assert_equal(t1.counters.num_body_checks + 2*k, t.counters.num_body_checks);
        fm_assert_equal(1u, t.counters.num_dijkstra_calls);
    }

    const point threat_pos{ch, {2, 4}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.step();
    s.finish_search();
    const auto t = s.status();
    fm_assert_equal(2u, t.counters.num_searches);
    // the first search's, the retreat's and the second search's
    fm_assert(t.counters.num_dijkstra_calls >= 3);
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(c.pos != hidden);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, c.pos, body, s.npc->id));
}

using hold_phase = Cover::Script::options::hold_phase;

// A closed door1 at tile, with bbox_size and bbox_offset in place of door1's bbox when bbox_size is given.
bptr<scenery> add_closed_door(world& w, local_coords tile, Optional<Vector2ub> bbox_size = {},
                              Vector2b bbox_offset = {})
{
    auto proto = loader.scenery("door1");
    proto.pass = pass_mode::blocked;
    proto.frame = (u16)(proto.atlas->info().nframes - 1);
    if (bbox_size)
    {
        proto.bbox_size = *bbox_size;
        proto.bbox_offset = bbox_offset;
    }
    auto door = w.make_scenery(w.make_id(), {ch, tile}, move(proto));
    fm_assert(door->scenery_type() == scenery_type::door && door->is_dynamic());
    return door;
}

// Opens a door that add_closed_door made. That moves max_pass_gen().
void open_door(world& w, const bptr<scenery>& doorʹ)
{
    auto& door = static_cast<door_scenery&>(*doorʹ);
    auto i = door.index();
    const auto pass_gen = w.max_pass_gen(ch, 0);
    fm_assert(door.activate(i));
    for (auto n = 0u; door.active; n++)
    {
        fm_assert(n < 100);
        door.update(doorʹ, i, Second);
    }
    fm_assert(door.pass == pass_mode::pass && w.max_pass_gen(ch, 0) > pass_gen);
}

// cover_scene's npc, held hidden or exposed, stays without a body check while nothing changes. Its wall then goes
// away, or with door becomes a closed door that later opens. The threat stands still, and the npc flees.
void test_cover_script_cover_opens(hold_phase hold, bool door)
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.hold = hold});
    const auto st = hold == hold_phase::hidden ? state::hidden : state::exposed;
    s.step_until(st);
    const auto pos = s.npc->position();
    const auto stays = [&] {
        (void)s.step_until_unchanged(&counters::num_body_checks);
        const auto t0 = s.status();
        fm_assert(t0.st == st && s.npc->position() == pos);
        for (auto k = 0u; k < 10; k++)
        {
            s.step();
            const auto t = s.status();
            fm_assert(t.st == st && s.npc->position() == pos);
            fm_assert_equal(t0.counters.num_body_checks, t.counters.num_body_checks);
        }
    };
    stays();
    s.w[ch].remove_object(*s.wall, s.wall->index());
    if (door)
    {
        const auto d = add_closed_door(s.w, {7, 8}, Vector2ub{16, 96});
        rebuild(s.w);
        const auto n = s.status().counters.num_body_checks;
        s.step();
        fm_assert(s.status().st == st && s.npc->position() == pos);
        fm_assert(s.status().counters.num_body_checks > n);
        stays();
        open_door(s.w, d);
    }
    else
        rebuild(s.w);
    fm_assert(s.seen_from(s.threat->position(), pos));
    s.step();
    const auto t = s.status();
    fm_assert(t.st == state::find_retreat || t.st == state::retreat);
}

// cover_scene's npc walks to its cover, or from it to its peek spot, and the wall goes away on the way. The
// threat stands still, and the npc flees.
void test_cover_script_walk_cover_removed(state walk)
{
    cover_scene s;
    s.step_until(walk);
    s.step();
    fm_assert(s.status().st == walk);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    s.step();
    const auto t = s.status();
    fm_assert(t.st == state::find_retreat || t.st == state::retreat);
}

// cover_scene's npc walks to cover, and a critter appears on the cover spot. With threat_moves, the threat also
// moves 1 px. In the next update the npc tests its path, finds the critter and stops over a tile short of it.
void test_cover_script_critter_blocks_path(bool threat_moves)
{
    cover_scene s;
    s.step();
    s.finish_search();
    const auto t0 = s.status();
    fm_assert(t0.st == state::to_cover && t0.cover);
    const auto pos = t0.cover->pos;
    fm_assert(point::distance(s.npc->position(), pos) > 2*tile_size_xy);
    add_critter(s.w, pos);
    if (threat_moves)
        s.move_threat(s.threat->position() + Vector2i{1, 0});
    s.step();
    fm_assert(s.status().st == state::seek);
    fm_assert(point::distance(s.npc->position(), pos) > tile_size_xy);
}

// cover_scene's npc stands in st at its first cover, and with critter_moves another critter moves every update.
// The threat moves where the wall hides the spot and a point 48 px west sees it. The npc hides behind block {3,3}.
void test_cover_script_reach_position_sees_cover_spot(state st, bool critter_moves, u32 threat_reach)
{
    cover_scene s;
    add_blocker(s.w, {3, 3}, {64, 64});
    rebuild(s.w);
    Cover::Script::set_options(*s.npc, {.hold = st == state::hidden ? hold_phase::hidden : hold_phase::none,
                                        .threat_reach = threat_reach});
    s.step_until(state::hidden);
    const auto t0 = s.status();
    fm_assert(t0.cover);
    const auto& c0 = *t0.cover;
    fm_assert(s.npc->position() == c0.pos);
    const point threat_pos{ch, {8, 9}, {-28, 12}};
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, c0.pos, body, s.npc->id));
    fm_assert(!is_safe_from_shots_at(s.w, threat_pos - Vector2i{48, 0}, s.threat->id, c0.pos, body, s.npc->id));
    s.step_until(st);
    if (critter_moves)
        s.moving_critter = add_critter(s.w, point{ch, {14, 1}, {}});
    s.move_threat(threat_pos);
    // A peeking npc makes no search until it walks back and hides.
    for (auto k = 0u; s.status().st != state::hidden; k++)
    {
        fm_assert(k < 6*s.fps);
        s.step();
        fm_assert_equal(t0.counters.num_searches, s.status().counters.num_searches);
    }
    fm_assert((*s.status().cover).pos == c0.pos);
    for (auto k = 0u; s.status().st == state::hidden; k++)
    {
        fm_assert(k < s.fps);
        s.step();
    }
    fm_assert(s.status().st == state::search);
    s.finish_search();
    const auto t = s.status();
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(point::distance(c.canonical, point{ch, {3, 3}, {}}) < tile_size_xy);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, c.pos, body, s.npc->id));
    (void)s.step_until_unchanged(&counters::num_body_checks);
    const auto t1 = s.status();
    for (auto k = 0u; k < s.fps/2; k++)
    {
        s.step();
        fm_assert_equal(t.counters.num_searches, s.status().counters.num_searches);
        fm_assert_equal(t1.counters.num_body_checks, s.status().counters.num_body_checks);
    }
}

// The npc of cover_scene steps through hold's values, staying put 4 s in each held phase. It steps
// out when hold becomes exposed, peeks for its whole 2 s out once hold is none, and, held hidden
// again, still walks to new cover when the threat moves to where it sees hidden.
void test_cover_script_holds_hidden(point hidden, point peek)
{
    cover_scene s;
    const auto stays_at = [&](point pos, state st) {
        for (auto k = 0u; k < 4*s.fps; k++)
        {
            s.step();
            fm_assert(s.npc->position() == pos && s.status().st == st);
        }
    };
    Cover::Script::set_options(*s.npc, {.hold = hold_phase::hidden});
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    stays_at(hidden, state::hidden);

    Cover::Script::set_options(*s.npc, {.hold = hold_phase::exposed});
    s.step();
    fm_assert(s.status().st == state::to_peek);
    s.step_until(peek);
    stays_at(peek, state::exposed);

    Cover::Script::set_options(*s.npc, {});
    // As in test_cover_script_faces_threat.
    const auto frames = s.stay(2*s.fps + 3);
    fm_assert(frames + 2 >= 2*s.fps);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);

    Cover::Script::set_options(*s.npc, {.hold = hold_phase::hidden});
    const point threat_pos{ch, {2, 4}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.step();
    s.finish_search();
    const auto t = s.status();
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(c.pos != hidden);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == c.pos);
    stays_at(c.pos, state::hidden);
}

// The npc of cover_scene, held exposed from the start, hides at hidden for one update and steps
// out to peek. Half a second later the threat moves as in test_cover_script_flanked, and the npc
// leaves for the cover its search finds, hides there for one update and steps out again.
// Held hidden from there, it walks back to the new cover and stays.
void test_cover_script_holds_exposed(point hidden, point peek)
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.hold = hold_phase::exposed});
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.step();
    fm_assert(s.status().st == state::to_peek);
    s.step_until(peek);
    for (auto k = 0u; k < s.fps/2; k++)
    {
        s.step();
        fm_assert(s.npc->position() == peek && s.status().st == state::exposed);
    }

    const point threat_pos{ch, {2, 8}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.step();
    s.finish_search();
    fm_assert(s.status().st == state::to_cover);
    const auto& c = *s.status().cover;
    const auto cover = c.pos;
    fm_assert(cover != hidden);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == cover);
    s.step();
    fm_assert(s.status().st == state::to_peek);
    s.step_until(state::exposed);
    const auto peek2 = s.npc->position();
    fm_assert(peek2 != cover);

    Cover::Script::set_options(*s.npc, {.hold = hold_phase::hidden});
    s.step();
    fm_assert(s.status().st == state::to_cover);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == cover);
    for (auto k = 0u; k < 4*s.fps; k++)
    {
        s.step();
        fm_assert(s.npc->position() == cover && s.status().st == state::hidden);
    }
}

// The npc of cover_scene, held hidden at hidden, is sent to peek from there and stays out 4 s,
// since the order moves hold to exposed. Sent back to cover, it stays hidden 4 s.
void test_cover_script_hold_follows_orders(point hidden, point peek)
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.hold = hold_phase::hidden});
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    Array<Cover::Point::spot> spots;
    Cover::Script::list_spots(*s.npc, spots);
    const auto& c = *s.status().cover;
    fm_assert(!spots.isEmpty() && spots[0].pos == c.canonical);
    const auto stays_at = [&](point pos, state st) {
        for (auto k = 0u; k < 4*s.fps; k++)
        {
            s.step();
            fm_assert(s.npc->position() == pos && s.status().st == st);
        }
    };

    fm_assert(Cover::Script::send_to_peek(*s.npc, spots[0]));
    s.step_until(peek);
    stays_at(peek, state::exposed);

    fm_assert(Cover::Script::send_to_cover(*s.npc, spots[0]));
    s.step_until(hidden);
    stays_at(hidden, state::hidden);
}

// The world advances 10 s without updating the npc of cover_scene, once while it hides and once as it
// leaves to peek. Each phase still lasts 2 s of updates.
void test_cover_script_missed_updates(point hidden, point peek)
{
    cover_scene s;
    const auto updates_in = [&](state st) {
        auto frames = 0u;
        for (; s.status().st == st; frames++)
        {
            fm_assert(frames < 60*s.fps);
            s.step();
        }
        return frames;
    };
    const auto near_2s = [&](u32 n) { return n + 2 >= 2*s.fps && n <= 2*s.fps + 2; };

    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.w.advance_game_time(10*Second);
    fm_assert(near_2s(updates_in(state::hidden)));

    fm_assert(s.status().st == state::to_peek && s.npc->position() == hidden);
    s.w.advance_game_time(10*Second);
    s.step_until(state::exposed);
    fm_assert(s.npc->position() == peek);
    fm_assert(near_2s(updates_in(state::exposed)));
}

// Half a second after the npc reaches peek, the threat moves west of the wall and sees the cover spot. The npc
// retreats at once and hides behind the wall's east face, found by its search on the way.
void test_cover_script_flanked(point hidden, point peek)
{
    cover_scene s;
    s.step_until(peek);
    for (auto k = 0u; k < s.fps/2; k++)
        s.step();
    fm_assert(s.npc->position() == peek);
    const auto t0 = s.status();
    fm_assert(t0.st == state::exposed && t0.cover);
    const auto& c0 = *t0.cover;
    fm_assert(c0.pos == hidden && c0.peek);
    const auto& p0 = *c0.peek;
    fm_assert(p0.pos == peek);

    const point threat_pos{ch, {2, 8}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.step();
    fm_assert(s.status().st == state::retreat);
    s.finish_search();
    const auto t = s.status();
    fm_assert_equal(t0.counters.num_searches + 1, t.counters.num_searches);
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(Vector3i(c.pos).x() > Vector3i(hidden).x());
    fm_assert(s.npc->position() != peek);
    const auto cover = c.pos;
    // A walk that is blocked would send the npc to seek.
    for (auto frames = 0u; s.status().st != state::hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        fm_assert(s.status().st == state::to_cover);
        s.step();
    }
    fm_assert(s.npc->position() == cover);
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, cover, body, s.npc->id));
}

// As test_cover_script_flanked, with the threat north of the wall, where nothing in the chunk hides the npc. The
// npc walks at once to a spot over 3 tiles farther from the threat.
void test_cover_script_flanked_retreat(point peek, u8 npc_z_offset = 0, u8 threat_z_offset = 0)
{
    cover_scene s{point{ch, {12, 8}, {}, threat_z_offset}};
    auto i = s.npc->index();
    s.npc->teleport_to(i, point::from_coord(s.npc->coord, s.npc->offset, npc_z_offset), rotation_COUNT);
    peek = point::from_coord(peek.coord(), peek.offset(), npc_z_offset);
    s.step_until(peek);
    for (auto k = 0u; k < s.fps/2; k++)
        s.step();
    const auto t0 = s.status();
    fm_assert(t0.st == state::exposed);

    const point threat_pos{ch, {7, 1}, {}, threat_z_offset};
    s.move_threat(threat_pos);
    const auto& c0 = *t0.cover;
    fm_assert(s.seen_from(threat_pos, c0.pos));
    s.step();
    fm_assert(s.status().st == state::retreat);
    s.finish_search();
    s.step_until(state::seek);
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
    const auto dist = [&](point p) { return std::sqrt((double)point::distance_squared(p, threat_pos)); };
    fm_assert(dist(s.npc->position()) - dist(peek) > 3*tile_size_xy);
    fm_assert(s.npc->z_offset == npc_z_offset);
}

// Adds three blockers north, east and south of the cover behind cover_scene's wall's east face, and
// returns the south one. With the wall they close every way there, since each gap they leave is
// narrower than the body, and the east one starts 10 px below the north one, so that the searches
// below reach the cover east of it after the walled-in cover.
bptr<scenery> wall_in_east_cover(world& w)
{
    add_blocker(w, {8, 7}, {58, 16}, {-31, 0});
    add_blocker(w, {8, 8}, {16, 126}, {-10, 17});
    auto south = add_blocker(w, {8, 9}, {58, 16}, {-31, 7});
    rebuild(w);
    return south;
}

// For scenes with wall_in_east_cover. needs_peek and threat_reach would skip walled-in spots before their Dijkstra
// search, which the tests count.
Cover::Script::options walled_in_options()
{
    auto o = Cover::Script::options{};
    o.threat_reach = 0;
    o.needs_peek = false;
    return o;
}

bool walled_in(point pos)
{
    const auto v = Vector3i(pos).xy();
    const auto h = Vector2i(body)/2;
    return v.x() - h.x() >= 456 && v.x() + h.x() <= 494 && v.y() - h.y() >= 456 && v.y() + h.y() <= 575;
}

// As in test_cover_script_flanked, with wall_in_east_cover's blockers added at peek. Measured from the
// retreat's end, the spot east of the blockers comes first, and the npc tries no walled-in spot.
void test_cover_script_flanked_searches_from_retreat_end(point peek)
{
    const point west{ch, {2, 8}, {}};
    cover_scene s;
    s.step_until(peek);
    for (auto k = 0u; k < s.fps/2; k++)
        s.step();
    const auto t0 = s.status();
    fm_assert(t0.st == state::exposed);
    wall_in_east_cover(s.w);

    s.move_threat(west);
    const auto r = find(s.w, peek, west, 5*tile_size_xy, 8, body, Search::never_continue, false,
                        Cover::Script::options{}.octants);
    fm_assert(r.found && walled_in(r.pos));
    s.step();
    s.finish_search();
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
    fm_assert(s.npc->position() != peek);
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover);
    // the retreat's and the cover's
    fm_assert_equal(t0.counters.num_dijkstra_calls + 2, t1.counters.num_dijkstra_calls);
    const auto& c1 = *t1.cover;
    fm_assert(Vector3i(c1.pos).x() - (int)body.x()/2 >= 510);
    s.step_until(c1.pos);
    fm_assert(s.status().st == state::hidden);
    fm_assert(!s.seen_from(west, c1.pos));
}

// The threat stands on the wall's west side from the start, with wall_in_east_cover's blockers. The npc's first
// search, from its start, finds the walled-in cover first and, with no path there, takes the next spot with one.
void test_cover_script_seek_no_path()
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west};
    Cover::Script::set_options(*s.npc, walled_in_options());
    wall_in_east_cover(s.w);
    const auto t0 = s.status();
    const auto r = find(s.w, s.npc->position(), west, 5*tile_size_xy, 8, body, Search::never_continue, false,
                        Cover::Script::options{}.octants);
    fm_assert(r.found && walled_in(r.pos));
    s.step();
    fm_assert(s.status().counters.num_dijkstra_calls - t0.counters.num_dijkstra_calls <= 1);
    s.finish_search();
    const auto t1 = s.status();
    fm_assert_equal(t0.counters.num_searches + 1, t1.counters.num_searches);
    fm_assert(t1.st == state::to_cover);
    // Each walled-in spot's failed Dijkstra search and its rerun with critters let through, then the cover's.
    fm_assert_equal(t0.counters.num_dijkstra_calls + 5, t1.counters.num_dijkstra_calls);
    const auto& c1 = *t1.cover;
    fm_assert(Vector3i(c1.pos).x() - (int)body.x()/2 >= 510);
    s.step_until(c1.pos);
    fm_assert(s.status().st == state::hidden);
    fm_assert(!s.seen_from(west, c1.pos));
}

// As in test_cover_script_seek_no_path, but max_cover_end_dist 0 leaves a walled-in spot per cell by the wall.
// can_move_straight_to_listed_spot() ties them to the first, which had no path, so the search tries no other.
void test_cover_script_no_path_ties()
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west};
    auto o = walled_in_options();
    o.max_cover_end_dist = 0;
    Cover::Script::set_options(*s.npc, o);
    wall_in_east_cover(s.w);
    const auto t0 = s.status();
    Array<Cover::Point::spot> spots;
    Cover::Script::list_spots(*s.npc, Cover::Point::query{s.npc->position(), body, west, 5*tile_size_xy, o.octants}, spots);
    fm_assert(count_if(spots, [](const Cover::Point::spot& x) { return walled_in(x.pos); }) > 2);
    s.step();
    s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 3, t1.counters.num_dijkstra_calls);
    const auto& c1 = *t1.cover;
    fm_assert(Vector3i(c1.pos).x() - (int)body.x()/2 >= 510);
}

struct no_path_search
{
    Cover::Script::status before;
    bptr<scenery> south;
};

// test_cover_script_seek_no_path's scene and options, for a cover_scene built with the threat there, up to the
// update that reruns the failed Dijkstra search to the nearest walled-in spot. Returns the status from before.
no_path_search start_no_path_search(cover_scene& s)
{
    Cover::Script::set_options(*s.npc, walled_in_options());
    const auto before = s.status();
    auto south = wall_in_east_cover(s.w);
    for (auto frames = 0u; s.status().counters.num_dijkstra_calls == before.counters.num_dijkstra_calls; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
        fm_assert(s.status().st == state::search);
    }
    fm_assert_equal(before.counters.num_dijkstra_calls + 1, s.status().counters.num_dijkstra_calls);
    s.step();
    fm_assert(s.status().st == state::search);
    fm_assert_equal(before.counters.num_dijkstra_calls + 2, s.status().counters.num_dijkstra_calls);
    return { before, move(south) };
}

// Two scenes of start_no_path_search, in one of which the threat then moves to `to`. In the same octant the next
// update lists the search's tile again. In another the search starts over and skips the spot with no path.
void test_cover_script_no_path_threat_moves(point to, bool same_octant)
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west}, still{west};
    const auto start = s.npc->position();
    fm_assert(same_octant == (Cover::Point::nearest_octant(Vector2(to - start)) == Cover::Point::nearest_octant(Vector2(west - start))));
    const auto t0 = start_no_path_search(s).before;
    (void)start_no_path_search(still);
    const auto num_calls = s.status().counters.num_find_cover_point_calls;
    const auto still_num_calls = still.status().counters.num_find_cover_point_calls;
    s.move_threat(to);
    s.step();
    still.step();
    if (same_octant)
        fm_assert_equal(still.status().counters.num_find_cover_point_calls - still_num_calls + 1,
                        s.status().counters.num_find_cover_point_calls - num_calls);
    else
        fm_assert(s.status().search.tile < still.status().search.tile);
    s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover);
    // Each walled-in spot gets one failed Dijkstra search and its rerun.
    fm_assert_equal(t0.counters.num_dijkstra_calls + 5, t1.counters.num_dijkstra_calls);
    const auto& c1 = *t1.cover;
    fm_assert(Vector3i(c1.pos).x() - (int)body.x()/2 >= 510);
    fm_assert(!s.seen_from(to, c1.pos));
}

// The search's canonical spot with the threat at p2. With `moves`, the threat starts at p1 and moves to p2 once
// the search cast a ray, and with `reset_options` set_options is called right after the move.
point canonical_after_threat_moves(bool moves, bool reset_options)
{
    world w;
    const chunk_coords_ c1{1, 0, 0};
    add_ground(w);
    add_ground(w, c1);
    for (const auto y : {u8{1}, u8{4}, u8{7}})
        add_blocker(w, global_coords{c1, {12, y}}, {16, 200}, {16, 0});
    add_blocker(w, global_coords{c1, {12, 9}}, {16, 88}, {16, 0});
    const auto p1 = at_px({2088, 258}), p2 = at_px({2088, 620});
    auto threat = add_critter(w, moves ? p1 : p2);
    auto npc = add_critter(w, at_px({128, 512}));
    w.init_scripts();
    astar A;
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8, 0), npc);
    const Cover::Script::options opts{.octants = 0, .max_cover_end_dist = 0, .threat_reach = 0,
                                      .last_resort = Cover::Script::options::fallback::none};
    Cover::Script::set_options(*npc, opts);
    const auto fps = npc->atlas->info().fps;
    const auto status = [&] { return *Cover::Script::get_status(*npc); };
    bool moved = !moves;
    for (auto frames = 0u; status().counters.num_searches == 0; frames++)
    {
        fm_assert(frames < 600*fps);
        w.increment_frame_no();
        auto i = npc->index();
        npc->update(npc, i, Second / fps);
        if (const auto t = status(); !moved && t.st == state::search && t.counters.num_rays > 0)
        {
            auto j = threat->index();
            threat->teleport_to(j, p2, rotation_COUNT);
            if (reset_options)
                Cover::Script::set_options(*npc, opts);
            moved = true;
        }
    }
    fm_assert(moved);
    const auto t = status();
    fm_assert(t.cover);
    const auto& c = *t.cover;
    w.finish_scripts();
    return c.canonical;
}

// p2 lies in another octant than p1, seen from the npc. A threat that moves there once the search cast a ray
// leaves the search to find the cover it finds with the threat at p2 from the start, or after set_options.
void test_cover_script_skipped_spot_threat_moves()
{
    const auto fresh = Vector3i(canonical_after_threat_moves(false, false));
    fm_assert_equal(fresh, Vector3i(canonical_after_threat_moves(true, true)));
    fm_assert_equal(fresh, Vector3i(canonical_after_threat_moves(true, false)));
}

// As in start_no_path_search, then the south blocker goes away. The changed pass grids start the search over,
// which forgets that the walled-in spot had no path, and the npc takes it.
void test_cover_script_no_path_opened()
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west};
    auto south = start_no_path_search(s).south;
    const auto o = walled_in_options();
    const auto r = find(s.w, s.npc->position(), west, 5*tile_size_xy, 8, body, Search::never_continue, false,
                        o.octants, o.max_cover_end_dist);
    fm_assert(r.found && walled_in(r.pos));
    const auto gen = s.w.pass_gen();
    s.w[ch].kill_object(*south, south->index());
    fm_assert(s.w.pass_gen() != gen);
    s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover);
    const auto& c1 = *t1.cover;
    // The spot that had no path. The other walled-in one is more than a tile away.
    fm_assert(walled_in(c1.pos) && point::distance(c1.pos, r.pos) < tile_size_xy);
    s.step_until(c1.pos);
    fm_assert(!s.seen_from(west, c1.pos));
}

// As in start_no_path_search, then a blocker appears 8 chunks east, past where a path from the npc can reach. The
// search goes on knowing that the walled-in spots have no path, so it tries neither again.
void test_cover_script_no_path_far_change()
{
    cover_scene s{point{ch, {2, 8}, {}}};
    const auto t0 = start_no_path_search(s).before;
    const auto gen = s.w.pass_gen();
    add_blocker(s.w, global_coords{chunk_coords_{8, 0, 0}, {8, 8}}, {16, 16});
    fm_assert(s.w.pass_gen() != gen);
    s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 5, t1.counters.num_dijkstra_calls);
    const auto& c1 = *t1.cover;
    fm_assert(Vector3i(c1.pos).x() - (int)body.x()/2 >= 510);
}

// Two scenes of start_no_path_search with a closed door far from the npc's paths, which then opens in one.
// That moves max_pass_gen(), so that search tries the walled-in spot once more and ends at the same cover.
void test_cover_script_no_path_door_opens()
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west}, still{west};
    const auto door = add_closed_door(s.w, {1, 14});
    (void)add_closed_door(still.w, {1, 14});
    (void)start_no_path_search(s);
    (void)start_no_path_search(still);
    open_door(s.w, door);
    s.finish_search();
    still.finish_search();
    const auto t = s.status(), t_still = still.status();
    fm_assert(t.st == state::to_cover && t_still.st == state::to_cover);
    fm_assert_equal(t_still.counters.num_dijkstra_calls + 2, t.counters.num_dijkstra_calls);
    const auto& c = *t.cover;
    const auto& c_still = *t_still.cover;
    fm_assert_equal(Vector3i(c_still.pos), Vector3i(c.pos));
}

// As in test_cover_script_seek_no_path, with a critter in place of the south blocker, which then goes away. The
// next search from the npc's start tries the walled-in spots again and ends there.
void test_cover_script_no_path_critter_leaves()
{
    const point west{ch, {2, 8}, {}};
    cover_scene s{west};
    const auto start = s.npc->position();
    auto o = walled_in_options();
    o.hold = Cover::Script::options::hold_phase::hidden;
    o.search_every_move = true;
    Cover::Script::set_options(*s.npc, o);
    const auto south = wall_in_east_cover(s.w);
    const auto blocker = add_critter(s.w, south->position() + Vector2i(south->bbox_offset),
                                     Vector2ui(south->bbox_size));
    s.w[ch].remove_object(*south, south->index());
    rebuild(s.w);
    const auto t0 = s.status();
    s.step();
    s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::to_cover && t1.cover);
    const auto& c1 = *t1.cover;
    fm_assert(!walled_in(c1.pos));
    // Both reruns of the walled-in spots' failed Dijkstra searches find a path.
    fm_assert_equal(t0.counters.num_dijkstra_calls + 5, t1.counters.num_dijkstra_calls);
    s.step_until(state::hidden);
    const auto gen = s.w[ch].pass_gen();
    s.w[ch].kill_object(*blocker, blocker->index());
    fm_assert(s.w[ch].pass_gen() == gen);
    auto i = s.npc->index();
    s.npc->teleport_to(i, start, rotation_COUNT);
    s.move_threat(s.threat->position() + Vector2i{1, 0});
    s.step();
    s.finish_search();
    const auto t2 = s.status();
    fm_assert(t2.st == state::to_cover && t2.cover);
    fm_assert(walled_in(t2.cover->pos));
}

// movement_range::border computes its points again after a blocker appears in a neighbour chunk, and keeps them
// after a critter moves or a farther blocker appears. A pass grid marked stale shows whether it computed them.
void test_movement_range_cache()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    Grid::GridRegistry pools;
    Cover::movement_range range;
    const point threat{ch, {8, 8}, {}};
    constexpr u32 side = 24, reach = 128;
    const auto n = range.border(w, pools, threat, side, reach).size();
    fm_assert(n > 1);
    auto& pool = pools.pass_pool(Pass::Params{astar::default_div_size, side, pass_mode::pass});
    auto g = pool[w[ch]];
    fm_assert(!g.is_marked_stale());

    const auto npc = add_critter(w, point{ch, {4, 4}, {}});
    auto i = npc->index();
    npc->teleport_to(i, point{ch, {5, 4}, {}}, rotation_COUNT);
    g.mark_stale();
    fm_assert_equal(n, range.border(w, pools, threat, side, reach).size());
    fm_assert(g.is_marked_stale());

    const auto radius = (i16)((reach*9/8 + 2*astar::default_div_size)/chunk_size_xy + 2);
    (void)add_blocker(w, global_coords{chunk_coords_{(i16)(radius + 1), 0, 0}, {0, 8}}, {16, 16});
    fm_assert_equal(n, range.border(w, pools, threat, side, reach).size());
    fm_assert(g.is_marked_stale());

    (void)add_blocker(w, global_coords{chunk_coords_{1, 0, 0}, {0, 8}}, {16, 16});
    fm_assert_equal(n, range.border(w, pools, threat, side, reach).size());
    fm_assert(!g.is_marked_stale());
}

// A pass grid marked stale shows that the second movement_range takes its points from the cache. Every threat
// position and body size gets the points it gets without a cache, also after a blocker appears.
void test_movement_range_border_point_cache()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    (void)add_blocker(w, {9, 8}, {16, 16}, {-16, 0});
    Grid::GridRegistry pools;
    Cover::border_point_cache cache;
    Cover::movement_range first, second;
    const point threat{ch, {8, 8}, {}};
    constexpr u32 side = 24, reach = 128;
    const auto n = first.border(w, pools, threat, side, reach, &cache).size();
    fm_assert(n > 1);
    auto g = pools.pass_pool(Pass::Params{astar::default_div_size, side, pass_mode::pass})[w[ch]];
    g.mark_stale();
    fm_assert_equal(n, second.border(w, pools, threat, side, reach, &cache).size());
    fm_assert(g.is_marked_stale());

    const auto check_points = [&](point from, u32 bbox_side) {
        Cover::movement_range uncached;
        const auto expected = uncached.border(w, pools, from, bbox_side, reach);
        for (auto* range : { &first, &second })
        {
            const auto points = range->border(w, pools, from, bbox_side, reach, &cache);
            fm_assert(std::equal(expected.begin(), expected.end(), points.begin(), points.end()));
        }
    };
    const auto check_all_points = [&] {
        for (auto i = 0; i < 13; i++)
            for (const auto bbox_side : { side, 2*side })
                check_points(threat + Vector2i{7*i, -5*i}, bbox_side);
    };
    check_all_points();
    check_points(threat, side);
    (void)add_blocker(w, {7, 8}, {16, 48});
    check_points(threat, side);
    check_all_points();
}

// border() returns a point between the threat and the west face of a 16 px block 48 px east of it, and none
// farther than 128 px from the center of the threat's cell.
void test_movement_range_border_around_block()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    (void)add_blocker(w, {9, 8}, {16, 16}, {-16, 0});
    Grid::GridRegistry pools;
    Cover::movement_range range;
    const point threat{ch, {8, 8}, {}};
    constexpr u32 side = 24, reach = 128;
    const auto t = Vector3i(threat).xy();
    auto num_points_west_of_block = 0u;
    for (const auto& p : range.border(w, pools, threat, side, reach).exceptPrefix(1))
    {
        const auto d = Vector3i(p).xy() - t;
        fm_assert((d - Vector2i{astar::default_div_size/2}).dot() <= (int)(reach*reach));
        num_points_west_of_block += d.x() > 0 && d.x() < 40 && Math::abs(d.y()) < 16;
    }
    fm_assert(num_points_west_of_block > 0);
}

// In open space, reachable_lattice_points returns from, then the 8 positions 32 px around it, row by row, and
// with max_walk_dist 32 the 4 on its axes. A wall cuts off the 3 east of it, where the body fits.
void test_reachable_lattice_points()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    Grid::GridRegistry pools;
    Cover::movement_range range;
    const point threat{ch, {8, 8}, {12, 0}};
    constexpr u32 side = 24, radius = 48, spacing = 32;
    const auto open = range.reachable_lattice_points(w, pools, threat, {}, side, radius, spacing);
    fm_assert_equal(9u, (u32)open.size());
    fm_assert(open[0] == threat);
    auto k = 1u;
    for (auto j = -1; j <= 1; j++)
        for (auto i = -1; i <= 1; i++)
            if (i || j)
                fm_assert(open[k++] == threat + Vector2i{i, j}*(int)spacing);

    const auto near = range.reachable_lattice_points(w, pools, threat, {}, side, radius, spacing, 32);
    fm_assert_equal(5u, (u32)near.size());
    for (const auto& p : near)
        fm_assert((p - threat).product() == 0);

    (void)add_blocker(w, {8, 8}, {6, 192}, {28, 0});
    const auto walled = range.reachable_lattice_points(w, pools, threat, {}, side, radius, spacing);
    fm_assert_equal(6u, (u32)walled.size());
    for (const auto& p : walled)
        fm_assert(Vector3i(p).x() <= Vector3i(threat).x());
}

void test_reachable_lattice_points_around_block()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    (void)add_blocker(w, {8, 8}, {6, 32}, {28, 0});
    Grid::GridRegistry pools;
    Cover::movement_range range, limited;
    const point threat{ch, {8, 8}, {12, 0}};
    constexpr u32 side = 24, radius = 48, spacing = 32;
    const auto behind = threat + Vector2i{32, 0};
    const auto reachable = range.reachable_lattice_points_without_critters(w, pools, threat, side, radius, spacing);
    fm_assert_equal(9u, (u32)reachable.size());
    fm_assert(std::find(reachable.begin(), reachable.end(), behind) != reachable.end());
    const auto near = limited.reachable_lattice_points_without_critters(w, pools, threat, side, radius, spacing, 48);
    fm_assert(std::find(near.begin(), near.end(), behind) == near.end());
    const auto far = limited.reachable_lattice_points_without_critters(w, pools, threat, side, radius, spacing, 4096);
    fm_assert_equal((u32)reachable.size(), (u32)far.size());
    for (auto i = 0u; i < reachable.size(); i++)
        fm_assert(reachable[i] == far[i]);
}

// A closed door where test_reachable_lattice_points puts its wall cuts off the same 3 positions, and all 9 come
// back once the door opens.
void test_reachable_lattice_points_closed_door()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    Grid::GridRegistry pools;
    // A range per function, so that the door opening alone makes each compute its points again.
    Cover::movement_range range, range_without_critters;
    const point threat{ch, {8, 8}, {12, 0}};
    constexpr u32 side = 24, radius = 48, spacing = 32;
    const auto lattice_points_without_critters = [&] {
        auto& r = range_without_critters;
        return r.reachable_lattice_points_without_critters(w, pools, threat, side, radius, spacing);
    };
    const auto door = add_closed_door(w, {8, 8}, Vector2ub{6, 192}, Vector2b{28, 0});
    const auto closed = range.reachable_lattice_points(w, pools, threat, {}, side, radius, spacing);
    fm_assert_equal(6u, (u32)closed.size());
    for (const auto& p : closed)
        fm_assert(Vector3i(p).x() <= Vector3i(threat).x());
    fm_assert_equal(6u, (u32)lattice_points_without_critters().size());
    open_door(w, door);
    fm_assert_equal(9u, (u32)range.reachable_lattice_points(w, pools, threat, {}, side, radius, spacing).size());
    fm_assert_equal(9u, (u32)lattice_points_without_critters().size());
}

// A critter in the gap cuts off the lattice points east of it unless its id is in excluded_blocker_ids, and no
// point of border() or reachable_lattice_points_without_critters(). Without its id the threat blocks the gap too.
void test_movement_range_critter_in_gap()
{
    auto w = world();
    for (i16 y = -1; y <= 1; y++)
        for (i16 x = -1; x <= 1; x++)
            add_ground(w, {x, y, 0});
    (void)add_blocker(w, {8, 8}, {6, 160}, {28, -104});
    (void)add_blocker(w, {8, 8}, {6, 160}, {28, 104});
    Grid::GridRegistry pools;
    Cover::movement_range range;
    const point threat{ch, {8, 8}, {12, 0}}, gap{ch, {8, 8}, {28, 0}}, away{ch, {2, 4}, {}};
    constexpr u32 side = 24, radius = 48, spacing = 32, reach = 128;
    const auto threat_critter = add_critter(w, threat);
    const auto npc = add_critter(w, point{ch, {2, 2}, {}}, {6, 24});
    const auto third_critter = add_critter(w, away, {6, 24});
    const auto move_critter_to = [](const bptr<critter>& c, point pos) {
        auto i = c->index();
        c->teleport_to(i, pos, rotation_COUNT);
    };
    const auto lattice_points = [&](std::array<object_id, 2> excluded_blocker_ids) {
        return range.reachable_lattice_points(w, pools, threat, excluded_blocker_ids, side, radius, spacing);
    };
    const auto lattice_points_without_critters = [&] {
        return range.reachable_lattice_points_without_critters(w, pools, threat, side, radius, spacing);
    };
    const auto num_points_east_of_gap = [&](ArrayView<const point> points) {
        auto n = 0u;
        for (const auto& p : points)
            n += Vector3i(p).x() > Vector3i(gap).x();
        return n;
    };
    // A new movement_range each time, as border() keeps its points while critters move.
    const auto num_border_points_east_of_gap = [&] {
        Cover::movement_range border_range;
        return num_points_east_of_gap(border_range.border(w, pools, threat, side, reach));
    };
    const std::array<object_id, 2> ids{threat_critter->id, npc->id};
    fm_assert_equal(9u, (u32)lattice_points(ids).size());
    fm_assert_equal(0u, num_points_east_of_gap(lattice_points({})));
    fm_assert(num_border_points_east_of_gap() > 0);

    move_critter_to(third_critter, gap);
    fm_assert_equal(6u, (u32)lattice_points(ids).size());
    fm_assert_equal(0u, num_points_east_of_gap(lattice_points(ids)));
    fm_assert(num_border_points_east_of_gap() > 0);
    fm_assert_equal(9u, (u32)lattice_points_without_critters().size());
    fm_assert_equal(0u, num_points_east_of_gap(lattice_points({})));

    move_critter_to(third_critter, away);
    move_critter_to(npc, gap);
    fm_assert_equal(9u, (u32)lattice_points(ids).size());
    fm_assert_equal(6u, (u32)lattice_points({threat_critter->id, 0}).size());
    fm_assert_equal(0u, num_points_east_of_gap(lattice_points({threat_critter->id, 0})));
}

// The npc of cover_scene walks to cover without searching, and with critter_moves another critter moves in every
// update. Once the threat is west of the wall, the npc retreats within two updates and hides behind its east face.
void test_cover_script_walk_checks(point hidden, bool critter_moves)
{
    cover_scene s;
    s.step();
    s.finish_search();
    if (critter_moves)
        s.moving_critter = add_critter(s.w, point{ch, {14, 1}, {}});
    const auto t0 = s.status();
    // Critter steps, the npc's own included, start no LOS check. Once the threat moves, the npc tests its
    // cover and its path in every update.
    auto t1 = t0;
    for (auto k = 1u; k <= 30; k++)
    {
        if (k > 10)
            s.move_threat(s.threat->position() + Vector2i{1, 0});
        s.step();
        const auto t = s.status();
        fm_assert(t.st == state::to_cover && t.cover);
        const auto& c = *t.cover;
        fm_assert(c.pos == hidden);
        fm_assert_equal(1u, t.counters.num_searches);
        fm_assert_equal(t0.counters.num_rays, t.counters.num_rays);
        fm_assert_equal(t1.counters.num_body_checks + (k > 10 ? 2 : 0), t.counters.num_body_checks);
        t1 = t;
    }

    const point threat_pos{ch, {2, 8}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    for (auto k = 0u; s.status().st == state::to_cover; k++)
    {
        fm_assert(k < 2);
        s.step();
    }
    s.finish_search();
    const auto t = s.status();
    fm_assert_equal(2u, t.counters.num_searches);
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(c.pos != hidden);
    for (auto frames = 0u; s.status().st != state::hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        fm_assert(s.npc->position() != hidden);
        s.step();
    }
    fm_assert(s.npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, c.pos, body, s.npc->id));
}

// The npc of cover_scene steps out toward peek. The threat moves 32 px along the wall away from the
// peek side, so the wall hides the gun, and the npc turns to a spot farther along without
// searching. When the threat then moves to the wall's west side, the npc searches and hides behind
// the wall's east face for 2 s.
void test_cover_script_peek_walk_checks(point hidden, point peek)
{
    cover_scene s;
    s.step_until(state::to_peek);
    const auto t0 = s.status();
    fm_assert(t0.cover);
    const auto& c0 = *t0.cover;
    fm_assert(c0.peek);
    const auto& p0 = *c0.peek;
    fm_assert(p0.pos == peek);
    const auto side = Vector3i(peek).y() > Vector3i(hidden).y() ? 1 : -1;
    s.step();
    fm_assert(s.npc->position() != hidden);
    // The npc's own step starts no LOS check.
    s.step();
    fm_assert(s.status().st == state::to_peek);
    fm_assert_equal(t0.counters.num_body_checks, s.status().counters.num_body_checks);
    fm_assert_equal(t0.counters.num_rays, s.status().counters.num_rays);

    const auto threat0 = s.threat->position() + Vector2i{1, 0};
    s.move_threat(threat0);
    fm_assert(s.seen_from(threat0, peek));
    s.step();
    const auto t = s.status();
    fm_assert_equal(t0.counters.num_searches, t.counters.num_searches);
    fm_assert_equal(t0.counters.num_rays + 1, t.counters.num_rays);
    fm_assert_equal(t0.counters.num_body_checks + 1, t.counters.num_body_checks);
    fm_assert(t.st == state::to_peek && t.cover);
    const auto& c = *t.cover;
    fm_assert(c.peek);
    const auto& p = *c.peek;
    fm_assert(p.pos == peek);

    const auto threat1 = s.threat->position() - Vector2i{0, 32*side};
    s.move_threat(threat1);
    fm_assert(!s.seen_from(threat1, peek));
    s.step();
    const auto t1 = s.status();
    fm_assert_equal(t0.counters.num_searches, t1.counters.num_searches);
    fm_assert(t1.st == state::to_peek && t1.cover);
    const auto& c1 = *t1.cover;
    fm_assert(c1.peek);
    const auto& p1 = *c1.peek;
    fm_assert((Vector3i(p1.pos).y() - Vector3i(peek).y())*side > 0);
    fm_assert(s.seen_from(threat1, p1.pos));

    const point threat2{ch, {2, 8}, {}};
    s.move_threat(threat2);
    fm_assert(s.seen_from(threat2, hidden));
    for (auto k = 0u; s.status().st == state::to_peek; k++)
    {
        fm_assert(k < 2);
        s.step();
    }
    s.finish_search();
    const auto t2 = s.status();
    fm_assert_equal(t0.counters.num_searches + 1, t2.counters.num_searches);
    fm_assert(t2.st == state::to_cover && t2.cover);
    const auto& c2 = *t2.cover;
    fm_assert(c2.pos != hidden);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == c2.pos);
    const auto frames = s.stay(2*s.fps + 2);
    fm_assert(frames + 2 >= 2*s.fps);
}

// The npc of cover_scene stands at peek for a second. The threat then moves 32 px along the wall,
// away from the peek side, so the wall hides the cover and the gun, and the npc walks to a spot
// farther along. On the way the threat moves to the wall's west side, and the npc walks to cover
// behind the wall's east face and hides there for its full 2 s, the second left over not counting.
void test_cover_script_peek_again_flanked(point hidden, point peek)
{
    cover_scene s;
    s.step_until(peek);
    for (auto k = 0u; k < s.fps; k++)
        s.step();
    fm_assert(s.npc->position() == peek);
    const auto t0 = s.status();
    fm_assert(t0.st == state::exposed);

    const auto side = Vector3i(peek).y() > Vector3i(hidden).y() ? 1 : -1;
    const auto threat1 = s.threat->position() - Vector2i{0, 32*side};
    s.move_threat(threat1);
    fm_assert(!s.seen_from(threat1, peek) && !s.seen_from(threat1, hidden));
    s.step();
    const auto t1 = s.status();
    fm_assert_equal(t0.counters.num_searches, t1.counters.num_searches);
    fm_assert(t1.st == state::to_peek && t1.cover);
    const auto& c1 = *t1.cover;
    fm_assert(c1.peek);
    const auto& p1 = *c1.peek;
    fm_assert((Vector3i(p1.pos).y() - Vector3i(peek).y())*side > 0);

    const point threat2{ch, {2, 8}, {}};
    s.move_threat(threat2);
    fm_assert(s.seen_from(threat2, hidden));
    s.step();
    s.finish_search();
    const auto t2 = s.status();
    fm_assert_equal(t0.counters.num_searches + 1, t2.counters.num_searches);
    fm_assert(t2.st == state::to_cover && t2.cover);
    const auto& c2 = *t2.cover;
    fm_assert(c2.pos != hidden);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == c2.pos);
    const auto frames = s.stay(2*s.fps + 2);
    fm_assert(frames + 2 >= 2*s.fps);
}

// The threat walks east 1 px per frame past the hidden npc. With search_every_move the npc searches on every move,
// otherwise it tests its body at canonical and cover, and doesn't search. Either way it stays.
void test_cover_script_search_every_move(bool every, u32 threat_reach)
{
    cover_scene s;
    auto o = Cover::Script::options{.search_every_move = every, .threat_reach = threat_reach};
    // Without it, each search would cast peek_spot's rays.
    o.needs_peek = !every;
    Cover::Script::set_options(*s.npc, o);
    s.step_until(state::hidden);
    const auto spot = s.npc->position();
    const auto t0 = s.status();
    auto prev = t0;
    auto is_testing_reach = !every;
    for (auto k = 1u; k <= 15; k++)
    {
        s.move_threat(s.threat->position() + Vector2i{1, 0});
        s.step();
        const auto t = s.status();
        fm_assert(s.npc->position() == spot && t.st == state::hidden);
        fm_assert_equal(t0.counters.num_searches + (every ? k : 0), t.counters.num_searches);
        fm_assert_equal(t0.counters.num_rays, t.counters.num_rays);
        // Without search_every_move, the first moves also test the cover spot against the threat's reach.
        const auto num_body_checks = t.counters.num_body_checks - prev.counters.num_body_checks;
        is_testing_reach &= k == 1 || num_body_checks > 2;
        if (every)
            fm_assert_equal(0u, num_body_checks);
        else if (is_testing_reach)
            fm_assert(num_body_checks > 2);
        else
            fm_assert_equal(2u, num_body_checks);
        fm_assert(t.last_update <= t.max_update && t.max_update <= t.total_update);
        prev = t;
    }
    fm_assert(!is_testing_reach);
    fm_assert(s.status().total_update > t0.total_update);
}

// The npc of cover_scene hides at hidden. The threat moves 7 tiles north of the wall's middle,
// where hidden is in the open and the wall's shadow is too narrow for the body, so the npc finds no
// cover in the chunk and walks to a spot within 5 tiles of hidden that lies more than 3 tiles
// farther from the threat. It starts to search again after 1 s, and faces the threat from the
// update it arrives, also when the threat stands 2 tiles beside it for 3 updates halfway through.
void test_cover_script_retreat(point hidden)
{
    constexpr auto radius = 5*tile_size_xy;
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    const auto t0 = s.status();

    const point threat_pos{ch, {7, 1}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    fm_assert(!find(s.w, hidden, threat_pos, chunk_size_xy, 8).found);
    s.step();
    fm_assert(s.status().st == state::retreat);
    s.finish_search();
    s.step_until(state::seek);
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
    const auto spot = s.npc->position();
    fm_assert(point::distance_squared(spot, hidden) <= (u64)(radius*radius));
    const auto dist = [&](point p) { return std::sqrt((double)point::distance_squared(p, threat_pos)); };
    fm_assert(dist(spot) - dist(hidden) > 3*tile_size_xy);
    const auto r1 = nearest_of_8(threat_pos - spot);
    fm_assert(s.npc->r == r1);
    // toward the chunk's middle, where the threat's x is
    const auto side = Vector3i(spot).x() < Vector3i(threat_pos).x() ? 1 : -1;
    const auto beside = spot + Vector2i{side*2*tile_size_xy, 0};
    const auto r2 = nearest_of_8(beside - spot);
    fm_assert(r2 != r1);

    const auto moved = [&](u32 frame) { return frame >= s.fps/2 && frame < s.fps/2 + 3; };
    auto frames = 0u;
    for (; s.status().st == state::seek; frames++)
    {
        fm_assert(frames <= s.fps + 2);
        if (moved(frames) != moved(frames - 1))
            s.move_threat(moved(frames) ? beside : threat_pos);
        s.step();
        fm_assert(s.npc->position() == spot);
        fm_assert(s.npc->r == (moved(frames) ? r2 : r1));
    }
    fm_assert(frames + 2 >= s.fps);
    fm_assert(s.status().st == state::search);
}

// Halves the npc's speed, so its retreat walk from test_cover_script_retreat's hidden outlasts the search.
void halve_npc_speed(cover_scene& s) { s.npc->speed = 0.5f; }

// As test_cover_script_retreat, until the npc walks to a spot in the wall's shadow. The wall then goes away, so
// the threat, standing still, sees that spot, and the npc looks for a retreat again once the wait allows.
void test_cover_script_retreat_cover_removed(point hidden, bool search_ended)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    if (search_ended)
        halve_npc_speed(s);
    const point threat_pos{ch, {7, 1}, {}};
    s.move_threat(threat_pos);
    s.step_until(state::retreat);
    if (search_ended)
        s.finish_search();
    const auto t0 = s.status();
    fm_assert(t0.st == state::retreat);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    // The path tests in the wait see the change too, and must leave it to the LOS check.
    const u32 restart_frame = search_ended ? 0 : Cover::Script::max_updates_before_LOS_check;
    for (auto frames = 0u; frames < restart_frame; frames++)
    {
        s.step();
        const auto t = s.status();
        fm_assert(t.st == state::retreat && t.search.tiles_left > 0);
        fm_assert_equal(t0.counters.num_retreat_restarts, t.counters.num_retreat_restarts);
    }
    s.step();
    const auto t = s.status();
    fm_assert(t.st == state::find_retreat || t.st == state::retreat);
    fm_assert_equal(t0.counters.num_retreat_restarts + 1, t.counters.num_retreat_restarts);
}

// Walls a shot passes, 16 px thick around 40x52 px, closing in the 6 spots in the wall's shadow that the
// retreat from tile (7, 1) tries first.
void close_in_retreat(world& w, point hidden)
{
    const auto mid = hidden + Vector2i{18, 216};
    const Vector2i walls[][2] = {
        {{72, 16}, {0, -34}}, {{72, 16}, {0, 34}}, {{16, 84}, {-28, 0}}, {{16, 84}, {28, 0}},
    };
    for (const auto& [size, off] : walls)
    {
        const auto p = mid + off;
        add_blocker(w, p.local(), Vector2ub(size), p.offset(), pass_mode::shoot_through);
    }
}

// As test_cover_script_retreat, with close_in_retreat's walls. None of the 6 spots has a path, so at 4 Dijkstra
// searches per update the retreat takes the flank's update and at least one more.
void test_cover_script_retreat_closed_in(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    const auto t0 = s.status();

    const point threat_pos{ch, {7, 1}, {}};
    close_in_retreat(s.w, hidden);
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.step();
    fm_assert(s.status().st == state::find_retreat);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 4, s.status().counters.num_dijkstra_calls);
    const auto retreat_updates = s.finish_search();
    const auto t1 = s.status();
    fm_assert(t1.st == state::retreat || t1.st == state::seek);
    fm_assert(retreat_updates >= 1);
    s.step_until(state::seek);
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
}

// test_cover_script_retreat_closed_in's scene, up to the flank's update, in which 2 of the 6 enclosed spots
// had no path, with or without critters. Returns the status after it.
Cover::Script::status flank_closed_in(cover_scene& s, point hidden, point threat_pos)
{
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    close_in_retreat(s.w, hidden);
    s.move_threat(threat_pos);
    s.step();
    const auto t = s.status();
    fm_assert(t.st == state::find_retreat);
    fm_assert_equal(2u, t.retreat.num_failed_dijkstra_calls);
    return t;
}

// As test_cover_script_retreat_closed_in. A 1 px move of the threat keeps the retreat's progress. A 100 px
// move to another octant starts it over, and it picks a spot nearer than the enclosure that the wall hides.
void test_cover_script_retreat_restart(point hidden)
{
    const point threat_pos{ch, {7, 1}, {}};
    {
        cover_scene s;
        const auto t0 = flank_closed_in(s, hidden, threat_pos);
        s.move_threat(threat_pos + Vector2i{1, 0});
        s.step();
        const auto t1 = s.status();
        // 2 more enclosed spots, and the last 2 in the next update.
        fm_assert(t1.st == state::find_retreat);
        fm_assert_equal(t0.counters.num_retreat_restarts, t1.counters.num_retreat_restarts);
        fm_assert_equal(t0.counters.num_dijkstra_calls + 4, t1.counters.num_dijkstra_calls);
        fm_assert_equal(4u, t1.retreat.num_failed_dijkstra_calls);
        s.step();
        s.step();
        const auto t2 = s.status();
        // Then a spot with a path, which the wall hides.
        fm_assert(t2.st == state::retreat && !t2.retreat.all);
        fm_assert_equal(t1.counters.num_dijkstra_calls + 5, t2.counters.num_dijkstra_calls);
        fm_assert_equal(6u, t2.retreat.num_failed_dijkstra_calls);
        s.step_until(state::seek);
        fm_assert(!s.seen_from(threat_pos + Vector2i{1, 0}, s.npc->position()));
    }

    cover_scene s;
    const auto t1 = flank_closed_in(s, hidden, threat_pos);
    const auto moved = threat_pos + Vector2i{100, 0};
    s.move_threat(moved);
    s.step();
    const auto t2 = s.status();
    fm_assert_equal(t1.counters.num_retreat_restarts + 1, t2.counters.num_retreat_restarts);
    // One Dijkstra search, since the 2 spots without a path stay done.
    fm_assert(t2.st == state::retreat);
    fm_assert_equal(t1.counters.num_dijkstra_calls + 1, t2.counters.num_dijkstra_calls);
    s.step_until(state::seek);
    const auto spot = s.npc->position();
    // (12, 204) is the first spot test_cover_script_retreat's npc finds, and the first of the enclosure.
    fm_assert((spot - hidden).dot() < Vector2i{12, 204}.dot());
    fm_assert(!s.seen_from(moved, spot));
    const auto dist = [&](point p) { return std::sqrt((double)point::distance_squared(p, moved)); };
    fm_assert(dist(spot) - dist(hidden) > 3*tile_size_xy);
}

// path_to finds no path into a closed box of 240x496 px after adding at least
// min_failed_dijkstra_added_node_count nodes, and none into close_in_retreat's walls after adding fewer.
void test_failed_dijkstra_search_node_counts()
{
    auto w = world();
    add_ground(w);
    for (auto i = (u8)4; i <= 12; i++)
    {
        add_blocker(w, {0, i}, {16, 64});
        add_blocker(w, {4, i}, {16, 64});
    }
    for (auto i = (u8)0; i <= 4; i++)
    {
        add_blocker(w, {i, 4}, {64, 16});
        add_blocker(w, {i, 12}, {64, 16});
    }
    const point hidden{ch, {10, 3}, {}};
    close_in_retreat(w, hidden);
    rebuild(w);
    const auto threat = add_critter(w, point{ch, {14, 14}, {}});
    const auto npc = add_critter(w, point{ch, {12, 8}, {}});
    auto A = astar{};
    Cover::spot_tests t{A, threat->id, 0};
    fm_assert(!t.path_to(*npc, point{ch, {2, 8}, {}}).is_found());
    fm_assert(t.last_dijkstra_node_count() >= Cover::min_failed_dijkstra_added_node_count);
    fm_assert(!t.path_to(*npc, hidden + Vector2i{18, 216}).is_found());
    fm_assert(t.last_dijkstra_node_count() < Cover::min_failed_dijkstra_added_node_count);
}

// As test_cover_script_retreat without the wall, the threat circling 64 px around the npc an octant per update.
// Each move restarts the retreat, and the npc walks off when the first pass's rays run out.
void test_cover_script_retreat_circling_threat(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step_until(state::find_retreat);
    const auto t0 = s.status();
    const auto here = s.npc->position();
    auto updates = 0u;
    for (; s.status().st == state::find_retreat; updates++)
    {
        fm_assert(updates < 5);
        const auto a = (updates + 1) * 2 * Math::Constants<double>::pi() / Grid::Cover::octant_count;
        s.move_threat(here + Vector2i(Math::round(Vector2d{std::cos(a), std::sin(a)} * 64.)));
        s.step();
    }
    const auto t = s.status();
    fm_assert(t.st == state::retreat && t.retreat.all);
    fm_assert_equal(t0.counters.num_retreat_restarts + updates, t.counters.num_retreat_restarts);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 1, t.counters.num_dijkstra_calls);
}

// As test_cover_script_retreat_circling_threat, with the threat stepping between 64 px east and south of the npc.
// A spot seen from an octant gets no second ray from it, so the third update tests spots past the first's.
void test_cover_script_retreat_threat_back_and_forth(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step_until(state::find_retreat);
    const auto here = s.npc->position();
    u32 next[3];
    for (auto i = 0u; i < std::size(next); i++)
    {
        s.move_threat(here + (i % 2 ? Vector2i{0, 64} : Vector2i{64, 0}));
        s.step();
        const auto t = s.status();
        fm_assert(t.st == state::find_retreat && !t.retreat.all);
        next[i] = t.retreat.spot;
    }
    fm_assert(next[2] > next[0]);
}

// As test_cover_script_retreat_circling_threat, the threat standing 64 px east. No spot fails is_passable or is
// hidden, so each is_passable call is followed by a ray or a Dijkstra search, also when an update's rays run out.
void test_cover_script_retreat_is_passable_once_per_spot(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step_until(state::find_retreat);
    s.move_threat(s.npc->position() + Vector2i{64, 0});
    const auto t0 = s.status();
    auto updates = 0u;
    for (; s.status().st == state::find_retreat; updates++)
    {
        fm_assert(updates < 10);
        const auto a = s.status().counters;
        s.step();
        const auto b = s.status().counters;
        if (!updates)
            fm_assert_equal(256u, b.num_rays - a.num_rays);
        fm_assert_equal(b.num_rays - a.num_rays + b.num_dijkstra_calls - a.num_dijkstra_calls,
                        b.num_retreat_is_passable_calls - a.num_retreat_is_passable_calls);
    }
    const auto t = s.status();
    fm_assert(t.st == state::retreat && t.retreat.all);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 1, t.counters.num_dijkstra_calls);
}

// Each spacing's offsets come nearest first and without repeats, also after the cache held another spacing's.
void test_retreat_spot_offset_cache()
{
    constexpr auto radius = 5*tile_size_xy;
    Cover::retreat_spot_offset_cache cache;
    for (const auto spacing : { Vector2i{12, 12}, Vector2i{35, 15}, Vector2i{12, 12}, Vector2i{7, 60} })
    {
        auto count = 0u;
        for (auto y = -radius; y <= radius; y++)
            for (auto x = -radius; x <= radius; x++)
                count += x % spacing.x() == 0 && y % spacing.y() == 0 && x*x + y*y <= radius*radius;
        const auto offsets = cache.offsets(spacing);
        fm_assert_equal(count, (u32)offsets.size());
        fm_assert(offsets[0] == Vector2i{});
        for (auto i = 1u; i < offsets.size(); i++)
        {
            const auto a = offsets[i-1], b = offsets[i];
            fm_assert(b.x() % spacing.x() == 0 && b.y() % spacing.y() == 0);
            fm_assert(a.dot() < b.dot() || a.dot() == b.dot() && (a.y() < b.y() || a.y() == b.y() && a.x() < b.x()));
        }
    }
}

// The wall hides retreat spots from tile (7, 1) and 30 px east. A critter stands on the nearer ones, and a wall
// shots pass on the rest. Once it leaves and the threat moves east, its spots are checked again after all others.
void test_retreat_finder_rechecks_spot_blocked_by_critter(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    const auto blocker = add_critter(s.w, hidden + Vector2i{6, 231}, {24, 70});
    const auto south_wall_center = hidden + Vector2i{6, 300};
    add_blocker(s.w, south_wall_center.local(), {60, 40}, south_wall_center.offset(), pass_mode::shoot_through);
    rebuild(s.w);
    const point threat_pos{ch, {7, 1}, {}};
    const auto moved = threat_pos + Vector2i{30, 0};
    s.move_threat(threat_pos);
    auto& c = *s.npc;
    Cover::spot_tests t{s.A, s.threat->id, 0};
    const Cover::Script::options o{};
    Cover::retreat_finder retreat;
    retreat.begin(t.retreat_spot_offset_cache(), Vector2i(c.bbox_size),
                  Cover::Point::nearest_octant(Vector2(threat_pos - hidden)));
    const auto r0 = retreat.tick(c, t, o, threat_pos);
    fm_assert(!r0.path.is_found() && !r0.done);
    fm_assert_equal(0u, t.counters.num_dijkstra_calls);
    const auto num_spots = retreat.progress().num_spots;

    auto i = blocker->index();
    blocker->teleport_to(i, point{ch, {14, 1}, {}}, rotation_COUNT);
    s.move_threat(moved);
    fm_assert(Cover::Point::nearest_octant(Vector2(moved - hidden)) !=
              Cover::Point::nearest_octant(Vector2(threat_pos - hidden)));
    for (auto k = 0u; ; k++)
    {
        fm_assert(k < 8);
        const auto r = retreat.tick(c, t, o, moved);
        const auto p = retreat.progress();
        fm_assert(!r.done && !p.all);
        if (!r.path.is_found())
            continue;
        fm_assert(!r.is_exposed);
        fm_assert(p.num_spots > num_spots && p.spot > num_spots);
        const auto to = r.path.path().back();
        fm_assert(!s.seen_from(moved, to));
        const auto off = to - hidden;
        fm_assert(off.x() >= -12 && off.x() <= 24 && off.y() >= 192 && off.y() <= 264);
        break;
    }
}

// The npc stands in a box of walls that shots pass, with a 40 px gap south that a critter or a wall fills.
// Spots the critter cuts off are checked again in the second pass, and spots the wall cuts off are not.
void test_retreat_finder_rechecks_only_spots_critters_cut_off(point hidden)
{
    for (const bool is_gap_critter : {false, true})
    {
        cover_scene s;
        s.step_until(state::hidden);
        fm_assert(s.npc->position() == hidden);
        const auto add_wall = [&](Vector2i center, Vector2ub size) {
            const auto pt = hidden + center;
            add_blocker(s.w, pt.local(), size, pt.offset(), pass_mode::shoot_through);
        };
        add_wall({0, -38}, {92, 16});
        add_wall({-38, 0}, {16, 60});
        add_wall({38, 0}, {16, 60});
        add_wall({-33, 38}, {26, 16});
        add_wall({33, 38}, {26, 16});
        if (is_gap_critter)
            add_critter(s.w, hidden + Vector2i{0, 38}, {40, 16});
        else
            add_wall({0, 38}, {40, 16});
        rebuild(s.w);
        const point threat_pos{ch, {7, 1}, {}};
        s.move_threat(threat_pos);
        auto& c = *s.npc;
        Cover::spot_tests t{s.A, s.threat->id, 0};
        const Cover::Script::options o{};
        Cover::retreat_finder retreat;
        retreat.begin(t.retreat_spot_offset_cache(), Vector2i(c.bbox_size),
                      Cover::Point::nearest_octant(Vector2(threat_pos - hidden)));
        const auto num_spots = retreat.progress().num_spots;
        for (auto k = 0u; !retreat.progress().all; k++)
        {
            fm_assert(k < 20);
            const auto r = retreat.tick(c, t, o, threat_pos);
            fm_assert(!r.path.is_found() && !r.done);
        }
        fm_assert(t.counters.num_dijkstra_calls > 0);
        if (is_gap_critter)
            fm_assert(retreat.progress().num_spots > num_spots);
        else
        {
            fm_assert_equal(num_spots, retreat.progress().num_spots);
            fm_assert(t.counters.num_dijkstra_calls % 2 == 0);
        }
    }
}

// As test_cover_script_retreat_circling_threat, from the npc's search for cover at hidden. The search restarts
// only while a whole scan fits in search.tiles_left, so it still reaches its last tile, or a block 7 tiles away.
void test_cover_script_search_circling_threat(point hidden, bool far_block)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.w[ch].remove_object(*s.wall, s.wall->index());
    const point block{ch, {12, 12}, {}};
    if (far_block)
        add_blocker(s.w, block.local(), {64, 64});
    rebuild(s.w);
    const auto t0 = s.status();
    // Without the block the search ends during the retreat walk, or after it with the npc standing.
    const auto ended = [&] {
        return far_block ? s.status().st == state::to_cover
                         : s.status().counters.num_searches != t0.counters.num_searches;
    };
    auto walked = false;
    for (auto updates = 0u; !ended(); updates++)
    {
        fm_assert(updates < 60*s.fps);
        const auto a = (updates + 1) * 2 * Math::Constants<double>::pi() / Grid::Cover::octant_count;
        s.move_threat(hidden + Vector2i(Math::round(Vector2d{std::cos(a), std::sin(a)} * 64.)));
        s.step();
        const auto st = s.status().st;
        walked |= st == state::retreat;
        fm_assert(ended() || st == state::search || st == state::find_retreat || st == state::retreat);
    }
    fm_assert(walked);
    fm_assert_equal(t0.counters.num_searches + 1, s.status().counters.num_searches);
    if (far_block)
    {
        const auto& c = *s.status().cover;
        fm_assert(point::distance(c.pos, block) < 2*(u32)tile_size_xy);
    }
    else
        fm_assert_equal(s.status().search.num_tiles, s.status().search.tile);
}

// The threat circles the exposed npc in a world with no blocker, changing octant every update. The npc retreats
// once its search passed as many tiles as one scan has, before the search ends.
void test_cover_script_retreats_from_search_with_circling_threat()
{
    cover_scene s;
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    const auto npc_pos = s.npc->position();
    s.step();
    fm_assert(s.status().st == state::search);
    for (auto updates = 0u; s.status().st == state::search; updates++)
    {
        fm_assert(updates < 60*s.fps);
        fm_assert(s.npc->position() == npc_pos);
        const auto a = (updates + 1) * 2 * Math::Constants<double>::pi() / Grid::Cover::octant_count;
        s.move_threat(npc_pos + Vector2i(Math::round(Vector2d{std::cos(a), std::sin(a)} * 64.)));
        s.step();
    }
    const auto t = s.status();
    fm_assert(t.st == state::find_retreat || t.st == state::retreat);
    fm_assert(t.search.tiles_left > 0);
}

// As test_cover_script_retreat, with a block 7 tiles south of hidden that hides a spot from tile (7, 1). The npc
// walks off, then takes that spot, also when a block at (3, 2) hides a nearer one toward the threat.
void test_cover_script_retreat_finds_cover(point hidden, bool near_threat)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    const point block{ch, {7, 14}, {}};
    add_blocker(s.w, block.local(), {64, 64});
    if (near_threat)
        add_blocker(s.w, {3, 2}, {64, 64});
    rebuild(s.w);
    const auto t0 = s.status();

    const point threat_pos{ch, {7, 1}, {}};
    s.move_threat(threat_pos);
    fm_assert(s.seen_from(threat_pos, hidden));
    s.stay(20);
    auto walked = false;
    for (auto frames = 0u; s.status().st != state::hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        const auto st = s.status().st;
        fm_assert(st == state::retreat || st == state::to_cover);
        walked |= st == state::retreat;
        s.step();
    }
    const auto t = s.status();
    fm_assert(walked);
    const auto& c = *t.cover;
    fm_assert(s.npc->position() == c.pos);
    fm_assert(point::distance(c.pos, hidden) > 5*(u32)tile_size_xy);
    fm_assert(point::distance(c.pos, block) < 2*(u32)tile_size_xy);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, c.pos, body, s.npc->id));
    fm_assert_equal(t0.counters.num_searches + 1, t.counters.num_searches);
}

// A 64 px block 8 px past the body's edge, along the npc's next retreat step. Shots pass it, so it hides nothing.
void block_retreat_walk(cover_scene& s)
{
    const auto from = s.npc->position();
    s.step();
    const auto at = s.npc->position();
    fm_assert(s.status().st == state::retreat && at != from);
    const auto p = at + Math::sign(at - from)*(32 + 8 + (int)body.x()/2);
    add_blocker(s.w, p.local(), {64, 64}, p.offset(), pass_mode::shoot_through);
    rebuild(s.w);
}

// Walls shots pass, 1 px past the npc's body on each side, so its next step in any direction is blocked.
void close_in_npc(cover_scene& s)
{
    constexpr auto half = (int)body.x()/2 + 1 + 8, len = 2*(half + 8);
    const Vector2i walls[][2] = {
        {{len, 16}, {0, -half}}, {{len, 16}, {0, half}}, {{16, len}, {-half, 0}}, {{16, len}, {half, 0}},
    };
    for (const auto& [size, off] : walls)
    {
        const auto p = s.npc->position() + off;
        add_blocker(s.w, p.local(), Vector2ub(size), p.offset(), pass_mode::shoot_through);
    }
    rebuild(s.w);
}

// Steps the npc, at most max_updates times, until its retreat walk's path test or a blocked step finds the block.
// Returns the status before that update.
Cover::Script::status step_until_retreat_block(cover_scene& s, u32 max_updates)
{
    for (auto frames = 0u; ; frames++)
    {
        fm_assert(frames < max_updates);
        const auto t0 = s.status();
        s.step();
        const auto t = s.status();
        if (t.st != state::retreat || t.counters.num_dijkstra_calls != t0.counters.num_dijkstra_calls)
            return t0;
    }
}

// As test_cover_script_retreat, with blocks in the npc's retreat walks. At the first, the npc walks a new path to
// its spot, and at the second it looks for a retreat again. Walls closing it in then leave it searching.
void test_cover_script_retreat_blocked(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step_until(state::retreat);
    // The path test finds the block during the retreat's wait.
    block_retreat_walk(s);
    const auto t0 = step_until_retreat_block(s, 1);
    const auto t1 = s.status();
    fm_assert(t1.st == state::retreat);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 1, t1.counters.num_dijkstra_calls);
    fm_assert_equal(t0.counters.num_retreat_restarts, t1.counters.num_retreat_restarts);
    const auto from = s.npc->position();
    for (auto i = 0u; i < Cover::Script::min_updates_before_LOS_check; i++)
    {
        s.step();
        fm_assert(s.status().st == state::retreat);
    }
    fm_assert(s.npc->position() != from);
    fm_assert_equal(t1.counters.num_dijkstra_calls, s.status().counters.num_dijkstra_calls);

    block_retreat_walk(s);
    const auto t2 = step_until_retreat_block(s, 1);
    const auto t3 = s.status();
    fm_assert(t3.st == state::find_retreat);
    fm_assert_equal(t2.counters.num_dijkstra_calls, t3.counters.num_dijkstra_calls);
    fm_assert_equal(t2.counters.num_retreat_restarts + 1, t3.counters.num_retreat_restarts);
    s.step_until(state::retreat);

    // The restart resets the count of blocks, so the npc's next block gets a Dijkstra search for a new path. It
    // finds none and looks for a retreat again.
    close_in_npc(s);
    const auto t4 = step_until_retreat_block(s, 1);
    const auto t5 = s.status();
    fm_assert(t5.st == state::find_retreat);
    fm_assert_equal(t4.counters.num_dijkstra_calls + 1, t5.counters.num_dijkstra_calls);
    fm_assert_equal(t4.counters.num_retreat_restarts + 1, t5.counters.num_retreat_restarts);
    s.step_until(state::search);
    for (auto frames = 0u; s.status().st != state::seek; frames++)
    {
        fm_assert(frames < 60*s.fps);
        fm_assert(s.status().st == state::search);
        s.step();
    }
    fm_assert_equal(t5.counters.num_retreat_restarts, s.status().counters.num_retreat_restarts);
}

// As test_cover_script_retreat_blocked, for a critter gap px ahead of the npc's body, and a static change when
// static_change. The npc takes a new path once it bumps into the critter, or a path test after the wait finds it.
void test_cover_script_retreat_blocked_by_critter(point hidden, u32 gap, bool static_change)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step_until(state::retreat);
    const auto from = s.npc->position();
    s.step();
    const auto at = s.npc->position();
    fm_assert(s.status().st == state::retreat && at != from);
    add_critter(s.w, at + Math::sign(at - from)*((int)gap + (int)body.x()));
    if (static_change)
        rebuild(s.w);
    const auto t0 = s.status();
    auto frames = 0u;
    for (; s.status().counters.num_dijkstra_calls == t0.counters.num_dijkstra_calls; frames++)
    {
        fm_assert(frames < Cover::Script::max_updates_before_LOS_check);
        fm_assert(s.status().st == state::retreat);
        s.step();
    }
    fm_assert(frames > 1);
    const auto t = s.status();
    fm_assert(t.st == state::retreat);
    fm_assert_equal(t0.counters.num_dijkstra_calls + 1, t.counters.num_dijkstra_calls);
    fm_assert_equal(t0.counters.num_retreat_restarts, t.counters.num_retreat_restarts);
}

// As test_cover_script_retreat_blocked, with the search ended before the blocks. Walls closing the npc in leave it
// seeking where it stands, for a second before it searches again.
void test_cover_script_retreat_blocked_search_ended(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    halve_npc_speed(s);
    s.move_threat(point{ch, {7, 1}, {}});
    s.step();
    s.finish_search();
    fm_assert(s.status().st == state::retreat && !s.status().search.tiles_left);
    close_in_npc(s);
    const auto t0 = step_until_retreat_block(s, 1);
    fm_assert(s.status().st == state::find_retreat);
    fm_assert_equal(t0.counters.num_retreat_restarts + 1, s.status().counters.num_retreat_restarts);
    s.step_until(state::seek);
    const auto stop = s.npc->position();
    auto frames = 0u;
    for (; s.status().st == state::seek; frames++)
    {
        fm_assert(frames <= s.fps + 2);
        s.step();
        fm_assert(s.npc->position() == stop);
    }
    fm_assert(frames + 2 >= s.fps);
    fm_assert(s.status().st == state::search);
}

// As test_cover_script_retreat. The threat moves mid-walk to where it sees the walk's end, still over 3 tiles
// farther than hidden. The npc looks for a retreat again, and a third time with the threat next to the second end.
void test_cover_script_retreat_end_seen(point hidden, bool search_ended)
{
    const point threat_pos{ch, {7, 1}, {}}, moved{ch, {5, 1}, {-20, 0}};
    const auto dist = [&](point p, point from) { return std::sqrt((double)point::distance_squared(p, from)); };
    // test_cover_script_retreat's spot
    const auto end = hidden + Vector2i{12, 204};
    // Returns where the npc stood when it looked for a retreat again.
    const auto restart = [&](cover_scene& s) {
        s.step_until(state::hidden);
        fm_assert(s.npc->position() == hidden);
        if (search_ended)
            halve_npc_speed(s);
        s.move_threat(threat_pos);
        s.step_until(state::retreat);
        if (search_ended)
        {
            s.finish_search();
            fm_assert(s.status().st == state::retreat && !s.status().search.tiles_left);
        }
        fm_assert(s.seen_from(moved, end));
        fm_assert(dist(end, moved) - dist(hidden, moved) > 3*tile_size_xy);
        const auto t0 = s.status();
        s.move_threat(moved);
        // The threat stands still from here, so the first check after the retreat's wait must see it moved.
        const u32 restart_frame = search_ended ? 0 : Cover::Script::max_updates_before_LOS_check;
        for (auto frames = 0u; frames < restart_frame; frames++)
        {
            s.step();
            const auto t = s.status();
            fm_assert(t.st == state::retreat && t.search.tiles_left > 0);
            fm_assert_equal(t0.counters.num_retreat_restarts, t.counters.num_retreat_restarts);
        }
        const auto t1 = s.status();
        const auto from = s.npc->position();
        s.step();
        const auto t = s.status();
        fm_assert_equal(t0.counters.num_retreat_restarts + 1, t.counters.num_retreat_restarts);
        fm_assert(t.counters.num_dijkstra_calls - t1.counters.num_dijkstra_calls <= 4);
        fm_assert(search_ended || t.st == state::retreat && t1.search.tile > 0 && t.search.tile >= t1.search.tile);
        return from;
    };
    point spot;
    {
        cover_scene s;
        const auto from = restart(s);
        s.step_until(state::retreat);
        for (auto frames = 0u; s.status().st == state::retreat; frames++)
        {
            fm_assert(frames < 60*s.fps);
            s.step();
        }
        fm_assert(s.status().st == state::seek || s.status().st == state::search);
        spot = s.npc->position();
        fm_assert(!s.seen_from(moved, spot));
        fm_assert(dist(spot, moved) - dist(from, moved) > 3*tile_size_xy);
    }

    cover_scene s;
    restart(s);
    s.step_until(state::retreat);
    const auto t1 = s.status();
    const auto dist0 = dist(s.npc->position(), spot + Vector2i{64, 0});
    // A running search postpones the LOS check.
    const u32 restart_frame = search_ended ? Cover::Script::min_updates_before_LOS_check
                                           : Cover::Script::max_updates_before_LOS_check;
    for (auto frames = 0u; s.status().st == state::retreat; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.move_threat(spot + Vector2i{64 + (int)(frames % 2), 0});
        s.step();
        const auto t = s.status();
        fm_assert(t.st != state::find_retreat);
        fm_assert_equal(t1.counters.num_retreat_restarts + (frames >= restart_frame), t.counters.num_retreat_restarts);
        fm_assert(frames >= restart_frame || (t.search.tiles_left > 0) != search_ended);
    }
    fm_assert(dist(s.npc->position(), s.threat->position()) > dist0 + 2*tile_size_xy);
}

// Runs test_cover_script_retreat_end_seen's scene at twice the npc's speed, so the search's budget still allows a
// restart when the retreat ends.
void test_cover_script_search_resumes_octant_after_retreat_restart(point hidden)
{
    const point threat_pos{ch, {7, 1}, {}}, moved{ch, {5, 1}, {-20, 0}};
    // The search's origin moves to the end of the first retreat's path, test_cover_script_retreat's spot.
    const auto end = hidden + Vector2i{12, 204};
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    s.npc->speed = 2;
    s.move_threat(threat_pos);
    s.step_until(state::retreat);
    s.move_threat(moved);
    const auto t0 = s.status();
    s.step_until(state::search);
    const auto t1 = s.status();
    fm_assert_equal(t0.counters.num_retreat_restarts + 1, t1.counters.num_retreat_restarts);
    fm_assert(s.npc->position() != end);
    fm_assert(t1.search.tiles_left > t1.search.num_tiles + 1);
    const auto beside = moved + Vector2i{80, 0};
    const auto octant = Cover::Point::nearest_octant(Vector2(moved - end));
    fm_assert(Cover::Point::nearest_octant(Vector2(beside - end)) != octant);
    s.move_threat(beside);
    s.step();
    fm_assert(s.status().st == state::search);
    s.move_threat(moved);
    s.step();
    const auto t2 = s.status();
    fm_assert(t2.st == state::search && t2.search.tile > t1.search.tile);
}

// A wall at tile (12, 8) whose west face, over 7 tiles from the npc, is the only cover from the
// threat at (15, 8). The npc stands while its search reaches there, filling at most max_octant_fills_per_frame
// octants and running at most one Dijkstra search per update, then walks there and hides. With
// threat_changes_octant set, the threat moves 1 px north in each of the first 2 updates, which keeps its octant
// and the search's progress, then moves to the north-east, another octant, which starts the search over.
void test_cover_script_far_cover(bool threat_changes_octant)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {12, 8}, {16, 96});
    rebuild(w);
    const point threat_pos{ch, {15, 8}, {}}, npc_pos{ch, {4, 8}, {}};
    const auto threat = add_critter(w, threat_pos);
    auto npc = add_critter(w, npc_pos);
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);
    const auto& pool = A.pool_registry().cover_pool(Grid::Cover::Params{8});
    const auto frame = Second / npc->atlas->info().fps;
    const auto status = [&] { return *Cover::Script::get_status(*npc); };
    const auto step = [&] { step_critter(w, npc, frame); };
    const auto move_threat = [&](point pos) {
        auto i = threat->index();
        threat->teleport_to(i, pos, rotation_COUNT);
    };

    auto updates = 0u, last_tile = 0u;
    auto restarted = false;
    for (step(); status().st == state::search; updates++)
    {
        fm_assert(updates < 2000);
        fm_assert(npc->position() == npc_pos);
        const auto fills = pool.octant_fills(), num_dijkstra_calls = status().counters.num_dijkstra_calls;
        if (threat_changes_octant && updates <= 2)
            move_threat(updates == 2 ? point{ch, {12, 1}, {}} : threat->position() - Vector2i{0, 1});
        step();
        const auto t = status();
        fm_assert(pool.octant_fills() - fills <= Grid::Cover::max_octant_fills_per_frame);
        fm_assert(t.counters.num_dijkstra_calls - num_dijkstra_calls <= 1);
        if (t.st != state::search)
            break;
        if (threat_changes_octant && updates == 2)
        {
            fm_assert(t.search.tile < last_tile && t.search.tile <= 32);
            restarted = true;
        }
        else
            fm_assert(t.search.tile >= last_tile);
        last_tile = t.search.tile;
    }
    fm_assert(updates > 2);
    fm_assert(!threat_changes_octant || restarted);
    if (threat_changes_octant)
    {
        w.finish_scripts();
        return;
    }
    const auto t = status();
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(point::distance(npc_pos, c.pos) > 7*(u32)tile_size_xy);
    for (auto frames = 0u; status().st != state::hidden; frames++)
    {
        fm_assert(frames < 2000);
        step();
    }
    fm_assert(npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(w, threat_pos, threat->id, c.pos, body, npc->id));
    w.finish_scripts();
}

// The only cover lies behind a block in chunk ch, over 2 chunks west of the npc, which walks there and hides.
void test_cover_script_cover_over_two_chunks_away()
{
    auto w = world();
    for (const auto x : { (i16)0, (i16)1, (i16)2, (i16)3 })
        add_ground(w, chunk_coords_{x, 0, 0});
    add_blocker(w, {8, 8}, {64, 192});
    rebuild(w);
    const point npc_pos{chunk_coords_{2, 0, 0}, {14, 8}, {}}, threat_pos{chunk_coords_{3, 0, 0}, {6, 8}, {}};
    const auto threat = add_critter(w, threat_pos);
    auto npc = add_critter(w, npc_pos);
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);
    const auto fps = npc->atlas->info().fps;
    const auto frame = Second / fps;
    const auto status = [&] { return *Cover::Script::get_status(*npc); };
    for (auto frames = 0u; status().st != state::to_cover; frames++)
    {
        fm_assert(frames < 60*fps);
        step_critter(w, npc, frame);
    }
    const auto& c = *status().cover;
    const auto dist = point::distance(npc_pos, c.pos);
    fm_assert(dist > 2*chunk_size_xy && dist < Cover::cover_search::radius);
    for (auto frames = 0u; status().st != state::hidden; frames++)
    {
        fm_assert(frames < 60*fps);
        step_critter(w, npc, frame);
    }
    fm_assert(npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(w, threat_pos, threat->id, c.pos, body, npc->id));
    w.finish_scripts();
}

u32 far_cover_search_updates(Vector2i threat_step)
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {12, 8}, {16, 96});
    rebuild(w);
    const point threat_pos{ch, {15, 8}, {}}, npc_pos{ch, {4, 8}, {}};
    const auto threat = add_critter(w, threat_pos);
    auto npc = add_critter(w, npc_pos);
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);
    const auto frame = Second / npc->atlas->info().fps;
    const auto status = [&] { return *Cover::Script::get_status(*npc); };
    const auto step = [&] { step_critter(w, npc, frame); };
    const auto move_threat = [&](point pos) {
        auto i = threat->index();
        threat->teleport_to(i, pos, rotation_COUNT);
    };
    auto updates = 0u;
    for (step(); status().st == state::search; updates++)
    {
        fm_assert(updates < 2000);
        if (!threat_step.isZero())
            move_threat(updates % 2 ? threat_pos : threat_pos + threat_step);
        step();
    }
    const auto t = status();
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(point::distance(npc_pos, c.pos) > 7*(u32)tile_size_xy);
    w.finish_scripts();
    return updates;
}

void test_cover_script_search_threat_back_and_forth()
{
    const auto still = far_cover_search_updates({});
    const auto moving = far_cover_search_updates({0, 96});
    fm_assert(moving < 2*still);
}

// In test_cover_script_far_cover's world, options with div_size 16, set while the search runs past
// its first 32 tiles, start it over in the grids of that div_size, where it finds the far cover.
void test_cover_script_div_change()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {12, 8}, {16, 96});
    rebuild(w);
    const point threat_pos{ch, {15, 8}, {}}, npc_pos{ch, {4, 8}, {}};
    const auto threat = add_critter(w, threat_pos);
    auto npc = add_critter(w, npc_pos);
    w.init_scripts();
    auto A = astar{};
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8), npc);
    const auto frame = Second / npc->atlas->info().fps;
    const auto status = [&] { return *Cover::Script::get_status(*npc); };
    const auto step = [&] { step_critter(w, npc, frame); };
    const auto fills = [&](u32 div) {
        return A.pool_registry().cover_pool(Grid::Cover::Params{div}).octant_fills();
    };

    for (auto updates = 0u; status().search.tile <= 32; updates++)
    {
        fm_assert(updates < 2000);
        step();
        fm_assert(status().st == state::search);
    }
    fm_assert(fills(16) == 0);
    const auto fills8 = fills(8);
    Cover::Script::set_options(*npc, {.div_size = 16});
    step();
    fm_assert(status().st == state::search && status().search.tile <= 32);
    for (auto updates = 0u; status().st == state::search; updates++)
    {
        fm_assert(updates < 2000);
        step();
    }
    fm_assert(fills(8) == fills8);
    fm_assert(fills(16) > 1);
    const auto t = status();
    fm_assert(t.st == state::to_cover && t.cover);
    const auto& c = *t.cover;
    fm_assert(point::distance(npc_pos, c.pos) > 7*(u32)tile_size_xy);
    w.finish_scripts();
}

// Two npcs whose threats lie in different octants start searching in one world frame. Each script counts its own
// octant fills, so in some frame the two fill more than max_octant_fills_per_frame, and neither alone does.
void test_cover_scripts_count_own_octant_fills()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {12, 8}, {16, 96});
    add_blocker(w, {8, 11}, {96, 16});
    rebuild(w);
    const auto threat1 = add_critter(w, point{ch, {15, 8}, {}}), threat2 = add_critter(w, point{ch, {8, 14}, {}});
    const bptr<critter> npcs[] = {add_critter(w, point{ch, {4, 8}, {}}), add_critter(w, point{ch, {8, 4}, {}})};
    w.init_scripts();
    auto A = astar{};
    npcs[0]->script.do_reassign(critter_script::make_cover_script(A, threat1->id, 8), npcs[0]);
    npcs[1]->script.do_reassign(critter_script::make_cover_script(A, threat2->id, 8), npcs[1]);
    const auto& pool = A.pool_registry().cover_pool(Grid::Cover::Params{8});
    const auto frame = Second / npcs[0]->atlas->info().fps;
    const auto num_searches = [&](u32 i) { return Cover::Script::get_status(*npcs[i])->counters.num_searches; };
    u32 most_octant_fills_in_one_frame = 0;
    for (auto frames = 0u; !num_searches(0) || !num_searches(1); frames++)
    {
        fm_assert(frames < 2000);
        w.increment_frame_no();
        w.advance_game_time(frame);
        const auto fills_at_frame_start = pool.octant_fills();
        for (const auto& npc : npcs)
        {
            const auto fills = pool.octant_fills();
            auto i = npc->index();
            npc->update(npc, i, frame);
            fm_assert(pool.octant_fills() - fills <= Grid::Cover::max_octant_fills_per_frame);
        }
        most_octant_fills_in_one_frame = Math::max(most_octant_fills_in_one_frame,
                                                   pool.octant_fills() - fills_at_frame_start);
    }
    fm_assert(most_octant_fills_in_one_frame > Grid::Cover::max_octant_fills_per_frame);
    w.finish_scripts();
}

// Checks cover and peek orders at both wall ends, and that invalid orders leave the script unchanged.
// A missing threat must give no peek spot.
void test_cover_script_orders(point hidden)
{
    cover_scene s;
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);
    Array<Cover::Point::spot> spots;
    Cover::Script::list_spots(*s.npc, spots);
    fm_assert(spots.size() >= 2);
    {
        const auto& c = *s.status().cover;
        fm_assert(spots[0].pos == c.canonical);
    }
    const auto other = spots[spots.size() - 1], first = spots[0];

    const auto num_rays = s.status().counters.num_rays;
    const auto pʹ = Cover::Script::find_peek(*s.npc, other);
    fm_assert(pʹ);
    const auto& p = *pʹ;
    fm_assert_equal(num_rays, s.status().counters.num_rays);

    fm_assert(Cover::Script::send_to_cover(*s.npc, other));
    point other_end;
    {
        const auto t = s.status();
        fm_assert(t.st == state::to_cover);
        fm_assert(t.cover);
        const auto& c = *t.cover;
        fm_assert(c.canonical == other.pos && !c.peek);
        other_end = c.pos;
    }
    s.step_until(other_end);
    fm_assert(s.status().st == state::hidden);
    s.step_until(state::exposed);
    {
        const auto t = s.status();
        const auto& c = *t.cover;
        const auto& peek = *c.peek;
        fm_assert(s.npc->position() == p.pos);
        fm_assert(c.canonical == other.pos);
        fm_assert(peek.pos == p.pos && peek.gun == p.gun);
    }
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == other_end);

    const auto qʹ = Cover::Script::find_peek(*s.npc, first);
    fm_assert(qʹ);
    const auto& q = *qʹ;
    fm_assert(Cover::Script::send_to_peek(*s.npc, first));
    {
        const auto t = s.status();
        fm_assert(t.st == state::to_peek);
        fm_assert(t.cover);
        const auto& c = *t.cover;
        fm_assert(c.canonical == first.pos && c.peek);
        const auto& peek = *c.peek;
        fm_assert(peek.pos == q.pos && peek.gun == q.gun);
        fm_assert(peek.gun_ray_from == s.threat->position());
    }
    s.step_until(state::exposed);
    fm_assert(s.npc->position() == q.pos);
    s.step_until(state::hidden);
    fm_assert(s.npc->position() == hidden);

    const Cover::Point::spot wall{point{ch, {7, 8}, {}}, {1, 0}};
    const auto t0 = s.status();
    fm_assert(!Cover::Script::send_to_cover(*s.npc, wall));
    fm_assert(!Cover::Script::send_to_peek(*s.npc, wall));
    const auto t1 = s.status();
    fm_assert(t1.st == t0.st && t0.cover && t1.cover);
    const auto& c0 = *t0.cover;
    const auto& c1 = *t1.cover;
    fm_assert(c1.pos == c0.pos);
    fm_assert(c0.peek && c1.peek);
    const auto& p0 = *c0.peek;
    const auto& p1 = *c1.peek;
    fm_assert(p1.pos == p0.pos);

    s.w[ch].kill_object(*s.threat, s.threat->index());
    fm_assert(!Cover::Script::find_peek(*s.npc, other));
    fm_assert(!Cover::Script::send_to_peek(*s.npc, other));
}

// With the npc on floor 1 and the threat on floor 0, an order to take cover fails and changes nothing.
void test_cover_script_threat_off_floor()
{
    world w;
    constexpr chunk_coords_ ch1{0, 0, 1};
    auto npc = add_critter(w, point{ch1, {4, 8}, {}});
    auto threat = add_critter(w, point{ch, {12, 8}, {}});
    w.init_scripts();
    astar A;
    npc->script.do_reassign(critter_script::make_cover_script(A, threat->id, 8, 0), npc);
    auto i = npc->index();
    npc->update(npc, i, Second / npc->atlas->info().fps);
    fm_assert(Cover::Script::get_status(*npc)->st == state::seek);
    fm_assert(!Cover::Script::send_to_cover(*npc, {npc->position(), {1, 0}}));
    const auto t = *Cover::Script::get_status(*npc);
    fm_assert(t.st == state::seek && !t.cover);
    w.finish_scripts();
}

// True when the threat at from sees a pixel of the npc's body centered on pos, as the npc's script tests it.
bool is_body_exposed_at(cover_scene& s, point from, point pos)
{
    static Cover::Point::finder finder;
    return !finder.is_hidden_at(s.w, from, {pos, Cover::Point::axis_toward(from - pos)}, body);
}

// True when the threat at from sees a pixel of the npc where it stands or at its canonical, either of which makes
// it leave.
bool is_flanked_from(cover_scene& s, point from)
{
    if (is_body_exposed_at(s, from, s.npc->position()))
        return true;
    const auto& c = *s.status().cover;
    return is_body_exposed_at(s, from, c.canonical);
}

// Replaces out with the points of path's segments, a px apart.
void path_points(ArrayView<const point> path, Array<point>& out)
{
    auto count = 1u;
    for (const auto& [a, b] : pairwise(path))
        count += (u32)Math::ceil(Vector2d(b - a).length());
    arrayClear(out);
    arrayReserve(out, count);
    arrayAppend(out, path.front());
    for (const auto& [a, b] : pairwise(path))
    {
        const auto d = Vector2d(b - a);
        const auto n = (u32)Math::ceil(d.length());
        for (auto j = 1u; j <= n; j++)
            arrayAppend(out, a + Vector2i(Math::round(d*j/n)));
    }
}

double path_length(ArrayView<const point> path)
{
    auto len = 0.;
    for (const auto& [a, b] : pairwise(path))
        len += Vector2d(b - a).length();
    return len;
}

// Returns a path for the threat along which is_flanked_from() holds only within a tile of its end. It ends half a
// tile past where is_flanked_from() first holds, on its way to a spot 2 to 5 tiles from the npc or a tile center.
path_search_result flank_route(cover_scene& s)
{
    const auto npc = s.npc->position(), from = s.threat->position();
    const auto size = Vector2ui(s.threat->bbox_size);
    const auto lo = 2*(int)tile_size_xy, hi = (int)((TILE_MAX_DIM - 3)*tile_size_xy);
    Array<point> pts;
    const auto route_to = [&](point p) -> Optional<path_search_result> {
        const auto px = Vector3i(p).xy();
        if (p.chunk3() != ch || (px < Vector2i{lo}).any() || (px > Vector2i{hi}).any())
            return {};
        if (!is_passable(s.w, p, body) || !is_flanked_from(s, p))
            return {};
        const auto toward = s.A.Dijkstra<0, false>(s.w, from, p, chunk_size_xy, size,
                                                    Search::blocks_all_but(s.threat->id));
        if (!toward.is_found())
            return {};
        path_points(toward.path(), pts);
        auto first = 0u;
        while (first < pts.size() && !is_flanked_from(s, pts[first]))
            first++;
        if (first == 0 || first == pts.size())
            return {};
        const auto end = pts[Math::min(first + half_tile<u32>, (u32)pts.size() - 1)];
        auto route = s.A.Dijkstra<0, false>(s.w, from, end, chunk_size_xy, size, Search::blocks_all_but(s.threat->id));
        if (!route.is_found() || !is_flanked_from(s, end))
            return {};
        path_points(route.path(), pts);
        auto ok = true;
        for (const auto& x : pts)
            ok &= point::distance(x, end) <= tile_size_xy || !is_flanked_from(s, x);
        if (!ok)
            return {};
        return move(route);
    };
    const auto v = Vector2d(from - npc);
    const auto a0 = std::atan2(v.y(), v.x());
    for (const auto r : { 5., 4., 3., 2. })
        for (const auto k : { 2, 6, 3, 5, 4, 1, 7 })
        {
            const auto a = a0 + k * Math::Constants<double>::pi() / 4;
            const auto p = npc + Vector2i(Math::round(Vector2d{std::cos(a), std::sin(a)} * r * tile_size_xy));
            if (auto route = route_to(p))
                return move(*route);
        }
    for (auto y = 2u; y <= TILE_MAX_DIM - 3; y++)
        for (auto x = 2u; x <= TILE_MAX_DIM - 3; x++)
            if (auto route = route_to(point{ch, {x, y}, {}}))
                return move(*route);
    fm_abort("no flank route");
}

// The threat walks a flank_route() 16 times around cover_scene's wall and 64 px blocks. Once seen, the npc must
// hide again within 1.25 times its shortest walk. Without threat_reach it stays hidden until the threat sees it.
void test_cover_script_rehides(u32 threat_reach)
{
    using walk_result = critter::walk_result;
    // Each time the threat flanked the npc and the npc hid again: where it stood, where it hid, and the updates
    // between.
    struct return_to_cover { point from, to; u32 num_updates; };
    cover_scene s{point{ch, {10, 8}, {}}};
    const local_coords blocks[] = { {3, 3}, {8, 3}, {12, 3}, {3, 8}, {12, 8}, {3, 12}, {8, 12}, {12, 12} };
    for (const auto tile : blocks)
        add_blocker(s.w, tile, {64, 64});
    rebuild(s.w);
    auto o = Cover::Script::options{};
    o.hold = Cover::Script::options::hold_phase::hidden;
    o.threat_reach = threat_reach;
    Cover::Script::set_options(*s.npc, o);
    s.step_until(state::hidden);
    for (auto i = 0u; i < 16; i++)
    {
        auto route = flank_route(s);
        const auto end = route.path().back();
        const auto route_len = path_length(route.path());
        critter_walk walk{move(route)};
        auto arrived = false, flanked = false;
        auto walked = 0u, updates = 0u, retreating = 0u, seen = 0u;
        auto was_flanked_since_hiding = false;
        point flanked_at;
        Array<return_to_cover> returns_to_cover;
        arrayReserve(returns_to_cover, 16);
        for (auto frames = 0u; ; frames++)
        {
            fm_assert(frames < 60*s.fps);
            if (!arrived)
            {
                auto ti = s.threat->index();
                const auto r = walk.update(s.threat, ti, s.frame);
                fm_assert(r == walk_result::none || r == walk_result::arrived);
                arrived = r == walk_result::arrived;
                walked++;
            }
            if (!was_flanked_since_hiding && is_flanked_from(s, s.threat->position()))
            {
                fm_assert(flanked || point::distance(s.threat->position(), end) <= tile_size_xy);
                flanked = true;
                was_flanked_since_hiding = true;
                flanked_at = s.npc->position();
                updates = 0;
            }
            const auto was_hidden = s.status().st == state::hidden;
            s.step();
            const auto t = s.status();
            fm_assert(flanked || threat_reach || t.st == state::hidden);
            retreating += t.st == state::find_retreat || t.st == state::retreat;
            seen += is_body_exposed_at(s, s.threat->position(), s.npc->position());
            auto is_in_cover = false;
            if (t.st == state::hidden)
            {
                const auto& c = *t.cover;
                is_in_cover = s.npc->position() == c.pos;
            }
            updates++;
            if (is_in_cover && !was_hidden && was_flanked_since_hiding)
            {
                arrayAppend(returns_to_cover, return_to_cover{flanked_at, s.npc->position(), updates});
                was_flanked_since_hiding = false;
            }
            if (arrived && is_in_cover)
                break;
        }
        fm_assert(flanked || threat_reach);
        const auto& c = *s.status().cover;
        const auto cover = c.pos;
        // The threat and the npc are made alike, so they walk as fast.
        const auto px_per_update = route_len / walked;
        for (const auto& r : returns_to_cover)
        {
            const auto shortest = s.A.Dijkstra<0, false>(s.w, r.from, r.to, chunk_size_xy, body,
                                                         Search::blocks_all_but(s.npc->id));
            fm_assert(shortest.is_found());
            const auto limit = 1.25 * path_length(shortest.path()) / px_per_update;
            fm_assert(r.num_updates <= limit + 5);
        }
        fm_assert(retreating < s.fps/4);
        fm_assert(seen < s.fps/6);
        fm_assert(is_safe_from_shots_at(s.w, end, s.threat->id, cover, body, s.npc->id));
    }
}

// cover_scene's threat moves while the npc walks a path to cover, and then sees the cover spot but not canonical.
// The npc walks to the moved cover spot without stepping on the old one.
void test_cover_script_walks_to_moved_cover_spot()
{
    cover_scene s;
    s.step();
    s.finish_search();
    const auto t0 = s.status();
    fm_assert(t0.st == state::to_cover && t0.cover);
    const auto& c0 = *t0.cover;
    fm_assert(c0.pos != c0.canonical);
    const auto sign = Vector3i(c0.pos).y() < Vector3i(c0.canonical).y() ? -1 : 1;
    Optional<point> to;
    for (auto dy = 4; dy <= 320 && !to; dy += 4)
        if (const auto p = s.threat->position() + Vector2i{0, sign*dy};
            is_body_exposed_at(s, p, c0.pos) && !is_body_exposed_at(s, p, c0.canonical))
            to = p;
    fm_assert(to);
    s.move_threat(*to);
    for (auto frames = 0u; s.status().st != state::hidden; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
        fm_assert(s.status().st == state::to_cover || s.status().st == state::hidden);
        fm_assert(s.npc->position() != c0.pos);
    }
    const auto t = s.status();
    const auto& c = *t.cover;
    fm_assert(c.pos != c0.pos && s.npc->position() == c.pos);
    fm_assert(is_safe_from_shots_at(s.w, *to, s.threat->id, c.pos, body, s.npc->id));
}

using fallback = Cover::Script::options::fallback;

void move_npc(critter& npc, point pos)
{
    auto i = npc.index();
    npc.teleport_to(i, pos, rotation_COUNT);
}

void move_npc(cover_scene& s, point pos) { move_npc(*s.npc, pos); }

// test_cover_script_rehides' blocks, with the npc and the threat where its round 6 flanks the npc. Returns block
// {3,8}.
bptr<scenery> rehides_round_6_scene(cover_scene& s)
{
    const local_coords blocks[] = { {3, 3}, {8, 3}, {12, 3}, {3, 8}, {12, 8}, {3, 12}, {8, 12}, {12, 12} };
    bptr<scenery> block_3_8;
    for (auto i = 0u; i < std::size(blocks); i++)
    {
        auto b = add_blocker(s.w, blocks[i], {64, 64});
        if (i == 3)
            block_3_8 = move(b);
    }
    rebuild(s.w);
    move_npc(s, point{ch, {2, 8}, {20, -1}});
    s.move_threat(point{ch, {4, 6}, {12, 27}});
    return block_3_8;
}

// In rehides_round_6_scene, is_seen_on_path rejects the path south, which the threat sees through the gap between
// blocks {3,8} and {3,12}, and accepts the path along block {3,8}.
void test_seen_on_path()
{
    cover_scene s{point{ch, {10, 8}, {}}};
    rehides_round_6_scene(s);
    Cover::spot_tests t{s.A, s.threat->id, 0};
    const auto threat = s.threat->position();
    const Cover::Script::options o{};

    const auto south = t.path_to(*s.npc, point{ch, {3, 13}, {8, -20}});
    fm_assert(south.is_found());
    fm_assert(t.is_seen_on_path(*s.npc, o, threat, south));
    fm_assert_equal(65u, t.counters.num_path_body_checks);

    const auto along_block = t.path_to(*s.npc, point{ch, {2, 9}, {20, -28}});
    fm_assert(along_block.is_found());
    fm_assert(!t.is_seen_on_path(*s.npc, o, threat, along_block));
    fm_assert_equal(65u + 29u, t.counters.num_path_body_checks);
}

// Returns search.tick()'s result for an update in a new world frame, which has all of the frame's octant fills.
auto tick_in_next_frame(Cover::cover_search& search, critter& npc, Cover::spot_tests& t,
                        const Cover::Script::options& o, point from, point threat)
{
    npc.world().increment_frame_no();
    return search.tick(npc, t, o, from, threat, Grid::Cover::max_octant_fills_per_frame);
}

// Calls search.tick() until an update tests a path with is_seen_on_path, which must not end the search.
void tick_until_path_checked(cover_scene& s, Cover::spot_tests& t, Cover::cover_search& search,
                             const Cover::Script::options& o, point from, point threat)
{
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 100);
        const auto checks = t.counters.num_path_body_checks;
        fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, threat).done);
        if (t.counters.num_path_body_checks != checks)
            return;
    }
}

// Calls search.tick() in the 4 updates after the one that kept a path. Each must reject another path or run out
// of body checks.
void tick_rejecting_paths(cover_scene& s, Cover::spot_tests& t, Cover::cover_search& search,
                          const Cover::Script::options& o, point from, point threat)
{
    for (auto i = 0u; i < 4; i++)
    {
        const auto checks = t.counters.num_path_body_checks, body_checks = t.counters.num_body_checks;
        fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, threat).done);
        fm_assert(t.counters.num_path_body_checks != checks ||
                  t.counters.num_body_checks - body_checks == Cover::max_search_body_checks_per_update);
    }
}

const point exposed_cover_end{ch, {2, 12}, {20, 12}};

// In rehides_round_6_scene with the npc at (128, 576), the threat at (832, 192) and no fallback spot kept, the
// search keeps the first path is_seen_on_path rejects, to (148, 780), and returns it 5 updates later.
void test_search_takes_exposed_cover(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    rehides_round_6_scene(s);
    move_npc(s, point{ch, {2, 9}, {}});
    s.move_threat(point{ch, {13, 3}, {}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach, .last_resort = fallback::none};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    tick_rejecting_paths(s, t, search, o, from, threat);
    const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat);
    fm_assert(r.done && r.cover && r.cover->end == exposed_cover_end);
    fm_assert_equal(5u, t.counters.num_dijkstra_calls);
    fm_assert(t.is_seen_on_path(*s.npc, o, threat, r.cover->path));
}

// As in test_search_takes_exposed_cover, but the threat moves to (464, 304), on its bearing from the npc, where it
// sees the kept path's spot, so the search goes on.
void test_search_drops_exposed_cover_now_seen(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    rehides_round_6_scene(s);
    move_npc(s, point{ch, {2, 9}, {}});
    s.move_threat(point{ch, {13, 3}, {}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach, .last_resort = fallback::none};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    tick_rejecting_paths(s, t, search, o, from, threat);
    const point moved{ch, {7, 5}, {16, -16}};
    s.move_threat(moved);
    fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, moved).done);
}

// Behind the pillar at (668, 512) the npc is hidden from the threat, so every path to the wall's west face is
// exposed. After the threat moves within its octant, the threat in a neighbor octant sees the kept spot.
void test_search_drops_exposed_cover_seen_by_threat_in_neighbor_octant()
{
    auto w = world();
    add_ground(w);
    add_blocker(w, {8, 8}, {16, 96});
    add_blocker(w, {10, 8}, {32, 32}, {28, 0});
    rebuild(w);
    const auto threat_critter = add_critter(w, point{ch, {14, 8}, {}});
    const auto npc = add_critter(w, point{ch, {10, 8}, {}});
    astar A;
    Cover::spot_tests t{A, threat_critter->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = 0, .last_resort = fallback::none};
    const auto from = npc->position(), threat = threat_critter->position(), moved = threat + Vector2i{40, -24};
    const Cover::Point::spot kept{point{ch, {8, 7}, {-20, 30}}, {1, 0}};
    fm_assert(Cover::Point::nearest_octant(Vector2(moved - from)) ==
              Cover::Point::nearest_octant(Vector2(threat - from)));
    fm_assert(t.is_hidden_at(*npc, moved, kept.pos, kept.axis));
    fm_assert(!t.is_hidden_from_threat_in_neighbor_octants(*npc, o, moved, kept));
    search.begin(from, threat);
    for (auto i = 0u; !t.counters.num_path_body_checks; i++)
    {
        fm_assert(i < 20);
        fm_assert(!tick_in_next_frame(search, *npc, t, o, from, threat).done);
    }
    {
        auto i = threat_critter->index();
        threat_critter->teleport_to(i, moved, rotation_COUNT);
    }
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 400);
        if (const auto r = tick_in_next_frame(search, *npc, t, o, from, moved); r.done)
        {
            fm_assert(!r.cover || t.is_hidden_at(*npc, moved, r.cover->spot.pos, r.cover->spot.axis) &&
                                  t.is_hidden_from_threat_in_neighbor_octants(*npc, o, moved, r.cover->spot));
            break;
        }
    }
}

// As in test_search_takes_exposed_cover, but the search also keeps peekless_spots, which block {3,8} hides.
// Without the block the search drops them, so it returns exposed_cover_end.
void test_search_takes_exposed_cover_over_seen_peekless_spot(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    const auto block = rehides_round_6_scene(s);
    move_npc(s, point{ch, {2, 9}, {}});
    s.move_threat(point{ch, {13, 3}, {}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    fm_assert(search.has_last_resort());
    s.w[ch].remove_object(*block, block->index());
    rebuild(s.w);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 4);
        if (const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat); r.done)
        {
            fm_assert(r.cover && r.cover->end == exposed_cover_end);
            break;
        }
    }
}

// The npc stands south of a 64x16 block, whose south face the reach sees and the threat doesn't. The search keeps
// a spot there. Without the block it drops the spot and returns (468, 532), whose path it rejected.
void test_search_takes_exposed_cover_over_seen_in_reach_spot(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    const auto block = add_blocker(s.w, {3, 8}, {64, 16});
    rebuild(s.w);
    move_npc(s, point{ch, {3, 8}, {-16, 24}});
    s.move_threat(point{ch, {4, 7}, {-16, 0}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    fm_assert(search.has_last_resort());
    s.w[ch].remove_object(*block, block->index());
    rebuild(s.w);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 4);
        if (const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat); r.done)
        {
            fm_assert(r.cover && r.cover->is_hidden_from_reach);
            fm_assert(r.cover->spot.pos == point{ch, {7, 8}, {20, 20}});
            break;
        }
    }
}

// As test_search_takes_exposed_cover_over_seen_in_reach_spot, with the npc on the in_reach spot (172, 532). With
// 1 octant only is_hidden_at drops that spot once the threat sees it, as the npc needs no path there.
void test_search_drops_seen_in_reach_spot_under_npc(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    const auto block = add_blocker(s.w, {3, 8}, {64, 16});
    rebuild(s.w);
    move_npc(s, point{ch, {3, 8}, {-20, 20}});
    s.move_threat(point{ch, {4, 7}, {-16, 0}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.octants = 1, .threat_reach = threat_reach};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    fm_assert(search.has_last_resort());
    s.w[ch].remove_object(*block, block->index());
    rebuild(s.w);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 4);
        if (const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat); r.done)
        {
            fm_assert(r.cover && r.cover->is_hidden_from_reach);
            fm_assert(r.cover->spot.pos == point{ch, {7, 8}, {20, 20}});
            break;
        }
    }
}

// In rehides_round_6_scene with the npc at (896, 256) and the threat at (704, 704), the search rejects a path,
// keeps the in_reach spot (804, 468) within 4 updates, and returns it in the next update.
void test_fallback_after_exposed_cover_ends_search(u32 threat_reach)
{
    cover_scene s{point{ch, {10, 8}, {}}};
    rehides_round_6_scene(s);
    move_npc(s, point{ch, {14, 4}, {}});
    s.move_threat(point{ch, {11, 11}, {}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach};
    const auto from = s.npc->position(), threat = s.threat->position();
    search.begin(from, threat);
    tick_until_path_checked(s, t, search, o, from, threat);
    fm_assert(!search.has_last_resort());
    for (auto i = 0u; !search.has_last_resort(); i++)
    {
        fm_assert(i < 4);
        fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, threat).done);
    }
    const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat);
    fm_assert(r.done && r.cover && !r.cover->is_hidden_from_reach);
    fm_assert(r.cover->spot.pos == point{ch, {13, 7}, {-28, 20}});
}

// At a radius of 3 chunks, remove_spots_outside_disc keeps a spot 3008 px from center and removes one at 3136 px.
void test_unreachable_spots_outside_disc_removed()
{
    auto w = world();
    for (const auto x : { (i16)2, (i16)3 })
        w[chunk_coords_{x, 0, 0}];
    const auto center = point{chunk_coords_{0, 0, 0}, {0, 0}, {}};
    const auto inside = point{chunk_coords_{2, 0, 0}, {15, 0}, {}};
    const auto outside = point{chunk_coords_{3, 0, 0}, {1, 0}, {}};
    Cover::unreachable_spots u;
    u.add_failed(w, inside, 0);
    u.add_failed(w, outside, 0);
    fm_assert(u.can_move_straight_to_listed_spot(w, outside, Vector2i(body), Search::never_continue));
    u.remove_spots_outside_disc(center, 3*chunk_size_xy);
    fm_assert(u.can_move_straight_to_listed_spot(w, inside, Vector2i(body), Search::never_continue));
    fm_assert(!u.can_move_straight_to_listed_spot(w, outside, Vector2i(body), Search::never_continue));
    u.remove_spots_outside_disc(center, 0);
    fm_assert(!u.can_move_straight_to_listed_spot(w, inside, Vector2i(body), Search::never_continue));
}

// A change of the threat's octant resumes that octant's tiles and keeps the origin, also with from elsewhere, as
// in state::search after a retreat walk that left the search's origin where it was.
void test_search_resumes_octant_away_from_origin()
{
    cover_scene s;
    s.w[ch].remove_object(*s.wall, s.wall->index());
    rebuild(s.w);
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{};
    const auto origin = s.npc->position(), threat = s.threat->position();
    const auto north = origin - Vector2i{0, 4*tile_size_xy};
    fm_assert(Cover::Point::nearest_octant(Vector2(threat - origin)) !=
              Cover::Point::nearest_octant(Vector2(north - origin)));
    search.begin(origin, threat);
    for (auto i = 0u; i < 4; i++)
        fm_assert(!tick_in_next_frame(search, *s.npc, t, o, origin, threat).done);
    const auto tile = search.progress().tile;
    fm_assert(tile > 0);
    const auto from = origin + Vector2i{0, 3*tile_size_xy};
    move_npc(s, from);
    s.move_threat(north);
    fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, north).done);
    fm_assert(search.from() == origin);
    s.move_threat(threat);
    fm_assert(!tick_in_next_frame(search, *s.npc, t, o, from, threat).done);
    fm_assert(search.progress().tile > tile);
}

// Replaces cover_scene's wall with one length px long at the same center.
void resize_wall(cover_scene& s, u32 length)
{
    s.w[ch].remove_object(*s.wall, s.wall->index());
    s.wall = add_blocker(s.w, {7, 8}, {16, (u8)length});
}

// With the npc east of add_longer_wall's wall, the search keeps (300, 508) behind it, with no peek spot or path,
// and (468, 508) behind cover_scene's wall, 48 px long here, with a path. The search must end in cover.
void test_search_takes_reachable_fallback_spot(u32 threat_reach)
{
    cover_scene s{point{ch, {6, 8}, {}}};
    resize_wall(s, 48);
    for (const auto y : { (u8)5, (u8)8, (u8)11 })
        add_blocker(s.w, {5, y}, {16, 200});
    rebuild(s.w);
    move_npc(s, point{ch, {6, 8}, {-32, 0}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    fm_assert(!t.path_to(*s.npc, point{ch, {5, 8}, {-20, -4}}).is_found());
    fm_assert(t.path_to(*s.npc, point{ch, {7, 8}, {20, -4}}).is_found());
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach};
    const auto from = s.npc->position(), threat = s.threat->position();
    // The first search finds no path to (300, 508), (300, 436) or (300, 580), even with critters let through, so
    // the second skips them.
    for (const auto num_dijkstra_calls : { 7u, 1u })
    {
        const auto n = t.counters.num_dijkstra_calls;
        search.begin(from, threat);
        for (auto i = 0u; ; i++)
        {
            fm_assert(i < 400);
            if (const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat); r.done)
            {
                fm_assert(r.cover && r.cover->path.is_found());
                move_npc(s, r.cover->end);
                fm_assert(is_safe_from_shots_at(s.w, threat, s.threat->id, r.cover->end, body, s.npc->id));
                move_npc(s, from);
                break;
            }
        }
        fm_assert(t.counters.num_dijkstra_calls - n == num_dijkstra_calls);
    }
}

// In test_search_takes_reachable_fallback_spot's scene, a search lists (300, 508) as unreachable. From (256, 512),
// where a path reaches it, a search skips it until unreachable_spot_retry_time passed, and then takes it.
void test_search_retries_unreachable_spot(u32 threat_reach)
{
    cover_scene s{point{ch, {6, 8}, {}}};
    resize_wall(s, 48);
    for (const auto y : { (u8)5, (u8)8, (u8)11 })
        add_blocker(s.w, {5, y}, {16, 200});
    rebuild(s.w);
    move_npc(s, point{ch, {6, 8}, {-32, 0}});
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = threat_reach};
    const auto threat = s.threat->position();
    const point unreachable{ch, {5, 8}, {-20, -4}};
    const auto search_cover = [&] {
        const auto from = s.npc->position();
        search.begin(from, threat);
        for (auto i = 0u; ; i++)
        {
            fm_assert(i < 400);
            if (const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat); r.done)
            {
                if (r.cover)
                    return Optional<point>{r.cover->spot.pos};
                else
                    return Optional<point>{};
            }
        }
    };
    fm_assert(search_cover() != unreachable);
    move_npc(s, point{ch, {4, 8}, {}});
    fm_assert(t.path_to(*s.npc, unreachable).is_found());
    fm_assert(search_cover() != unreachable);
    s.w.advance_game_time(Cover::unreachable_spot_retry_time);
    fm_assert(search_cover() == unreachable);
}

// The threat and the npc each stand 64 px east of one of two walls 584 px long. The first spot listed,
// (300, 508), has no peek spot or path, and the search must still find cover hidden from reach.
void test_search_takes_reachable_peekless_spot()
{
    auto w = world();
    add_ground(w);
    for (const auto x : { (u8)5, (u8)9 })
        for (const auto y : { (u8)5, (u8)8, (u8)11 })
            add_blocker(w, {x, y}, {16, 200});
    rebuild(w);
    const auto threat = add_critter(w, point{ch, {10, 8}, {}});
    const auto npc = add_critter(w, point{ch, {6, 8}, {}});
    auto A = astar{};
    Cover::spot_tests t{A, threat->id, 0};
    fm_assert(!t.path_to(*npc, point{ch, {5, 8}, {-20, -4}}).is_found());
    Cover::cover_search search;
    const Cover::Script::options o{};
    const auto from = npc->position(), threat_pos = threat->position();
    search.begin(from, threat_pos);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 400);
        if (const auto r = tick_in_next_frame(search, *npc, t, o, from, threat_pos); r.done)
        {
            fm_assert(r.cover && r.cover->path.is_found() && r.cover->is_hidden_from_reach);
            move_npc(*npc, r.cover->end);
            fm_assert(is_safe_from_shots_at(w, threat_pos, threat->id, r.cover->end, body, npc->id));
            break;
        }
    }
}

// As test_search_takes_reachable_peekless_spot, with the west wall 968 px long. The 5 spots tried first behind it
// have no path, even without critters, and the search must still take (556, 508) behind the east wall.
void test_search_takes_peekless_spot_after_5_unreachable()
{
    auto w = world();
    add_ground(w);
    for (const auto y : { (u8)2, (u8)5, (u8)8, (u8)11, (u8)14 })
        add_blocker(w, {5, y}, {16, 200});
    for (const auto y : { (u8)5, (u8)8, (u8)11 })
        add_blocker(w, {9, y}, {16, 200});
    rebuild(w);
    const auto threat = add_critter(w, point{ch, {10, 8}, {}});
    const auto npc = add_critter(w, point{ch, {6, 8}, {}});
    auto A = astar{};
    Cover::spot_tests t{A, threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{};
    const auto from = npc->position(), threat_pos = threat->position();
    search.begin(from, threat_pos);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 400);
        if (const auto r = tick_in_next_frame(search, *npc, t, o, from, threat_pos); r.done)
        {
            fm_assert(r.cover && r.cover->path.is_found() && r.cover->is_hidden_from_reach);
            fm_assert(r.cover->spot.pos == point{ch, {9, 8}, {-20, -4}});
            move_npc(*npc, r.cover->end);
            fm_assert(is_safe_from_shots_at(w, threat_pos, threat->id, r.cover->end, body, npc->id));
            break;
        }
    }
    // A failed path_to and its rerun for each of the 5 spots, and the path found.
    fm_assert_equal(11u, t.counters.num_dijkstra_calls);
}

// A pen of shoot_through fences encloses the wall 64 px west of the threat. The in_reach spots behind it, which
// the fewest reach positions see, have no path, and the search must take (660, 508) behind the wall 128 px east.
void test_search_takes_reachable_in_reach_spot()
{
    auto w = world();
    add_ground(w);
    const point wall_center{ch, {7, 8}, {}};
    add_blocker(w, wall_center.local(), {16, 64}, wall_center.offset());
    const Vector2i pen[][2] = {
        {{120, 16}, {-28, -80}}, {{120, 16}, {-28, 80}}, {{16, 144}, {-80, 0}}, {{16, 144}, {24, 0}},
    };
    for (const auto& [size, off] : pen)
    {
        const auto p = wall_center + off;
        add_blocker(w, p.local(), Vector2ub(size), p.offset(), pass_mode::shoot_through);
    }
    add_blocker(w, {10, 8}, {16, 48});
    rebuild(w);
    const auto threat = add_critter(w, point{ch, {8, 8}, {}});
    const auto npc = add_critter(w, point{ch, {12, 8}, {}});
    auto A = astar{};
    Cover::spot_tests t{A, threat->id, 0};
    fm_assert(!t.path_to(*npc, point{ch, {7, 8}, {-20, -4}}).is_found());
    const auto num_dijkstra_calls = t.counters.num_dijkstra_calls;
    Cover::cover_search search;
    const Cover::Script::options o{};
    const auto from = npc->position(), threat_pos = threat->position();
    search.begin(from, threat_pos);
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 400);
        if (const auto r = tick_in_next_frame(search, *npc, t, o, from, threat_pos); r.done)
        {
            fm_assert(r.cover && r.cover->path.is_found() && !r.cover->is_hidden_from_reach);
            fm_assert(r.cover->spot.pos == point{ch, {10, 8}, {20, -4}});
            move_npc(*npc, r.cover->end);
            fm_assert(is_safe_from_shots_at(w, threat_pos, threat->id, r.cover->end, body, npc->id));
            break;
        }
    }
    // A failed path_to and its rerun for (428, 508), and the path found.
    fm_assert_equal(3u, t.counters.num_dijkstra_calls - num_dijkstra_calls);
}

// True when a point on an 8 px grid within r px of the threat can shoot the npc at pos. Distances are measured as
// reach_positions() measures them on open ground.
bool seen_within(cover_scene& s, point pos, int r)
{
    constexpr auto div = (int)astar::default_div_size;
    const auto t = Vector3i(s.threat->position()).xy();
    const auto cell = floor_divmod<div>(t + Vector2i{half_tile<int>}).first();
    const auto center = s.threat->position() + (cell*div + Vector2i{div/2 - half_tile<int>} - t);
    const auto n = r/8;
    for (auto j = -n; j <= n; j++)
        for (auto i = -n; i <= n; i++)
        {
            if ((i*i + j*j)*64 <= r*r &&
                !is_safe_from_shots_at(s.w, center + Vector2i{i, j}*8, s.threat->id, pos, body, s.npc->id))
                return true;
        }
    return false;
}

// Replaces cover_scene's wall with one 448 px long, centered 2 tiles west of it.
void add_long_wall(cover_scene& s)
{
    s.w[ch].remove_object(*s.wall, s.wall->index());
    add_blocker(s.w, {5, 8}, {16, 240}, {0, -104});
    add_blocker(s.w, {5, 8}, {16, 240}, {0, 104});
    rebuild(s.w);
}

// Behind add_long_wall's wall with threat_reach 4 tiles, testing a spot against reach_positions() takes more body
// checks than an update allows. The search stays within the cap and returns a spot no reach position sees.
void test_search_caps_body_checks_per_update(bool is_threat_walking)
{
    cover_scene s;
    add_long_wall(s);
    Cover::spot_tests t{s.A, s.threat->id, 0};
    Cover::cover_search search;
    const Cover::Script::options o{.threat_reach = 4*(u32)tile_size_xy, .needs_peek = false};
    const auto from = s.npc->position(), threat0 = s.threat->position();
    fm_assert(t.reach_positions(*s.npc, o, threat0).size() > Cover::max_search_body_checks_per_update);
    search.begin(from, threat0);
    auto threat = threat0;
    auto is_cap_reached = false;
    for (auto i = 0u; ; i++)
    {
        fm_assert(i < 100);
        // 8 px per update, east for 16 updates and then west, so the threat stays in the chunk.
        if (const auto k = (int)(i % 32); is_threat_walking)
        {
            threat = threat0 + Vector2i{8*(k < 16 ? k : 32 - k), 0};
            s.move_threat(threat);
        }
        const auto n = t.counters.num_body_checks;
        const auto r = tick_in_next_frame(search, *s.npc, t, o, from, threat);
        const auto num_body_checks = t.counters.num_body_checks - n;
        fm_assert(num_body_checks <= Cover::max_search_body_checks_per_update);
        is_cap_reached |= num_body_checks == Cover::max_search_body_checks_per_update;
        if (r.done)
        {
            fm_assert(r.cover && r.cover->is_hidden_from_reach);
            const auto& spot = r.cover->spot;
            for (const auto& pt : t.reach_positions(*s.npc, o, threat))
                fm_assert(t.is_hidden_at(*s.npc, pt, spot.pos, spot.axis));
            break;
        }
    }
    fm_assert(is_cap_reached);
}

// With needs_peek, the npc skips the spots near add_long_wall's middle, which have no peek spot, and hides nearer
// an end. When the option is turned off during the search, the npc hides at the middle.
void test_cover_script_needs_peek(bool turned_off)
{
    cover_scene s;
    add_long_wall(s);
    auto o = Cover::Script::options{};
    // cover_end would move a spot at the middle to the wall's end, which has a peek spot.
    o.max_cover_end_dist = 0;
    Cover::Script::set_options(*s.npc, o);
    if (turned_off)
    {
        s.step();
        fm_assert(s.status().st == state::search);
        o.needs_peek = false;
        Cover::Script::set_options(*s.npc, o);
    }
    s.step_until(state::hidden);
    const auto t = s.status();
    const auto& c = *t.cover;
    fm_assert(s.npc->position() == c.pos);
    fm_assert(turned_off != !!Cover::Script::find_peek(*s.npc, {c.canonical, {1, 0}}));
}

// add_long_wall's blockers go away while the npc searches, testing only where the threat stands, after it listed
// the spots behind them. No cover is left, so the search ends without one.
void test_cover_script_search_cover_removed()
{
    cover_scene s;
    s.w[ch].remove_object(*s.wall, s.wall->index());
    const bptr<scenery> walls[] = {
        add_blocker(s.w, {5, 8}, {16, 240}, {0, -104}),
        add_blocker(s.w, {5, 8}, {16, 240}, {0, 104}),
    };
    rebuild(s.w);
    Cover::Script::set_options(*s.npc, {.octants = 0, .max_cover_end_dist = 0, .threat_reach = 0,
                                        .last_resort = fallback::none});
    for (auto frames = 0u; s.status().counters.num_rays == 0; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
    }
    const auto t0 = s.status();
    fm_assert(t0.st == state::search && t0.counters.num_dijkstra_calls == 0);
    for (const auto& x : walls)
        s.w[ch].remove_object(*x, x->index());
    rebuild(s.w);
    s.finish_search();
    const auto t = s.status();
    fm_assert(t.st == state::seek && !t.cover);
}

// The threat stands 56 px east of cover_scene's wall, 40 px long here, or 24 px with has_side_walls, and the npc
// 56 px west. has_side_walls adds walls 2 tiles east from the wall's ends. Returns where the npc hides.
point threat_reach_hides(u32 threat_reach, bool has_side_walls)
{
    cover_scene s{point{ch, {8, 8}, has_side_walls ? Vector2b{-32, 0} : Vector2b{}}};
    move_npc(s, point{ch, {6, 8}, {}});
    // With a wall 48 to 72 px long, a threat_lattice() point sees the npc walking to the block, so the search
    // returns the wall's in_reach spot.
    constexpr u32 wall_length = 40;
    resize_wall(s, wall_length);
    add_blocker(s.w, {2, 8}, {64, 64});
    if (has_side_walls)
    {
        constexpr auto dy = (i8)(wall_length/2 + 8);
        add_blocker(s.w, {8, 8}, {136, 16}, {-4, -dy});
        add_blocker(s.w, {8, 8}, {136, 16}, {-4, dy});
    }
    rebuild(s.w);
    auto o = Cover::Script::options{.threat_reach = threat_reach};
    // The wall hides the gun of an npc behind the block from the threat.
    o.needs_peek = false;
    Cover::Script::set_options(*s.npc, o);
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
    // A point north-west of the wall's end sees the spot behind it. Without side walls, the threat can walk there.
    fm_assert(!has_side_walls || seen_within(s, pos, (int)threat_reach));
    return pos;
}

// With threat_reach, the npc hides behind threat_reach_hides's block. With 0, it hides behind the wall.
void test_cover_script_threat_reach_skips(u32 threat_reach)
{
    const point wall{ch, {7, 8}, {}}, block{ch, {2, 8}, {}};
    fm_assert(point::distance(threat_reach_hides(threat_reach, false), block) < tile_size_xy);
    fm_assert(point::distance(threat_reach_hides(0, false), wall) < 2*(u32)tile_size_xy);
}

// With threat_reach_hides's side walls, the npc hides behind the wall though a point within threat_reach px of the
// threat sees it there, as the threat would walk farther to get to that point.
void test_cover_script_threat_reach_wall(u32 threat_reach)
{
    const point wall{ch, {7, 8}, {}};
    fm_assert(point::distance(threat_reach_hides(threat_reach, true), wall) < tile_size_xy);
}

// With threat_reach, no point within that many px of cover_scene's threat sees the npc at its cover. With 0,
// cover_end moves the npc along the wall to where points within 128 px see it.
void test_cover_script_cover_end_reach(u32 threat_reach)
{
    cover_scene s;
    Cover::Script::set_options(*s.npc, {.threat_reach = threat_reach});
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
    fm_assert(!threat_reach == seen_within(s, pos, threat_reach ? (int)threat_reach : 2*tile_size_xy));
}

// Walls a shot passes box in cover_scene's threat, so the threat reaches no farther than its cell and cover_end
// slides the npc's spot farther along the wall. Once they're gone, send_to_cover takes the search's cover again.
void test_cover_script_cover_end_after_pass_change()
{
    cover_scene s;
    s.step_until(state::hidden);
    const auto t0 = s.status();
    const auto& c0 = *t0.cover;
    const Cover::Point::spot spot{c0.canonical, c0.axis};
    const Vector2i walls[][2] = {
        {{72, 16}, {0, -28}}, {{72, 16}, {0, 28}}, {{16, 72}, {-28, 0}}, {{16, 72}, {28, 0}},
    };
    bptr<scenery> box[std::size(walls)];
    for (auto& [b, wall] : zip(box, walls))
    {
        const auto p = s.threat->position() + wall[1];
        b = add_blocker(s.w, p.local(), Vector2ub(wall[0]), p.offset(), pass_mode::shoot_through);
    }
    rebuild(s.w);
    fm_assert(Cover::Script::send_to_cover(*s.npc, spot));
    const auto& c1 = *s.status().cover;
    const auto boxed = c1.pos;
    const auto canonical = c0.canonical;
    fm_assert(point::distance(boxed, canonical) > point::distance(c0.pos, canonical));
    for (const auto& b : box)
        s.w[ch].remove_object(*b, b->index());
    rebuild(s.w);
    fm_assert(Cover::Script::send_to_cover(*s.npc, spot));
    const auto& c2 = *s.status().cover;
    fm_assert(c2.pos == c0.pos);
}

// Replaces cover_scene's wall with one 584 px long, 56 px west of a threat at tile (6, 8). The wall hides the gun
// of an npc behind it within max_peek_spot_dist of any spot there, so no spot has a peek spot.
void add_longer_wall(cover_scene& s)
{
    s.w[ch].remove_object(*s.wall, s.wall->index());
    for (const auto y : { (u8)5, (u8)8, (u8)11 })
        add_blocker(s.w, {5, y}, {16, 200});
    rebuild(s.w);
}

// add_longer_wall's spots have no peek spot. needs_peek is turned off once a restart can no longer move the search
// back to its first tile, and the npc finds the cover a search without needs_peek finds from the start.
void test_cover_script_late_options()
{
    const point threat_pos{ch, {6, 8}, {}};
    auto o = Cover::Script::options{.last_resort = fallback::none};
    cover_scene s{threat_pos};
    add_longer_wall(s);
    Cover::Script::set_options(*s.npc, o);
    for (auto frames = 0u; s.status().search.tiles_left == 0 ||
                           s.status().search.tiles_left > s.status().search.num_tiles + 1; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
        fm_assert(s.status().st == state::search);
    }
    o.needs_peek = false;
    Cover::Script::set_options(*s.npc, o);
    s.finish_search();
    cover_scene fresh{threat_pos};
    add_longer_wall(fresh);
    Cover::Script::set_options(*fresh.npc, o);
    fresh.step();
    fresh.finish_search();
    const auto t = s.status(), t_fresh = fresh.status();
    fm_assert(t.st == state::to_cover && t_fresh.st == state::to_cover);
    const auto &c = *t.cover, &c_fresh = *t_fresh.cover;
    fm_assert_equal(Vector3i(c_fresh.pos), Vector3i(c.pos));
}

// Steps until the npc's search ends, and returns whether the npc moved before. With may_retreat, the npc must
// retreat while the search runs, and without it never.
bool moves_during_search(cover_scene& s, bool may_retreat)
{
    const auto t0 = s.status();
    const auto start = s.npc->position();
    auto moved = false, retreated = false;
    for (auto frames = 0u; s.status().counters.num_searches == t0.counters.num_searches; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.step();
        const auto t = s.status();
        const auto retreating = t.st == state::find_retreat || t.st == state::retreat;
        fm_assert(may_retreat || !retreating);
        retreated |= retreating && t.search.tile < t.search.num_tiles;
        moved |= s.npc->position() != start;
    }
    fm_assert(retreated == may_retreat);
    return moved;
}

// No spot behind add_longer_wall's wall has a peek spot. With no_peek, the npc hides behind it when the search
// ends, and with none it seeks again. The threat doesn't see the npc where it starts, so it doesn't retreat.
void test_cover_script_last_resort_no_peek(fallback last_resort)
{
    cover_scene s{point{ch, {6, 8}, {}}};
    add_longer_wall(s);
    Cover::Script::set_options(*s.npc, {.last_resort = last_resort});
    fm_assert(!moves_during_search(s, false));
    fm_assert(s.status().st == (last_resort == fallback::none ? state::seek : state::to_cover));
    if (last_resort == fallback::none)
        return;
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(Vector3i(pos).x() + (int)body.x()/2 == 312);
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
}

// As test_cover_script_last_resort_no_peek, the npc starting where the threat sees it. It retreats once the search
// keeps a spot with no peek spot, and moves before the search ends. It hides at that spot afterwards.
void test_cover_script_last_resort_seen()
{
    cover_scene s{point{ch, {6, 8}, {}}};
    add_longer_wall(s);
    move_npc(s, point{ch, {8, 8}, {}});
    fm_assert(s.seen_from(s.threat->position(), s.npc->position()));
    fm_assert(moves_during_search(s, true));
    fm_assert(s.status().st == state::to_cover);
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(Vector3i(pos).x() + (int)body.x()/2 == 312);
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
}

// The threat stands 56 px east of cover_scene's wall, 40 px long here, and can walk around either end. With
// in_reach, the npc hides behind the wall when the search ends, and with no_peek it seeks again.
void test_cover_script_last_resort_in_reach(fallback last_resort, u32 threat_reach)
{
    cover_scene s{point{ch, {8, 8}, {}}};
    resize_wall(s, 40);
    rebuild(s.w);
    Cover::Script::set_options(*s.npc, {.threat_reach = threat_reach, .last_resort = last_resort});
    fm_assert(!moves_during_search(s, false));
    fm_assert(s.status().st == (last_resort == fallback::in_reach ? state::to_cover : state::seek));
    if (last_resort != fallback::in_reach)
        return;
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(point::distance(pos, point{ch, {7, 8}, {}}) < tile_size_xy);
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
}

// As test_cover_script_last_resort_no_peek with no_peek, the threat walking 1 px per update north and back over
// 4 px. The search still ends, and the npc hides behind the wall.
void test_cover_script_last_resort_walking_threat()
{
    cover_scene s{point{ch, {6, 8}, {}}};
    add_longer_wall(s);
    Cover::Script::set_options(*s.npc, {.last_resort = fallback::no_peek});
    const auto num_searches = s.status().counters.num_searches;
    for (auto frames = 0u; s.status().counters.num_searches == num_searches; frames++)
    {
        fm_assert(frames < 60*s.fps);
        s.move_threat(s.threat->position() + Vector2i{0, frames % 8 < 4 ? -1 : 1});
        s.step();
    }
    fm_assert(s.status().st == state::to_cover);
    s.step_until(state::hidden);
    const auto pos = s.npc->position();
    fm_assert(Vector3i(pos).x() + (int)body.x()/2 == 312);
    fm_assert(is_safe_from_shots_at(s.w, s.threat->position(), s.threat->id, pos, body, s.npc->id));
}

// One update with the threat walking 1 px north or back, 4 px each way.
void step_threat_back_and_forth(cover_scene& s, u32& frames)
{
    fm_assert(frames < 60*s.fps);
    s.move_threat(s.threat->position() + Vector2i{0, frames++ % 8 < 4 ? -1 : 1});
    s.step();
}

// As test_cover_script_last_resort_in_reach, the npc held hidden and the threat moved by
// step_threat_back_and_forth, until the npc's retreat after a search while hidden ends. Returns its cover spot.
point retreat_after_search_while_hidden(cover_scene& s, u32& frames)
{
    using hold_phase = Cover::Script::options::hold_phase;
    resize_wall(s, 40);
    rebuild(s.w);
    Cover::Script::set_options(*s.npc, {.hold = hold_phase::hidden});
    s.step_until(state::hidden);
    const auto cover_pos = s.npc->position();
    const auto num_searches = s.status().counters.num_searches;
    while (s.status().counters.num_searches == num_searches)
    {
        fm_assert(s.status().st == state::hidden);
        step_threat_back_and_forth(s, frames);
    }
    for (auto st = s.status().st; st != state::seek; st = s.status().st)
    {
        fm_assert(st == state::find_retreat || st == state::retreat);
        step_threat_back_and_forth(s, frames);
    }
    return cover_pos;
}

// Once a search while hidden finds no cover, the npc retreats and doesn't come back.
void test_cover_script_retreats_after_search_while_hidden()
{
    cover_scene s{point{ch, {8, 8}, {}}};
    auto frames = 0u;
    const auto cover_pos = retreat_after_search_while_hidden(s, frames);
    const auto pos = s.npc->position(), threat_pos = s.threat->position();
    // The retreat ends over min_retreat_gain px farther from the threat than the npc's cover.
    fm_assert(point::distance(pos, threat_pos) > point::distance(cover_pos, threat_pos) + 3*(u32)tile_size_xy);
    fm_assert(is_safe_from_shots_at(s.w, threat_pos, s.threat->id, pos, body, s.npc->id));
    for (const auto n = s.status().counters.num_searches + 2; s.status().counters.num_searches < n;
         step_threat_back_and_forth(s, frames))
    {
        const auto st = s.status().st;
        fm_assert(st == state::seek || st == state::search);
    }
}

// After the retreat of test_cover_script_retreats_after_search_while_hidden, a threat that sees the npc waiting
// in st makes it flee in the same update.
void test_cover_script_flees_seen_after_retreat(state st)
{
    cover_scene s{point{ch, {8, 8}, {}}};
    auto frames = 0u;
    retreat_after_search_while_hidden(s, frames);
    while (s.status().st != st)
        step_threat_back_and_forth(s, frames);
    const auto pos = s.npc->position();
    const auto to = pos + Vector2i{0, -3*tile_size_xy};
    fm_assert(is_body_exposed_at(s, to, pos));
    s.move_threat(to);
    s.step();
    const auto st1 = s.status().st;
    fm_assert(st1 == state::find_retreat || st1 == state::retreat);
}

// Walls 2 px around the peek spot leave no path back to a cover that a threat move during the peek moved. The npc
// then starts a straight walk to cover instead of standing in seek where the threat sees it.
void test_cover_script_leave_peek_enclosed()
{
    cover_scene s;
    s.step_until(state::exposed);
    const auto t0 = s.status();
    const auto& c0 = *t0.cover;
    const auto peek = s.npc->position();
    fm_assert(c0.pos != c0.canonical);
    Optional<point> to;
    const auto sign = Vector3i(c0.pos).y() < Vector3i(c0.canonical).y() ? -1 : 1;
    for (auto dy = 4; dy <= 320 && !to; dy += 4)
        for (const auto dx : {0, -64, 64, -128, 128})
        {
            const auto p = s.threat->position() + Vector2i{dx, sign*dy};
            if (is_body_exposed_at(s, p, c0.pos) && !is_body_exposed_at(s, p, c0.canonical) && s.seen_from(p, peek))
            {
                to = p;
                break;
            }
        }
    fm_assert(to);
    const Vector2i walls[][2] = {
        {{44, 8}, {0, -18}}, {{44, 8}, {0, 18}}, {{8, 44}, {-18, 0}}, {{8, 44}, {18, 0}},
    };
    for (const auto& [size, off] : walls)
    {
        const auto p = peek + off;
        add_blocker(s.w, p.local(), Vector2ub(size), p.offset(), pass_mode::shoot_through);
    }
    s.move_threat(*to);
    for (auto frames = 0u; s.status().st == state::exposed; frames++)
    {
        fm_assert(frames < 10*s.fps);
        s.step();
    }
    auto n = 0u;
    while (s.status().st == state::seek && s.npc->position() == peek && s.seen_from(*to, peek))
    {
        fm_assert(n < 10*s.fps);
        s.step();
        n++;
    }
    fm_assert(n <= 1);
}

constexpr u32 threat_reaches[] = { 2*(u32)tile_size_xy, 3*(u32)tile_size_xy/2, (u32)tile_size_xy };

} // namespace

// Under ASan, clang gave one test calling all these helpers a frame over the 1 MiB main thread stack.
void Test::test_cover_point()
{
    test_hides_behind_wall({4, 8}, {12, 8}, {7, 8}, {16, 96}, {1, 0});
    test_hides_behind_wall({8, 12}, {8, 4}, {8, 9}, {96, 16}, {0, -1});
    // Cell-centred candidates sit 4 px off the pillar's centre line, so the 24 px body fits the
    // 26 px pillar's span only after a sideways shift.
    test_hides_behind_wall({6, 8}, {14, 8}, {7, 8}, {16, 26}, {1, 0}, 48);
    // An odd body's extra pixel is on +x/+y, so its -x and -y sides are the short ones.
    test_hides_behind_wall({10, 8}, {2, 8}, {7, 8}, {16, 96}, {-1, 0}, 3*tile_size_xy, {23, 25});
    test_hides_behind_wall({8, 12}, {8, 4}, {8, 9}, {96, 16}, {0, -1}, 3*tile_size_xy, {23, 25});
    test_open_ground_has_no_cover();
    test_nearest_tiles_large_radius();
    test_find_large_radius();
    test_narrow_pillar_rejected();
    test_gap_between_pillars_rejected();
    test_side_wall_corner_seen();
    // Row 516 runs into the wall, and row 508 needs a 6 px shift.
    test_shift_to_only_spot(3);
    // Rays to row 508 hit only the pillar's upper rect.
    test_shift_to_only_spot(3, true);
    // Row 508 needs 1 px, and 4 px runs into the wall.
    test_shift_to_only_spot(-1);
    // At (436, 492), rays to 15 body pixels pass between the far pillar's bottom and the near pillar's top.
    test_pillar_pair(8, 20, -12, 8, -24, false);
    // At (436, 519) every ray to a body pixel hits a pillar. One aimed past the body clears the far
    // pillar's top corner by 5e-5 in slope and grazes the top row. (436, 520) is hidden.
    test_pillar_pair(8, 8, 0, 24, 8, true);
    test_octants_beside_bearing();
    test_nearest_octant_of_zero();
    test_touching_blockers();
    test_wall_out_of_radius();
    test_spot_taken();
    test_lists_cover_spots();
    test_max_fills();
    test_body_checker();
    test_area_search_on_filled_grids();
    test_lists_past_rejected();
    test_lists_by_area(0);
    test_lists_by_area(3);
    test_octants_wall_middle();
    test_octants_threat_in_neighbor_octant_sees();
    test_octants_blockers_near_threat_in_neighbor_octants();
    for (const auto octants : { u8{0}, u8{3} })
    {
        test_moves_to_cover_end(octants, false);
        test_moves_to_cover_end(octants, true);
        test_cover_end_limit_between_steps(octants);
    }
    test_lists_by_area(3, 2*tile_size_xy);
    test_lists_by_area_long_wall();
    for (const auto size : { Vector2ui{23, 23}, Vector2ui{25, 25}, Vector2ui{23, 25}, Vector2ui{25, 23} })
    {
        test_narrow_pillar_rejected(size);
        test_gap_between_pillars_rejected(size);
        test_side_wall_corner_seen(size);
        test_shift_to_only_spot(3, false, size);
        test_shift_to_only_spot(-1, false, size);
    }
}

void Test::test_cover_point2()
{
    const auto hidden = test_cover_script().hidden;
    test_cover_script_at_wall_end(hidden);
    // cover_scene's gun is at the body's center, and test_cover_script's is not, so they peek from
    // different spots.
    const auto c0 = peek_with_gun(0);
    fm_assert(c0.hidden == hidden);
    for (const auto threat_reach : threat_reaches)
        test_cover_script_hidden_checks(threat_reach);
    for (const auto hold : { hold_phase::hidden, hold_phase::exposed })
    {
        test_cover_script_cover_opens(hold, false);
        test_cover_script_cover_opens(hold, true);
    }
    test_cover_script_walk_cover_removed(state::to_cover);
    test_cover_script_walk_cover_removed(state::to_peek);
    for (const auto threat_moves : { false, true })
        test_cover_script_critter_blocks_path(threat_moves);
    for (const auto threat_reach : threat_reaches)
        for (const auto critter_moves : { false, true })
        {
            test_cover_script_reach_position_sees_cover_spot(state::hidden, critter_moves, threat_reach);
            test_cover_script_reach_position_sees_cover_spot(state::exposed, critter_moves, threat_reach);
        }
    test_cover_script_flanked(hidden, c0.peek);
    test_cover_script_holds_hidden(hidden, c0.peek);
    test_cover_script_holds_exposed(hidden, c0.peek);
    test_cover_script_hold_follows_orders(hidden, c0.peek);
    test_cover_script_missed_updates(hidden, c0.peek);
    test_cover_script_flanked_retreat(c0.peek);
    test_cover_script_flanked_retreat(c0.peek, 37, 101);
    test_cover_script_flanked_searches_from_retreat_end(c0.peek);
    test_cover_script_seek_no_path();
    test_cover_script_no_path_ties();
    test_cover_script_no_path_threat_moves(point{ch, {2, 8}, {0, -1}}, true);
    test_cover_script_no_path_threat_moves(point{ch, {2, 8}, {0, -14}}, false);
    test_cover_script_skipped_spot_threat_moves();
    test_cover_script_no_path_opened();
    test_cover_script_no_path_far_change();
    test_cover_script_no_path_door_opens();
    test_cover_script_no_path_critter_leaves();
}

void Test::test_cover_point3()
{
    const auto c0 = peek_with_gun(0);
    const auto hidden = c0.hidden;
    test_movement_range_cache();
    test_movement_range_border_point_cache();
    test_movement_range_border_around_block();
    test_reachable_lattice_points();
    test_reachable_lattice_points_around_block();
    test_reachable_lattice_points_closed_door();
    test_movement_range_critter_in_gap();
    for (const auto critter_moves : { false, true })
        test_cover_script_walk_checks(hidden, critter_moves);
    test_cover_script_peek_walk_checks(hidden, c0.peek);
    test_cover_script_peek_again_flanked(hidden, c0.peek);
    test_cover_script_search_every_move(true, 0);
    for (const auto threat_reach : threat_reaches)
        test_cover_script_search_every_move(false, threat_reach);
    test_cover_script_retreat(hidden);
    test_cover_script_retreat_cover_removed(hidden, false);
    test_cover_script_retreat_cover_removed(hidden, true);
    test_cover_script_retreat_closed_in(hidden);
    test_cover_script_retreat_restart(hidden);
    test_failed_dijkstra_search_node_counts();
    test_cover_script_retreat_circling_threat(hidden);
    test_cover_script_retreat_threat_back_and_forth(hidden);
    test_cover_script_retreat_is_passable_once_per_spot(hidden);
    test_retreat_spot_offset_cache();
    test_retreat_finder_rechecks_spot_blocked_by_critter(hidden);
    test_retreat_finder_rechecks_only_spots_critters_cut_off(hidden);
    test_cover_script_search_circling_threat(hidden, false);
    test_cover_script_search_circling_threat(hidden, true);
    test_cover_script_retreats_from_search_with_circling_threat();
    test_cover_script_retreat_finds_cover(hidden, false);
    test_cover_script_retreat_finds_cover(hidden, true);
    test_cover_script_retreat_blocked(hidden);
    test_cover_script_retreat_blocked_by_critter(hidden, 8, false);
    test_cover_script_retreat_blocked_by_critter(hidden, 8, true);
    // The npc can't walk 32 px in the wait.
    test_cover_script_retreat_blocked_by_critter(hidden, 32, false);
    test_cover_script_retreat_blocked_by_critter(hidden, 32, true);
    test_cover_script_retreat_blocked_search_ended(hidden);
    test_cover_script_retreat_end_seen(hidden, false);
    test_cover_script_retreat_end_seen(hidden, true);
    test_cover_script_search_resumes_octant_after_retreat_restart(hidden);
}

void Test::test_cover_point4()
{
    const auto [hidden, peek] = test_cover_script();
    const auto c0 = peek_with_gun(0);
    test_cover_script_far_cover(false);
    test_cover_script_far_cover(true);
    test_cover_script_cover_over_two_chunks_away();
    test_cover_script_search_threat_back_and_forth();
    test_cover_script_div_change();
    test_cover_scripts_count_own_octant_fills();
    test_cover_script_late_options();
    test_cover_script_orders(hidden);
    test_cover_script_threat_off_floor();
    test_cover_script_keeps_peeking(hidden, c0.peek);
    test_cover_script_follow_path_calls(c0.peek);
    test_cover_script_path_to_found_cover_blocked(c0.peek, false);
    test_cover_script_path_to_found_cover_blocked(c0.peek, true);
    test_cover_script_leave_peek_enclosed();
    test_cover_script_walking_threat(hidden);
    test_cover_script_follows_while_hidden();
    test_cover_script_threat_walks_along_wall(false);
    test_cover_script_threat_walks_along_wall(true);
    test_cover_script_gun_offset();
    test_cover_script_peek_beside_critter();
    test_cover_script_peeks_diagonally();
    test_cover_script_peeks_from_corner();
    test_cover_script_faces_threat();
    test_cover_script(hidden);
    const auto raised = test_cover_script({}, 37, 101);
    fm_assert(point::is_equal_ignoring_z_offset(raised.hidden, hidden) && raised.hidden.z_offset() == 37);
    fm_assert(point::is_equal_ignoring_z_offset(raised.peek, peek) && raised.peek.z_offset() == 37);
    // 1 px past the hidden body on the side it peeked from, so only the other side is left
    const auto side = Vector2i{0, Vector3i(peek).y() > Vector3i(hidden).y() ? 1 : -1};
    const auto c = test_cover_script(hidden + side*((int)body.y() + 1));
    fm_assert(c.hidden == hidden);
    fm_assert((Vector3i(c.peek).y() - Vector3i(c.hidden).y())*side.y() < 0);
}

void Test::test_cover_point5()
{
    test_seen_on_path();
    test_search_drops_exposed_cover_seen_by_threat_in_neighbor_octant();
    test_unreachable_spots_outside_disc_removed();
    test_search_resumes_octant_away_from_origin();
    for (const auto threat_reach : threat_reaches)
    {
        test_search_takes_exposed_cover_over_seen_in_reach_spot(threat_reach);
        test_search_drops_seen_in_reach_spot_under_npc(threat_reach);
        test_search_takes_exposed_cover(threat_reach);
        test_search_drops_exposed_cover_now_seen(threat_reach);
        test_search_takes_exposed_cover_over_seen_peekless_spot(threat_reach);
        test_fallback_after_exposed_cover_ends_search(threat_reach);
        test_search_takes_reachable_fallback_spot(threat_reach);
        test_search_retries_unreachable_spot(threat_reach);
    }
    test_search_takes_reachable_peekless_spot();
    test_search_takes_peekless_spot_after_5_unreachable();
    test_search_takes_reachable_in_reach_spot();
    test_search_caps_body_checks_per_update(false);
    test_search_caps_body_checks_per_update(true);
}

void Test::test_cover_point6()
{
    test_cover_script_rehides(0);
    for (const auto threat_reach : threat_reaches)
        test_cover_script_rehides(threat_reach);
    test_cover_script_walks_to_moved_cover_spot();
    test_cover_script_needs_peek(false);
    test_cover_script_needs_peek(true);
    test_cover_script_search_cover_removed();
    for (const auto threat_reach : threat_reaches)
    {
        test_cover_script_threat_reach_skips(threat_reach);
        test_cover_script_threat_reach_wall(threat_reach);
    }
    for (const auto threat_reach : threat_reaches)
        test_cover_script_cover_end_reach(threat_reach);
    test_cover_script_cover_end_reach(0);
    test_cover_script_cover_end_after_pass_change();
    test_cover_script_last_resort_no_peek(fallback::none);
    test_cover_script_last_resort_no_peek(fallback::no_peek);
    test_cover_script_last_resort_seen();
    for (const auto threat_reach : threat_reaches)
    {
        test_cover_script_last_resort_in_reach(fallback::no_peek, threat_reach);
        test_cover_script_last_resort_in_reach(fallback::in_reach, threat_reach);
    }
    test_cover_script_last_resort_walking_threat();
    test_cover_script_retreats_after_search_while_hidden();
    test_cover_script_flees_seen_after_retreat(state::seek);
    test_cover_script_flees_seen_after_retreat(state::search);
}

} // namespace floormat
