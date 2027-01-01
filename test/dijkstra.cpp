#include "app.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/nanosecond.inl"
#include "compat/pairwise.hpp"
#include "compat/valgrind.hpp"
#include "src/anim-atlas.hpp"
#include "src/critter.hpp"
#include "src/critter-script.hpp"
#include "src/search-astar.hpp"
#include "src/search-result.hpp"
#include "src/search-cache.hpp"
#include "src/search-octile.hpp"
#include "src/search.hpp"
#include "src/sweep-aabb.hpp"
#include "src/raycast-line.hpp"
#include "compat/function-view.hpp"
#include "compat/variant.hpp"
#include "src/grid-pass.hpp"
#include "src/grid-registry.hpp"
#include "src/hole.hpp"
#include "src/point.inl"
#include "src/intra-coord.inl"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/scenery-proto.hpp"
#include "src/scenery.hpp"
#include "src/tile-constants.hpp"
#include "src/wall-atlas.hpp"
#include "loader/loader.hpp"
#include "loader/scenery-cell.hpp"
#include "loader/wall-cell.hpp"
#include <mg/Functions.h>
#include <mg/Range.h>

namespace floormat {

namespace {

constexpr auto flush_ch = chunk_coords_{0, 0, 0};
constexpr auto flush_tile = local_coords{8, 8};

// Floor every chunk a search from `from` can test: its nodes lie within max_dist of `from`,
// and the cells tested around them one step of `cell` px further.
void add_floors(world& w, point from, u32 max_dist, u32 cell)
{
    const auto floor = tile_image_proto{ loader.ground_atlas("tiles"), 0 };
    const auto reach = Vector2i{(int)(max_dist + cell)};
    const auto lo = (from - reach).chunk(), hi = (from + reach).chunk();
    for (auto j = lo.y; j <= hi.y; j++)
        for (auto i = lo.x; i <= hi.x; i++)
        {
            auto& c = w[{i, j, from.chunk3().z}];
            for (auto y = 0u; y < TILE_MAX_DIM; y++)
                for (auto x = 0u; x < TILE_MAX_DIM; x++)
                    c.set_ground({x, y}, floor);
            c.mark_passability_modified();
            c.ensure_passability();
        }
}

bool box_free(world& w, point pt, Vector2ui size)
{
    const auto min = Vector2(intra_coord{pt}.center_shifted() - Vector2i(size/2u));
    return Search::is_passable(w, pt.chunk3(), Range2D::fromSize(min, Vector2(size)), Search::without_critters);
}

// True when the 1, 2 or 4 node bits A* reads for pt are set, so A* skips pt's seed search.
bool passable_between_nodes(astar& A, world& w, Grid::Pass::Pool& pool, point pt, const Search::pred& p)
{
    const auto d = (int)pool.params().div_size(), o = (int)pool.params().node_offset();
    const auto ip = Vector2i(intra_coord{pt});
    const auto off = Vector2i{(ip.x() - o) & (d - 1), (ip.y() - o) & (d - 1)};
    const auto node = point::normalize_coords(pt, -off);
    const int nx = off.x() != 0, ny = off.y() != 0;
    for (int j = 0; j <= ny; j++)
        for (int i = 0; i <= nx; i++)
            if (!A.cache()->is_passable_for_bbox(w, pool, point::normalize_coords(node, Vector2i{i, j} * d), p))
                return false;
    return true;
}

void add_block(world& w, local_coords tile, Vector2ub bbox_size, Vector2b bbox_offset = {})
{
    scenery_proto p;
    p.atlas       = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype     = generic_scenery_proto{};
    p.bbox_size   = bbox_size;
    p.bbox_offset = bbox_offset;
    p.pass        = pass_mode::blocked;
    w.make_scenery(w.make_id(), {flush_ch, tile}, move(p));
}

// The goal's bbox touches a collider. Whether the touching coordinate falls on a pass-grid cell
// boundary must not decide whether it's found.
template<typename F>
void check_flush_goal(const char* name, u32 bbox, F&& setup, Vector2b goal_offset, Vector2i toward, bool reachable = true)
{
    constexpr u32 max_dist = 1024;
    const auto from = point{global_coords{flush_ch, {8, 12}}, {}};
    auto w = world();
    add_floors(w, from, max_dist, bbox);
    setup(w);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    const auto goal = point{global_coords{flush_ch, flush_tile}, goal_offset};
    fm_assert(box_free(w, goal, Vector2ui(bbox)));
    fm_assert(!box_free(w, point::normalize_coords(goal, toward), Vector2ui(bbox)));

    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto& pool16 = A.pool_registry().pass_pool(Grid::Pass::Params{astar::default_div_size, bbox, pass_mode::pass});
    auto pool8 = Grid::Pass::Pool{Grid::Pass::Params{8, bbox, pass_mode::pass}};

    for (auto* pool : { &pool16, &pool8 })
    {
        const auto div = pool->params().div_size();
        auto r1 = A.Dijkstra<0, true>(w, *pool, from, goal, max_dist, Vector2ui(bbox), pred);
        auto r2 = A.Dijkstra<0, false>(w, *pool, from, goal, max_dist, Vector2ui(bbox), pred);
        if (r1.is_found() != reachable || r2.is_found() != reachable)
            fm_abort("flush goal '%s' bbox %u at div %u: found %d, without closest %d",
                     name, bbox, div, (int)r1.is_found(), (int)r2.is_found());
        if (reachable)
        {
            fm_assert(r1.path().back() == goal);
            fm_assert(r2.cost() == r1.cost());
        }
        else
        {
            fm_assert(!r1.path().isEmpty());
            fm_assert(r2.path().isEmpty());
        }
    }
}

void test_flush_goals(u32 bbox)
{
    const auto wall = wall_image_proto{loader.invalid_wall_atlas().atlas, 0};
    const auto depth = (int)wall.atlas->info().depth;
    const auto lo = (int)bbox/2, hi = (int)bbox - lo;
    const auto far = (i8)(half_tile<int> - depth - hi);

    check_flush_goal("wall north", bbox, [&](world& w) { w[flush_ch].set_wall_north(flush_tile, wall); },
                     {0, (i8)(lo - half_tile<int>)}, {0, -1});
    check_flush_goal("wall west", bbox, [&](world& w) { w[flush_ch].set_wall_west(flush_tile, wall); },
                     {(i8)(lo - half_tile<int>), 0}, {-1, 0});
    check_flush_goal("wall south", bbox, [&](world& w) { w[flush_ch].set_wall_north({8, 9}, wall); },
                     {0, far}, {0, 1});
    check_flush_goal("wall east", bbox, [&](world& w) { w[flush_ch].set_wall_west({9, 8}, wall); },
                     {far, 0}, {1, 0});

    // Both put the block's south edge at an odd coordinate.
    for (const auto& [size, offset] : { std::pair{Vector2ub{tile_size_xy, 60}, Vector2b{0, 1}},
                                        std::pair{Vector2ub{tile_size_xy, 61}, Vector2b{0, 0}} })
    {
        const auto south = offset.y() + (size.y() - size.y()/2) - tile_size_xy;
        check_flush_goal("odd scenery north", bbox, [&](world& w) { add_block(w, {8, 7}, size, offset); },
                         {0, (i8)(south + lo)}, {0, -1});
    }

    // A gap as wide as the bbox with no node column in it. The free nodes past its ends are too far
    // from the middle to move straight to it. Two tiles long, the goal's seed search reaches them. Four
    // tiles long, it can't.
    const auto gap_side = Vector2ub{(u8)(2*tile_size_xy - bbox), 2*tile_size_xy};
    constexpr auto east = Vector2b{3, 0};
    check_flush_goal("box-wide gap", bbox, [&](world& w) {
        add_block(w, {7, 8}, gap_side, east);
        add_block(w, {9, 8}, gap_side, east);
    }, east, {1, 0});
    check_flush_goal("long box-wide gap", bbox, [&](world& w) {
        add_block(w, {7, 7}, gap_side, east);
        add_block(w, {7, 9}, gap_side, east);
        add_block(w, {9, 7}, gap_side, east);
        add_block(w, {9, 9}, gap_side, east);
    }, east, {1, 0}, false);
}

// The start touches a collider on its high x side, so the next node east of it is closed.
void check_closed_start_cell(u32 bbox, i8 start_x)
{
    constexpr u32 max_dist = 1024;
    constexpr auto start_tile = local_coords{5, 5}, block_tile = local_coords{6, 5};
    constexpr auto block_size = Vector2ub{20, tile_size_xy};
    const auto from = point{global_coords{flush_ch, start_tile}, {start_x, 0}};
    const auto goal = point{global_coords{flush_ch, {1, 5}}, {}};
    const auto block_x = (int)block_tile.x * tile_size_xy;
    const auto block_lo = (int)start_tile.x * tile_size_xy + start_x + (int)bbox/2;
    const auto block_offset = Vector2b{(i8)(block_lo - block_x + block_size.x()/2), 0};

    auto w = world();
    add_floors(w, from, max_dist, bbox);
    add_block(w, block_tile, block_size, block_offset);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{bbox, bbox, pass_mode::pass}};
    fm_assert(pool.params().div_size() == bbox);
    fm_assert(box_free(w, from, Vector2ui(bbox)));
    fm_assert(!box_free(w, point::normalize_coords(from, {1, 0}), Vector2ui(bbox)));
    fm_assert(!passable_between_nodes(A, w, pool, from, pred));

    auto r1 = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, Vector2ui(bbox), pred);
    auto r2 = A.Dijkstra<0, true>(w, pool, from, goal, max_dist, Vector2ui(bbox), pred);
    if (!r1.is_found() || !r2.is_found())
        fm_abort("closed start cell at div %u: found %d, with closest %d", bbox, (int)r1.is_found(), (int)r2.is_found());
    fm_assert(r1.path().back() == goal);
    fm_assert(r2.cost() == r1.cost());
}

// A corridor two tiles long, exactly as wide as an odd body's box around a node column. That column is
// the only way to the goal, and bbox + 1 closes it.
void test_odd_body_corridor(u32 bbox)
{
    constexpr u32 max_dist = 1024;
    constexpr auto t = (int)tile_size_xy;
    const auto goal_x = (i8)(bbox == 31 ? -1 : -16);
    const auto from = point{global_coords{flush_ch, {8, 12}}, {goal_x, 0}};
    const auto goal = point{global_coords{flush_ch, flush_tile}, {goal_x, 0}};
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    const auto registry_params = Grid::Pass::Params{astar::default_div_size, bbox, pass_mode::pass};
    const auto d = (int)registry_params.div_size();
    auto exact = Grid::Pass::Pool{Grid::Pass::Params{(u32)d, bbox, pass_mode::pass}};
    auto wider = Grid::Pass::Pool{Grid::Pass::Params{(u32)d, bbox + 1, pass_mode::pass}};
    fm_assert(exact.params().div_size() == (u32)d && wider.params().div_size() == (u32)d);

    const auto x = (int)flush_tile.x * t + goal_x;
    fm_assert((x + half_tile<int> - (int)exact.params().node_offset()) % d == 0);
    const auto lo = (int)bbox/2, hi = (int)bbox - lo;
    const auto left = x - lo, right = x + hi;

    auto w = world();
    add_floors(w, from, max_dist, (u32)d);
    add_block(w, {7, 8}, {tile_size_xy, 2*tile_size_xy}, {(i8)(left - (7*t + t/2)), 0});
    add_block(w, {9, 8}, {tile_size_xy, 2*tile_size_xy}, {(i8)(right - (9*t - t/2)), 0});
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    fm_assert(A.cache()->is_passable_for_bbox(w, exact, goal, pred));
    fm_assert(!A.cache()->is_passable_for_bbox(w, wider, goal, pred));

    auto r1 = A.Dijkstra<0, false>(w, exact, from, goal, max_dist, Vector2ui(bbox), pred);
    fm_assert(r1.is_found());
    auto r2 = A.Dijkstra<0, false>(w, from, goal, max_dist, Vector2ui(bbox), Search::never_continue);
    if (!r2.is_found())
        fm_abort("odd body corridor bbox %u: registry pool has bbox %u", bbox, registry_params.bbox_size);
    fm_assert(r2.cost() == r1.cost());
}

// From chunk 0's east edge to goals in chunk 1's east half, max_dist barely covering each. Nodes
// then reach the far side of Search::cache's rectangle, and A* tests cells one chunk past it.
void test_cache_margin()
{
    constexpr u32 cell = 16;
    const auto from = point{global_coords{flush_ch, {15, 8}}, {31, 0}};
    const auto goal = [](u8 tx, i8 ox) { return point{global_coords{{1, 0, 0}, {tx, 8}}, {ox, 0}}; };
    const auto max_dist = [&](point to) { return point::distance(from, to) + 7; };
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, cell, pass_mode::pass}};

    auto w = world();
    add_floors(w, from, max_dist(goal(TILE_MAX_DIM - 1, half_tile<int> - 1)), cell);

    for (u8 tx = 12; tx < TILE_MAX_DIM; tx++)
        for (int ox = -half_tile<int>; ox < half_tile<int>; ox++)
        {
            const auto to = goal(tx, (i8)ox);
            auto r = A.Dijkstra<0, false>(w, pool, from, to, max_dist(to), Vector2ui(cell), pred);
            if (!r.is_found())
                fm_abort("cache margin: goal tile %u offset %d not found", (unsigned)tx, ox);
        }
}

// max_dist drops to the largest whose Search::cache cells and max_node_count() nodes fit in max_size_bytes.
void check_search_limit(u32 div)
{
    using Search::cache;
    const auto L = cache::max_dist_limit(div);
    const auto side = (L + 1)/chunk_size_xy + 4;
    const auto from = point{global_coords{flush_ch, flush_tile}, {}};
    auto c = cache{};
    fm_assert(c.allocate(from, from, L + 1, div) == L);
    fm_assert(c.allocate(from, from, L, div) == L);
    const auto bytes = c.cells.size()*sizeof(cache::cell) + (usize)cache::max_node_count(L, div)*cache::node_size;
    if (bytes > cache::max_size_bytes)
        fm_abort("search limit at div %u: max_dist %u needs %zu bytes", div, L, bytes);

    for (const auto d : { Vector2i{(int)L/2, 0}, Vector2i{-(int)L/3, (int)L/5}, Vector2i{(int)L + 1, -(int)L - 1} })
    {
        const auto to = point::normalize_coords(from, d);
        fm_assert(c.allocate(from, to, L, div) == L);
        const auto lo = c.start, hi = c.start + Vector2i(c.size) - Vector2i{1};
        fm_assert((c.size <= Vector2ui{side}).all());
        for (const auto ch : { Vector2i(from.chunk()), Vector2i(to.chunk()) })
            fm_assert((lo <= ch - Vector2i{1}).all() && (ch + Vector2i{1} <= hi).all());
    }
    fm_assert(c.allocate(from, point::normalize_coords(from, {0, (int)L + 2}), L, div) == L);
    fm_assert(c.size == Vector2ui{3} && c.start == Vector2i(from.chunk()) - Vector2i{1});
}

void add_pocket(world& w, point pt, u32 size, int open)
{
    constexpr int t = 16;
    fm_assert(pt.chunk3() == flush_ch);
    const auto h = (int)size/2;
    const auto o = Vector2i(pt.offset());
    const auto back = Vector2ub{(u8)t, (u8)(size + 2*t)}, side = Vector2ub{(u8)(size + t), (u8)t};
    add_block(w, pt.local(), back, Vector2b(o + Vector2i{-open*(h + t/2), 0}));
    add_block(w, pt.local(), side, Vector2b(o + Vector2i{-open*t/2, -(h + t/2)}));
    add_block(w, pt.local(), side, Vector2b(o + Vector2i{-open*t/2, h + t/2}));
}

void check_one_move(world& w, point pt, u32 size, Vector2i open)
{
    fm_assert(box_free(w, pt, Vector2ui(size)));
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (dx || dy)
                fm_assert(box_free(w, point::normalize_coords(pt, {dx, dy}), Vector2ui(size)) == (Vector2i{dx, dy} == open));
}

bptr<critter> add_npc(world& w, point at, u32 size)
{
    critter_proto p;
    p.name = "npc"_s;
    p.speed = 1;
    p.bbox_size = Vector2ub((u8)size);
    p.offset = at.offset();
    return w.make_object<critter>(w.make_id(), at.coord(), move(p));
}

bptr<critter> add_walker(world& w, point from, u32 size)
{
    auto C = add_npc(w, from, size);
    w.init_scripts();
    return C;
}

// The walk collides like any other move, so a path through a collider stops it short.
void walk_to(world& w, const bptr<critter>& C, path_search_result path, point goal, const char* name, u32 cell)
{
    C->script.do_reassign(critter_script::make_walk_script(move(path)), C);
    const auto frame = Second / C->atlas->info().fps;
    for (auto frames = 0u; C->last_walk == critter::walk_result::none; frames++)
    {
        fm_assert(frames < 4000);
        auto i = C->index();
        C->update(C, i, frame);
    }
    if (C->last_walk != critter::walk_result::arrived || C->position() != goal)
    {
        const auto at = Vector3i(C->position()), to = Vector3i(goal);
        fm_abort("%s at div %u: walk ended %d at (%d, %d), goal (%d, %d)",
                 name, cell, (int)C->last_walk, at.x(), at.y(), to.x(), to.y());
    }
    w.finish_scripts();
}

// The start stands in a pocket 3 px off the lattice on both axes, so its cell and every ring
// seed are closed and only its seed search gets out. With boxed_goal, the goal does too.
void check_pocket(u32 cell, bool boxed_goal)
{
    constexpr u32 max_dist = 1024, size = 32;
    const auto from = point{global_coords{flush_ch, {5, 8}}, {3, 3}};
    const auto goal = point{global_coords{flush_ch, {11, 8}}, {-5, 7}};
    const char* const name = boxed_goal ? "pocket, boxed goal" : "pocket";
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};
    fm_assert(pool.params().div_size() == cell);

    auto w = world();
    add_floors(w, from, max_dist, cell);
    add_pocket(w, from, size, -1);
    if (boxed_goal)
        add_pocket(w, goal, size, 1);
    // The seed search's flood passes the walker's own collider.
    const auto C = add_walker(w, from, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    check_one_move(w, from, size, {-1, 0});
    fm_assert(!passable_between_nodes(A, w, pool, from, pred));
    if (boxed_goal)
    {
        check_one_move(w, goal, size, {1, 0});
        fm_assert(!passable_between_nodes(A, w, pool, goal, pred));
    }

    auto r1 = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    auto r2 = A.Dijkstra<0, true>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    if (!r1.is_found() || !r2.is_found())
        fm_abort("%s at div %u: found %d, with closest %d", name, cell, (int)r1.is_found(), (int)r2.is_found());
    fm_assert(r1.path().front() == from && r1.path().back() == goal);
    fm_assert(r2.cost() == r1.cost());
    // Leaving a pocket goes a box width away from the other end and back. No step costs less
    // than its x travel.
    const auto x_travel = (u32)(Vector3i(goal).x() - Vector3i(from).x()) + 2*size*(1 + (u32)boxed_goal);
    if (r1.cost() < x_travel)
        fm_abort("%s at div %u: cost %u, the way around is at least %u", name, cell, r1.cost(), x_travel);
    walk_to(w, C, move(r1), goal, name, cell);
}

// No search queues a seed. From the pocket with max_dist 32, and toward it with max_dist 1, every
// seed costs max_dist or more. With max_dist 4 box widths some cost less, but a seed's cost plus its
// octile distance to `open` is at least the octile distance from `pocket` to `open`, over max_dist.
void check_seeds_past_max_dist(u32 cell)
{
    constexpr u32 size = 32;
    const auto pocket = point{global_coords{flush_ch, {5, 8}}, {3, 3}};
    const auto open = point{global_coords{flush_ch, {11, 8}}, {-5, 7}};
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};

    auto w = world();
    add_floors(w, pocket, 1024, cell);
    add_pocket(w, pocket, size, -1);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
    fm_assert(!passable_between_nodes(A, w, pool, pocket, pred));

    struct search { point from, to; u32 max_dist; };
    for (auto [from, to, max_dist] : { search{pocket, open, size}, search{open, pocket, 1}, search{pocket, open, 4*size} })
    {
        auto r1 = A.Dijkstra<0, false>(w, pool, from, to, max_dist, Vector2ui(size), pred);
        auto r2 = A.Dijkstra<0, true>(w, pool, from, to, max_dist, Vector2ui(size), pred);
        if (r1.is_found() || r2.is_found() || !r1.path().isEmpty() || !r2.path().isEmpty())
            fm_abort("seeds past max_dist %u at div %u: found %d, with closest %d, path lengths %zu %zu",
                     max_dist, cell, (int)r1.is_found(), (int)r2.is_found(), r1.path().size(), r2.path().size());
    }
}

// The goal stands in a box-wide corridor off the node rows, 1 px short of the room it opens into, so
// the nodes around it are closed and room nodes lie near it. The room's only other way in is the
// corridor's far end, facing away from the start. A* exhausts without reaching the goal, then the
// goal's seed search runs down the corridor to its nodes.
void check_corridor_goal(u32 cell)
{
    constexpr u32 max_dist = 1024, size = 32;
    constexpr auto room_tile = local_coords{10, 8};
    constexpr int corridor_west = 576;
    const auto from = point{global_coords{flush_ch, {13, 8}}, {}};
    const auto goal = point{global_coords{flush_ch, room_tile}, {15, 5}};
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};

    auto w = world();
    add_floors(w, from, max_dist, cell);
    add_block(w, room_tile, {64, 64}, {-32, -43});
    add_block(w, room_tile, {64, 64}, {-32, 53});
    add_block(w, room_tile, {112, 16}, {56, -67});
    add_block(w, room_tile, {112, 16}, {56, 77});
    add_block(w, room_tile, {16, 128}, {104, 5});
    const auto C = add_walker(w, from, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    fm_assert(box_free(w, goal, Vector2ui(size)));
    fm_assert(!box_free(w, point::normalize_coords(goal, {0, -1}), Vector2ui(size)));
    fm_assert(!box_free(w, point::normalize_coords(goal, {0, 1}), Vector2ui(size)));
    fm_assert(!passable_between_nodes(A, w, pool, goal, pred));

    auto r1 = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    auto r2 = A.Dijkstra<0, true>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    if (!r1.is_found() || !r2.is_found())
        fm_abort("corridor goal at div %u: found %d, with closest %d", cell, (int)r1.is_found(), (int)r2.is_found());
    fm_assert(r1.path().front() == from && r1.path().back() == goal);
    fm_assert(r2.cost() == r1.cost());
    // The corridor is entered where the box clears its walls.
    const auto mouth_x = corridor_west - (int)size/2;
    const auto x_travel = (u32)(Vector3i(from).x() - mouth_x + Vector3i(goal).x() - mouth_x);
    if (r1.cost() < x_travel)
        fm_abort("corridor goal at div %u: cost %u, the way around is at least %u", cell, r1.cost(), x_travel);
    // With max_dist at that bound, A* runs out of nodes again, and the goal's seed search after
    // it finds no path under max_dist.
    auto r3 = A.Dijkstra<0, false>(w, pool, from, goal, x_travel, Vector2ui(size), pred);
    auto r4 = A.Dijkstra<0, true>(w, pool, from, goal, x_travel, Vector2ui(size), pred);
    if (r3.is_found() || r4.is_found())
        fm_abort("corridor goal at div %u, max_dist %u: found %d, with closest %d", cell, x_travel, (int)r3.is_found(), (int)r4.is_found());
    walk_to(w, C, move(r1), goal, "corridor goal", cell);
}

// Posts 3 px apart past the box leave no free node between them at div 8. In the gaps, the flood
// reaches some positions diagonally first, then cheaper on an axial step.
void check_post_field()
{
    constexpr u32 max_dist = 1024, size = 32, cell = 8;
    constexpr int post = 16, pitch = post + (int)size - 1 + 3;
    const auto from = point{global_coords{flush_ch, flush_tile}, {pitch/2 + 1, pitch/2 + 1}};
    const auto goal = point{global_coords{flush_ch, {12, 8}}, {}};
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};

    auto w = world();
    add_floors(w, from, max_dist, cell);
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++)
            add_block(w, flush_tile, Vector2ub(post), Vector2b{(i8)(i*pitch + 1), (i8)(j*pitch + 1)});
    const auto C = add_walker(w, from, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
    fm_assert(!passable_between_nodes(A, w, pool, from, pred));

    auto r1 = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    auto r2 = A.Dijkstra<0, true>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    if (!r1.is_found() || !r2.is_found())
        fm_abort("post field: found %d, with closest %d", (int)r1.is_found(), (int)r2.is_found());
    fm_assert(r1.path().front() == from && r1.path().back() == goal);
    fm_assert(r2.cost() == r1.cost());

    walk_to(w, C, move(r1), goal, "post field", cell);
}

// The goal stands in a room 10 tiles east of the start, behind a wall 5 tiles long. The search
// without FindClosestOnFailure stops early on a goal it proves walled off, so it stores fewer
// nodes than the search with it, which never stops early. With `open`, a corridor one cell wide
// leads into the room from the east, and only straight steps pass it. Both searches then find
// the goal and store the same number of nodes.
void check_walled_off_goal(bool open)
{
    constexpr u32 max_dist = 1536, size = 32, cell = 4;
    constexpr auto room = local_coords{12, 8};
    const auto from = point{global_coords{flush_ch, {2, 8}}, {}};
    const auto goal = point{global_coords{flush_ch, room}, {}};
    const auto corridor = point::normalize_coords(goal, {40, 0});
    const char* const name = open ? "open room" : "closed room";
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};
    fm_assert(pool.params().div_size() == cell);

    auto w = world();
    add_floors(w, from, max_dist, cell);
    for (auto y = 6u; y <= 10; y++)
        add_block(w, {room.x, (u8)y}, {16, tile_size_xy}, {-40, 0});
    add_block(w, room, {96, 16}, {0, -40});
    add_block(w, room, {96, 16}, {0, 40});
    if (open)
    {
        add_block(w, room, {16, 16}, {40, -24});
        add_block(w, room, {16, 16}, {40, 27});
    }
    else
        add_block(w, room, {16, tile_size_xy}, {40, 0});
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    fm_assert(A.cache()->is_passable_for_bbox(w, pool, goal, pred));
    fm_assert(A.cache()->is_passable_for_bbox(w, pool, corridor, pred) == open);
    fm_assert(!A.cache()->is_passable_for_bbox(w, pool, point::normalize_coords(corridor, {0, -(int)cell}), pred));
    fm_assert(!A.cache()->is_passable_for_bbox(w, pool, point::normalize_coords(corridor, {0, (int)cell}), pred));

    auto r1 = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    const auto n1 = A.last_node_count();
    auto r2 = A.Dijkstra<0, true>(w, pool, from, goal, max_dist, Vector2ui(size), pred);
    const auto n2 = A.last_node_count();
    if (r1.is_found() != open || r2.is_found() != open)
        fm_abort("%s: found %d, with closest %d", name, (int)r1.is_found(), (int)r2.is_found());
    if (open ? n1 != n2 : n1 >= n2)
        fm_abort("%s: %u nodes, with closest %u", name, n1, n2);
    if (open)
    {
        fm_assert(r1.path().front() == from && r1.path().back() == goal);
        fm_assert(r2.cost() == r1.cost());
    }
    else
        fm_assert(r1.path().isEmpty());
}

point at_px(Vector2i px)
{
    return point::normalize_coords(point{flush_ch, {}, {}}, px);
}

// A blocked scenery covering [min, max) in flush_ch's frame. Sides are under 256 px.
void add_rect(world& w, Vector2i min, Vector2i max)
{
    const auto size = max - min, center = min + size/2;
    fm_assert(size.x() > 0 && size.y() > 0 && size.x() < 256 && size.y() < 256);
    const auto tile = (center + half_tile<Vector2i>) / tile_size<int>;
    add_block(w, local_coords{(u8)tile.x(), (u8)tile.y()}, Vector2ub(size), Vector2b(center - tile*tile_size<int>));
}

// The box fits 3 positions across this square spiral corridor, none on a node line, so A* enters or leaves it
// only through a seed search. Each seed's path runs the whole spiral.
void check_spiral_corridor(u32 cell)
{
    constexpr u32 max_dist = 2048, size = 16;
    constexpr int pitch = 32, wall = 14, wall_count = 10;
    constexpr auto origin = Vector2i{514, 514};
    const auto centre = at_px(origin + Vector2i{pitch/2}), outside = at_px(origin + Vector2i{pitch/2, pitch/2 + 200});
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};
    fm_assert(pool.params().div_size() == cell);

    auto w = world();
    add_floors(w, centre, max_dist, cell);
    constexpr Vector2i dirs[] = { {1, 0}, {0, 1}, {-1, 0}, {0, -1} };
    auto a = origin;
    for (int i = 0; i < wall_count; i++)
    {
        const auto b = a + dirs[i % 4]*((i/2 + 1)*pitch);
        add_rect(w, Math::min(a, b) - Vector2i{wall/2}, Math::max(a, b) + Vector2i{wall/2});
        a = b;
    }
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
    fm_assert(box_free(w, centre, Vector2ui(size)));
    fm_assert(!A.cache()->is_passable_for_bbox(w, pool, centre, pred));
    fm_assert(A.cache()->is_passable_for_bbox(w, pool, outside, pred));

    // The corridor's centre line is 20 pitches long, and a path is at most 4 px shorter along each of its 8 legs.
    constexpr u32 corridor_len = 20*pitch - 8*4;
    // Copying each seed's path through the spiral stored 1375 nodes outward at div 8 and 708 at div 16. Inward,
    // the goal's seed path is built once, and A* stores 6083 and 1681 nodes.
    const auto max_out = cell == 8 ? 500u : 300u, max_in = cell == 8 ? 6500u : 1800u;
    for (const bool outward : { true, false })
    {
        const auto from = outward ? centre : outside, to = outward ? outside : centre;
        auto r = A.Dijkstra<0, false>(w, pool, from, to, max_dist, Vector2ui(size), pred);
        const auto n = A.last_node_count(), max = outward ? max_out : max_in;
        if (!r.is_found())
            fm_abort("spiral corridor at div %u, outward %d: not found", cell, (int)outward);
        fm_assert(r.path().front() == from && r.path().back() == to);
        if (r.cost() < corridor_len)
            fm_abort("spiral corridor at div %u, outward %d: cost %u under %u", cell, (int)outward, r.cost(), corridor_len);
        if (n > max)
            fm_abort("spiral corridor at div %u, outward %d: %u nodes, over %u", cell, (int)outward, n, max);
    }
}

// After A* fails, the seed searches add no node, so every node is a lattice point. With the goal sealed off,
// A* expands every node whose f is below max_dist, which nearly fills the octagon around from and to's midpoint.
void check_search_node_count(u32 div)
{
    constexpr u32 max_dist = 8192, size = 16;
    const auto from = at_px({512, 512}), to = at_px({704, 512});
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{div, size, pass_mode::pass}};
    fm_assert(pool.params().div_size() == div);

    auto w = world();
    add_floors(w, from, max_dist/2 + chunk_size_xy, div);
    add_rect(w, {640, 448}, {656, 576});
    add_rect(w, {752, 448}, {768, 576});
    add_rect(w, {656, 448}, {752, 464});
    add_rect(w, {656, 560}, {752, 576});
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
    fm_assert(box_free(w, to, Vector2ui(size)));

    auto r = A.Dijkstra<0, true>(w, pool, from, to, max_dist, Vector2ui(size), pred);
    fm_assert(!r.is_found());
    const auto n = A.last_node_count();
    const auto oct = Search::octile{div};
    const auto area = [&](double R) { return 4*R*R*oct.axial/(oct.diag*(double)div*div); };
    const double hi = Math::floor(area(max_dist/2. + div) + 8*(max_dist/2. + div)/div) + 2;
    const double lo = .9 * area((max_dist - oct(to - from))/2.);
    if (n > Search::cache::max_node_count(max_dist, div) || n > hi || n < lo)
        fm_abort("search node count at div %u: %u nodes, expected %.0f to %.0f, max_node_count %u",
                 div, n, lo, hi, Search::cache::max_node_count(max_dist, div));
}

void test_large_search_limit()
{
    if (is_valgrind())
        return;
    for (auto div : { 4u, 8u, 16u, 32u, 64u })
        check_search_limit(div);
    for (auto div : { 8u, 16u })
        check_search_node_count(div);

    constexpr u32 cell = astar::default_div_size;
    const auto L = Search::cache::max_dist_limit(cell), max_dist = 2*L;
    const auto from = point{global_coords{flush_ch, flush_tile}, {}};
    auto w = world();
    auto A = astar{};
    const auto search = [&](Vector2i off, u32 dist) {
        return A.Dijkstra<0, false>(w, from, from + off, dist, Vector2ui{cell}, Search::never_continue);
    };
    const auto near = Vector2i{97, 53};
    const auto small = search(near, 1024), large = search(near, max_dist);
    fm_assert(small.is_found() && large.is_found());
    fm_assert(small.cost() == large.cost());
    fm_assert(large.path().back() == from + near);
    fm_assert(search({(int)L - tile_size_xy, 0}, max_dist).is_found());
    fm_assert(!search({(int)L + tile_size_xy, 0}, max_dist).is_found());
}

constexpr int gap_wall = 512, gap_wall_depth = 16, gap_dist = 200, gap_start = 448;

// A wall 16 px deep across flush_ch at y = gap_wall, open from x = gap to gap + width. vertical swaps x and y.
void add_wall_gap(world& w, int gap, int width, bool vertical)
{
    const auto flip = [&](Vector2i v) { return vertical ? Vector2i{v.y(), v.x()} : v; };
    const auto span = [&](int x0, int x1) {
        for (int x = x0; x < x1; x += 192)
            add_rect(w, flip({x, gap_wall}), flip({Math::min(x + 192, x1), gap_wall + gap_wall_depth}));
    };
    span(-half_tile<int>, gap);
    span(gap + width, chunk_size<int> - half_tile<int>);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
}

// from and to stand gap_dist from the wall, so no seed search reaches the gap and only A* can find a way through.
// It does exactly when a node row or column lies among the gap's free centre rows or columns.
void check_wall_gap(u32 bbox, bool vertical)
{
    constexpr u32 max_dist = 640, cell = 16;
    const auto params = Grid::Pass::Params{cell, bbox, pass_mode::pass};
    const auto d = (int)params.div_size(), o = (int)params.node_offset(), lo = (int)bbox/2;
    fm_assert(d == (int)cell);
    const auto flip = [&](Vector2i v) { return vertical ? Vector2i{v.y(), v.x()} : v; };
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto& pool = A.pool_registry().pass_pool(params);
    for (int width = (int)bbox - 1; width <= (int)bbox + d - 1; width++)
        for (int gap = gap_start; gap < gap_start + d; gap++)
        {
            const auto x = gap + width/2;
            const auto from = at_px(flip({x, gap_wall - gap_dist}));
            const auto to = at_px(flip({x, gap_wall + gap_wall_depth + gap_dist}));
            auto w = world();
            add_floors(w, from, max_dist, cell);
            add_wall_gap(w, gap, width, vertical);
            bool node_in_gap = false;
            for (int c = gap + lo; c <= gap + width - (int)bbox + lo; c++)
                node_in_gap |= ((c + half_tile<int> - o) & (d - 1)) == 0;
            const auto r = A.Dijkstra<0, false>(w, pool, from, to, max_dist, Vector2ui{bbox}, pred);
            if (r.is_found() != node_in_gap)
                fm_abort("wall gap bbox %u, %s, width %d at %d: found %d", bbox, vertical ? "vertical" : "horizontal",
                         width, gap, (int)r.is_found());
        }
}

// Through an object grid, a critter beside a gap as wide as the box leaves it open, and one inside closes it.
void check_wall_gap_critters(u32 bbox)
{
    constexpr u32 max_dist = 640, cell = 16;
    const auto params = Grid::Pass::Params{cell, bbox, pass_mode::pass};
    const auto lo = (int)bbox/2, gap = gap_start, width = (int)bbox;
    fm_assert(((gap + lo + half_tile<int> - (int)params.node_offset()) & (int)(cell - 1)) == 0);
    const auto from = at_px({gap + lo, gap_wall - gap_dist});
    const auto to = at_px({gap + lo, gap_wall + gap_wall_depth + gap_dist});
    const Search::pred all{Search::never_continue};
    auto A = astar{};
    auto& objects = A.pool_registry().object_pool(params);
    auto w = world();
    add_floors(w, from, max_dist, cell);
    add_wall_gap(w, gap, width, false);
    const auto C = add_npc(w, at_px({gap - (int)bbox + lo, gap_wall + gap_wall_depth + lo}), bbox);
    if (!A.Dijkstra<0, false>(w, objects, from, to, max_dist, Vector2ui{bbox}, all).is_found())
        fm_abort("wall gap bbox %u: a critter beside it closes it", bbox);
    auto i = C->index();
    C->teleport_to(i, at_px({gap + lo, gap_wall + gap_wall_depth/2}), rotation_COUNT);
    if (A.Dijkstra<0, false>(w, objects, from, to, max_dist, Vector2ui{bbox}, all).is_found())
        fm_abort("wall gap bbox %u: a critter in it leaves it open", bbox);
}

// Two astars on one registry find the same path, and the second search builds no grid.
void test_astars_share_grid_registry()
{
    constexpr u32 max_dist = 640, bbox = 32;
    constexpr int lo = bbox/2, gap = gap_start;
    const auto params = Grid::Pass::Params{astar::default_div_size, bbox, pass_mode::pass};
    const auto from = at_px({gap + lo - 128, gap_wall - gap_dist});
    const auto to = at_px({gap + lo + 96, gap_wall + gap_wall_depth + gap_dist});
    const Search::pred all{Search::never_continue};
    auto w = world();
    add_floors(w, from, max_dist, astar::default_div_size);
    add_wall_gap(w, gap, (int)bbox, false);

    Grid::GridRegistry reg;
    astar A{reg}, B{reg};
    fm_assert(&A.pool_registry() == &reg && &B.pool_registry() == &reg);
    auto& c = w[flush_ch];
    fm_assert(reg.pass_pool(params)[c].build_no() == 0);

    const auto seq0 = Grid::detail::GridBase::next_build_no();
    const auto r1 = A.Dijkstra<0, false>(w, from, to, max_dist, Vector2ui{bbox}, all);
    const auto seq1 = Grid::detail::GridBase::next_build_no();
    const auto build_no = reg.pass_pool(params)[c].build_no();
    const auto r2 = B.Dijkstra<0, false>(w, from, to, max_dist, Vector2ui{bbox}, all);
    const auto seq2 = Grid::detail::GridBase::next_build_no();

    fm_assert(r1.is_found() && r2.is_found());
    fm_assert(seq1 > seq0 + 1 && build_no != 0);
    fm_assert_equal(seq1 + 1, seq2);
    fm_assert_equal(build_no, reg.pass_pool(params)[c].build_no());
    fm_assert_equal(r1.cost(), r2.cost());
    fm_assert_equal(r1.path().size(), r2.path().size());
    fm_assert(r1.path().size() > 2);
    for (auto i = 0u; i < r1.path().size(); i++)
        fm_assert(r1.path()[i] == r2.path()[i]);
}

// A corridor 34 px wide on node row 512, closed to the east, opens west through a jog whose free rows 513..515
// hold no node row. Only the seed search from the point in the corridor finds the way out.
void check_jogged_corridor(bool goal_inside)
{
    constexpr u32 max_dist = 1536, size = 32, cell = 4;
    const auto inside = at_px({680, 512}), outside = at_px({100, 512});
    const auto from = goal_inside ? outside : inside, to = goal_inside ? inside : outside;
    const char* const name = goal_inside ? "goal in jogged corridor" : "start in jogged corridor";
    const Search::pred pred{Search::without_critters};
    auto A = astar{};
    auto pool = Grid::Pass::Pool{Grid::Pass::Params{cell, size, pass_mode::pass}};
    fm_assert(pool.params().div_size() == cell);

    auto w = world();
    add_floors(w, from, max_dist, cell);
    add_rect(w, {600, 481}, {632, 497});
    add_rect(w, {600, 531}, {632, 547});
    add_rect(w, {632, 479}, {728, 495});
    add_rect(w, {632, 529}, {728, 545});
    add_rect(w, {728, 479}, {744, 547});
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    fm_assert(passable_between_nodes(A, w, pool, inside, pred));
    fm_assert(box_free(w, at_px({616, 513}), Vector2ui(size)));
    fm_assert(!A.cache()->is_passable_for_bbox(w, pool, at_px({616, 512}), pred));
    fm_assert(!A.cache()->is_passable_for_bbox(w, pool, at_px({616, 516}), pred));

    auto r1 = A.Dijkstra<0, false>(w, pool, from, to, max_dist, Vector2ui(size), pred);
    auto r2 = A.Dijkstra<0, true>(w, pool, from, to, max_dist, Vector2ui(size), pred);
    if (!r1.is_found() || !r2.is_found())
        fm_abort("%s: found %d, with closest %d", name, (int)r1.is_found(), (int)r2.is_found());
    fm_assert(r1.path().front() == from && r1.path().back() == to);
    fm_assert(r2.cost() == r1.cost());
}

bool is_segment_clear(world& w, point a, point b, Vector2ui size, const Search::pred& p)
{
    const auto origin = point{a.chunk3(), {}, {}};
    const auto line = Raycast::bresenham_line{a - origin, b - origin};
    return !find_swept_collider(w, a.chunk3(), line, 0, line.steps(), size, p).has_collider;
}

swept_collider_result sweep_with_grids(world& w, point a, point b, Vector2ui size, const Search::pred& p,
                                       Grid::Object::Pool& objects)
{
    const auto origin = point{a.chunk3(), {}, {}};
    const auto line = Raycast::bresenham_line{a - origin, b - origin};
    std::array<Array<bool>, 4> entry_blocked;
    return find_swept_collider(w, a.chunk3(), line, 0, line.steps(), size, p, objects, entry_blocked);
}

// A critter standing in a sealed corridor closes it to other critters of its size, wherever it moves.
void check_critter_corridor(u32 cell)
{
    constexpr u32 max_dist = 1024, size = 32;
    const auto west = at_px({224, 512}), east = at_px({800, 512});
    auto w = world();
    add_floors(w, west, max_dist, cell);
    for (auto y : { 464, 544 })
        for (auto x : { 176, 400, 624 })
            add_rect(w, {x, y}, {x + 224, y + 16});
    add_rect(w, {176, 480}, {192, 544});
    add_rect(w, {832, 480}, {848, 544});
    const auto S = add_walker(w, west, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    auto A = astar{};
    const auto params = Grid::Pass::Params{cell, size, pass_mode::pass};
    auto& pool = A.pool_registry().pass_pool(params);
    auto& objects = A.pool_registry().object_pool(params);
    const auto search = [&]<bool closest = false>(const bptr<critter>& C, point to) {
        const auto pred = Search::blocks_all_but(C->id);
        return A.Dijkstra<0, closest>(w, objects, C->position(), to, max_dist, Vector2ui{size}, Search::pred{pred});
    };
    const auto expect = [&](const char* what, const bptr<critter>& C, point to, bool found) {
        if (const auto r = search(C, to); r.is_found() != found)
            fm_abort("critter corridor at div %u, %s: found %d", cell, what, (int)r.is_found());
    };
    const auto move_to = [](const bptr<critter>& C, Vector2i px) {
        auto i = C->index();
        C->teleport_to(i, at_px(px), rotation_COUNT);
    };

    expect("alone", S, east, true);
    {
        const auto g = objects[c];
        fm_assert(!g.is_stale());
        const auto far = Vector2i{2*(i32)chunk_size_xy + 512, 512};
        const auto F = add_npc(w, at_px(far), size);
        move_to(F, far + Vector2i{0, 192});
        fm_assert(!g.is_marked_stale() && !g.is_stale());
        expect("alone, with a critter two chunks east", S, east, true);
    }
    const auto B = add_npc(w, at_px({512, 512}), size);
    expect("past a critter", S, east, false);
    {
        const auto r = search.operator()<true>(S, east);
        fm_assert(!r.is_found() && !r.path().isEmpty());
        fm_assert(Vector3i(r.path().back()).x() <= 512 - (int)size);
        const auto pred = Search::blocks_all_but(S->id);
        fm_assert(A.Dijkstra<0, false>(w, pool, west, east, max_dist, Vector2ui{size}, Search::pred{pred}).is_found());
    }
    const Search::pred any{Search::without_critters};
    {
        auto r = A.Dijkstra<0, false>(w, objects, west, east, max_dist, Vector2ui{size}, any);
        fm_assert(r.is_found());
        fm_assert(A.string_pull(w, objects, r, Vector2ui{size}, any));
        const auto sp = std::as_const(r).smoothings();
        const auto pred = Search::blocks_all_but(S->id);
        bool crosses = false;
        for (const auto& [a, b] : pairwise(sp))
        {
            fm_assert(is_segment_clear(w, a.pt, b.pt, Vector2ui{size}, any));
            crosses |= !is_segment_clear(w, a.pt, b.pt, Vector2ui{size}, Search::pred{pred});
        }
        fm_assert(crosses);
    }
    move_to(B, {512, 704});
    expect("after the critter left", S, east, true);
    move_to(B, {704, 512});
    expect("after the critter came back farther east", S, east, false);
    // 8 px apart, so the cells between them hold both.
    move_to(S, {300, 512});
    move_to(B, {340, 512});
    expect("east past a critter beside it", S, east, false);
    expect("west past a critter beside it", B, west, false);
    fm_assert(A.Dijkstra<0, false>(w, objects, S->position(), east, max_dist, Vector2ui{size}, any).is_found());
    {
        const auto pred = Search::blocks_all_but(S->id);
        const auto hit = sweep_with_grids(w, S->position(), east, Vector2ui{size}, Search::pred{pred}, objects);
        fm_assert(hit.has_collider && hit.collider.id == B->id);
        fm_assert(!sweep_with_grids(w, S->position(), east, Vector2ui{size}, any, objects).has_collider);
    }
    move_to(B, {512, 704});
    auto r = search(S, east);
    fm_assert(r.is_found());
    walk_to(w, S, move(r), east, "critter corridor", cell);
}

// The searcher's body covers every cell its seed search can reach, so only self keeps it from blocking the search.
void check_searcher_own_body(u32 cell)
{
    constexpr u32 max_dist = 1024, size = 160;
    const auto from = at_px({512, 512}), goal = at_px({128, 512});
    auto w = world();
    add_floors(w, from, max_dist, cell);
    const auto S = add_npc(w, from, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    auto A = astar{};
    const auto params = Grid::Pass::Params{cell, size, pass_mode::pass};
    auto& objects = A.pool_registry().object_pool(params);
    const auto pred_fn = Search::blocks_all_but(S->id);
    const Search::pred pred{pred_fn};
    if (!A.Dijkstra<0, false>(w, objects, from, goal, max_dist, Vector2ui{size}, pred).is_found())
        fm_abort("searcher's own body at div %u: no path", cell);
    const Search::pred all{Search::never_continue};
    fm_assert(!A.Dijkstra<0, false>(w, objects, from, goal, max_dist, Vector2ui{size}, all).is_found());
}

// A searcher touching a wall and another critter walks away from both.
void check_searcher_pressed(u32 cell)
{
    constexpr u32 max_dist = 1024, size = 32;
    const auto from = at_px({512, 512}), goal = at_px({256, 512});
    auto w = world();
    add_floors(w, from, max_dist, cell);
    add_rect(w, {528, 448}, {560, 576});
    const auto S = add_walker(w, from, size);
    (void)add_npc(w, at_px({512, 480}), size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();
    fm_assert(box_free(w, from, Vector2ui{size}));

    auto A = astar{};
    const auto params = Grid::Pass::Params{cell, size, pass_mode::pass};
    auto& objects = A.pool_registry().object_pool(params);
    const auto pred_fn = Search::blocks_all_but(S->id);
    auto r = A.Dijkstra<0, false>(w, objects, from, goal, max_dist, Vector2ui{size}, Search::pred{pred_fn});
    if (!r.is_found())
        fm_abort("searcher pressed at div %u: no path", cell);
    walk_to(w, S, move(r), goal, "searcher pressed", cell);
}

// A critter stands halfway along a straight path. The smoothed path goes around it and walks to its end.
void check_pull_around_critter(u32 cell)
{
    constexpr u32 max_dist = 1024, size = 32;
    const auto from = at_px({256, 512}), goal = at_px({768, 512});
    auto w = world();
    add_floors(w, from, max_dist, cell);
    const auto S = add_walker(w, from, size);
    (void)add_npc(w, at_px({512, 512}), 64);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    auto A = astar{};
    const auto params = Grid::Pass::Params{cell, size, pass_mode::pass};
    auto& objects = A.pool_registry().object_pool(params);
    const auto pred_fn = Search::blocks_all_but(S->id);
    const Search::pred pred{pred_fn};
    auto r = A.Dijkstra<0, false>(w, objects, from, goal, max_dist, Vector2ui{size}, pred);
    fm_assert(r.is_found());
    fm_assert(A.string_pull(w, objects, r, Vector2ui{size}, pred));
    const auto sp = std::as_const(r).smoothings();
    fm_assert(sp.size() >= 3);
    for (auto k = 0uz; k + 1 < sp.size(); k++)
        if (!is_segment_clear(w, sp[k].pt, sp[k+1].pt, Vector2ui{size}, pred))
            fm_abort("pull around a critter at div %u: segment %zu crosses a collider", cell, k);
    walk_to(w, S, move(r), goal, "pull around a critter", cell);
}

// A closed door fills the gap in a wall, so the path and its smoothing go around the wall, with the static grid alone
// too. Once the door opens, the path goes through it.
void check_door_in_wall_gap()
{
    constexpr u32 max_dist = 1024, size = 32;
    const auto from = at_px({512, 320}), goal = at_px({512, 704});
    const auto own = Vector2ui{size};
    auto w = world();
    add_floors(w, from, max_dist, astar::default_div_size);
    add_rect(w, {256, 472}, {480, 488});
    add_rect(w, {544, 472}, {768, 488});
    const auto make_door = [&](global_coords pos) {
        auto proto = loader.scenery("door1");
        proto.pass = pass_mode::blocked;
        proto.frame = (u16)(proto.atlas->info().nframes - 1);
        auto sc = w.make_scenery(w.make_id(), pos, move(proto));
        fm_assert(sc->scenery_type() == scenery_type::door && sc->is_dynamic());
        return sc;
    };
    const auto open = [](const bptr<scenery>& sc) {
        auto& d = static_cast<door_scenery&>(*sc);
        auto i = d.index();
        fm_assert(d.activate(i));
        for (auto n = 0u; d.active; n++)
        {
            fm_assert(n < 100);
            d.update(sc, i, Second);
        }
        fm_assert(d.pass == pass_mode::pass);
    };
    const auto doorʹ = make_door({flush_ch, {8, 8}});
    const auto S = add_npc(w, from, size);
    auto& c = w[flush_ch];
    c.mark_passability_modified();
    c.ensure_passability();

    auto A = astar{};
    const auto pred_fn = Search::blocks_all_but(S->id);
    const Search::pred pred{pred_fn};
    const auto search = [&] {
        auto r = A.Dijkstra<0, false>(w, from, goal, max_dist, own, pred);
        fm_assert(r.is_found());
        fm_assert(A.string_pull(w, r, own, pred));
        const auto sp = std::as_const(r).smoothings();
        for (auto k = 0uz; k + 1 < sp.size(); k++)
            if (!is_segment_clear(w, sp[k].pt, sp[k+1].pt, own, pred))
                fm_abort("door in a wall gap: smoothed segment %zu crosses a collider", k);
        return r.cost();
    };
    const auto params = Grid::Pass::Params{astar::default_div_size, size, pass_mode::pass};
    auto& pool = A.pool_registry().pass_pool(params);
    const auto static_only_cost = [&] {
        const auto r = A.Dijkstra<0, false>(w, pool, from, goal, max_dist, own, pred);
        fm_assert(r.is_found());
        return r.cost();
    };
    const auto shut = search();
    fm_assert(static_only_cost() == shut);

    {
        const auto g = A.pool_registry().object_pool(params)[c];
        fm_assert(!g.is_stale());
        open(make_door({chunk_coords_{2, 0, 0}, {8, 8}}));
        fm_assert(!g.is_marked_stale() && !g.is_stale());
        fm_assert(search() == shut);
    }

    open(doorʹ);
    const auto through = search();
    fm_assert(through < shut && static_only_cost() == through);
}

// Holes cut a wall as on tile 14:10 of chunk (0, -1) in doc/saves/quicksave.dat. A 28-px box fits through
// the gap only centred at x 888..904, which holds one node column, 894.
void check_wall_cut_by_holes()
{
    constexpr u32 max_dist = 512, size = 28;
    const auto from = at_px({896, 832}), to = at_px({896, 384});
    auto w = world();
    add_floors(w, from, max_dist, astar::default_div_size);
    const auto wall = wall_image_proto{ loader.wall_atlas("concrete1"), 0 };
    auto& c = w[flush_ch];
    for (auto x = 0u; x < TILE_MAX_DIM; x++)
        c.set_wall_north({x, 10u}, wall);
    const auto add_hole = [&](local_coords tile, Vector2b offset, Vector2ub bbox_size) {
        auto proto = hole_proto{};
        proto.offset = offset;
        proto.bbox_size = bbox_size;
        (void)w.make_object<hole>(w.make_id(), global_coords{flush_ch, tile}, move(proto));
        c.mark_passability_modified();
        c.ensure_passability();
    };
    const auto S = add_walker(w, from, size);
    add_hole({14, 11}, {0, -14}, {154, 166});

    auto A = astar{};
    const auto own = S->circumscribed_bbox_size();
    fm_assert(own == Vector2ui{size});
    const auto pred_fn = Search::blocks_all_but(S->id);
    const Search::pred pred{pred_fn};
    fm_assert(!A.Dijkstra<0, false>(w, from, to, max_dist, own, pred).is_found());

    add_hole({14, 10}, {}, {44, 124});
    for (int x : { 887, 888, 904, 905 })
        fm_assert(box_free(w, at_px({x, 598}), own) == (x >= 888 && x <= 904));
    auto r = A.Dijkstra<0, false>(w, from, to, max_dist, own, pred);
    if (!r.is_found())
        fm_abort("wall cut by holes: no path through the gap");
    fm_assert(A.string_pull(w, r, own, pred));
    const auto sp = std::as_const(r).smoothings();
    for (auto k = 0uz; k + 1 < sp.size(); k++)
        if (!is_segment_clear(w, sp[k].pt, sp[k+1].pt, own, pred))
            fm_abort("wall cut by holes: smoothed segment %zu crosses a collider", k);
    walk_to(w, S, move(r), to, "wall cut by holes", astar::default_div_size);
}

} // namespace

void Test::test_dijkstra()
{
    [[maybe_unused]] constexpr bool debug = false;

    auto A = astar{};
    auto w = world();

    constexpr auto wcx = 1, wcy = 1, wtx = 8, wty = 8, wox = 0, woy = 0;
    constexpr auto max_dist = (u32)(Vector2i(Math::abs(wcx)+1, Math::abs(wcy)+1)*chunk_size<Vector2i>).length();
    constexpr auto wch = chunk_coords_{wcx, wcy, 0};
    constexpr auto wt = local_coords{wtx, wty};
    constexpr auto wpos = global_coords{wch, wt};
    const auto from = point{{0, 0, 0}, {11, 9}};
    constexpr auto own_size = Vector2ui{16};
    auto& pool = A.pool_registry().pass_pool(Grid::Pass::Params{astar::default_div_size, own_size.x(), pass_mode::pass});

    add_floors(w, from, max_dist, pool.params().div_size());
    auto& ch = w[wch];
    auto wall = wall_image_proto{loader.invalid_wall_atlas().atlas, 0};

    for (i16 j = wcy - 1; j <= wcy + 1; j++)
        for (i16 i = wcx - 1; i <= wcx + 1; i++)
        {
            auto &c = w[{i, j, 0}];
            for (int k : {  3, 4, 5, 6, 11, 12, 13, 14, 15, })
            {
                c.set_wall_north({ k, k }, wall);
                c.set_wall_west({ k, k }, wall);
            }
        }

    ch.set_wall_west({ wtx,   wty   }, wall);
    ch.set_wall_north({ wtx,   wty   }, wall);
    ch.set_wall_west({ wtx+1, wty   }, wall);
    ch.set_wall_north({ wtx,   wty +1}, wall);

    for (i16 j = wcy - 1; j <= wcy + 1; j++)
        for (i16 i = wcx - 1; i <= wcx + 1; i++)
        {
            auto& c = w[{i, j, 0}];
            c.mark_passability_modified();
            c.ensure_passability();
        }

    const auto goal = point{wpos, {wox, woy}};
    const Search::pred pred{Search::without_critters};

    const auto run = [&]<bool debug, bool closest = true>(point to) {
            return A.Dijkstra<debug ? 1 : 0, closest>(
                w,
                from,
                to,
                max_dist, own_size,
                pred);
    };

    {
        constexpr auto min = (u32)(TILE_SIZE2.length()*.25f) - u32{1},
                       max = (u32)(TILE_SIZE2*2.f).length() + u32{1};
        auto result = run.operator()<debug>(goal);

        fm_assert(!result.is_found());
        fm_assert(!result.path().isEmpty());
        fm_assert(result.size() > 2);
        fm_assert(result.cost() > 1000);
        fm_assert(result.cost() < 3000);
        fm_assert(result.distance() > min);
        fm_assert(result.distance() < max);

        fm_assert(A.cache()->is_passable_for_bbox(w, pool, goal, pred));
        auto result2 = run.operator()<debug, false>(goal);
        fm_assert(!result2.is_found());
        fm_assert(result2.path().isEmpty());
    }

    {
        ch.set_wall_north({ wtx,   wty +1}, {});
        ch.mark_passability_modified();
        ch.ensure_passability();
        auto result = run.operator()<debug>(goal);

        fm_assert(result.is_found());
        fm_assert(!result.path().isEmpty());
        fm_assert(result.size() > 2);
        fm_assert(result.cost() > 1000);
        fm_assert(result.cost() < 3000);
        fm_assert(result.distance() == 0);

        auto result2 = run.operator()<debug, false>(goal);
        fm_assert(result2.is_found());
        fm_assert(result2.cost() == result.cost());
        fm_assert(result2.size() == result.size());
    }

    {
        const auto blocked_cell_goal = [&] {
            for (int y = -half_tile<int>; y < half_tile<int>; y++)
                for (int x = -half_tile<int>; x < half_tile<int>; x++)
                {
                    const auto pt = point{wpos, {(i8)x, (i8)y}};
                    if (!A.cache()->is_passable_for_bbox(w, pool, pt, pred) && box_free(w, pt, own_size))
                        return pt;
                }
            fm_abort("no goal with a blocked cell");
        }();

        auto result = run.operator()<debug>(blocked_cell_goal);
        fm_assert(result.is_found());
        fm_assert(result.path().back() == blocked_cell_goal);

        auto result2 = run.operator()<debug, false>(blocked_cell_goal);
        fm_assert(result2.is_found());
        fm_assert(result2.cost() == result.cost());
    }

    for (auto bbox : { 32u, 31u, 33u })
        test_flush_goals(bbox);
    check_closed_start_cell(32, -2);
    check_closed_start_cell(64, 10);
    for (auto bbox : { 31u, 33u })
        test_odd_body_corridor(bbox);
    test_cache_margin();
    test_large_search_limit();
    for (auto cell : { 8u, 16u, 32u })
    {
        check_pocket(cell, false);
        check_pocket(cell, true);
        check_seeds_past_max_dist(cell);
        check_corridor_goal(cell);
    }
    for (auto cell : { 8u, 16u })
        check_spiral_corridor(cell);
    check_post_field();
    check_walled_off_goal(false);
    check_walled_off_goal(true);
    check_jogged_corridor(true);
    check_jogged_corridor(false);
    for (auto bbox : { 16u, 32u })
    {
        check_wall_gap(bbox, false);
        check_wall_gap(bbox, true);
        check_wall_gap_critters(bbox);
    }
    test_astars_share_grid_registry();
    for (auto cell : { 8u, 16u })
    {
        check_critter_corridor(cell);
        check_searcher_own_body(cell);
        check_searcher_pressed(cell);
        check_pull_around_critter(cell);
    }
    check_door_in_wall_gap();
    check_wall_cut_by_holes();
}

} // namespace floormat
