#include "cover-world.hpp"
#include "src/grid-pass.hpp"
#include "src/grid-object.hpp"
#include "src/grid-cover.hpp"
#include "src/grid-order.hpp"
#include "src/grid-registry.hpp"
#include "src/critter-script-cover-point.hpp"
#include "src/point.inl"
#include "src/intra-coord.inl"
#include "src/search.hpp"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/critter.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/anim-atlas.hpp"
#include "src/tile-image.hpp"
#include "src/tile-defs.hpp"
#include "loader/loader.hpp"
#include "loader/scenery-cell.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/function-view.hpp"
#include "compat/nanosecond.hpp"
#include <bit>
#include <cr/Optional.h>
#include <mg/Functions.h>
#include <mg/Range.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

chunk& make_chunk1(chunk& c, bool val, bool flipped)
{
    auto floor = tile_image_proto { loader.ground_atlas("texel"), 0 };
    auto empty = tile_image_proto{};

    constexpr u8 mat[TILE_MAX_DIM][TILE_MAX_DIM] = {
        { 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, },
        { 0, 1, 1, 1, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 0, },
        { 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, },
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, },
    };

    if (!flipped)
        for (auto j = 0u; j < TILE_MAX_DIM; j++)
            for (auto i = 0u; i < TILE_MAX_DIM; i++)
                c.set_ground({i, j}, !!mat[i][j] == val ? floor : empty);
    else
        for (auto j = 0u; j < TILE_MAX_DIM; j++)
            for (auto i = 0u; i < TILE_MAX_DIM; i++)
                c.set_ground({i, j}, !!mat[j][i] == val ? floor : empty);

    return c;
}

chunk& make_chunk3(chunk& c, bool do_empty)
{
    auto floor = tile_image_proto { loader.ground_atlas("texel"), 0 };
    auto empty = tile_image_proto{};

    for (auto j = 0u; j < TILE_MAX_DIM; j++)
        for (auto i = 0u; i < TILE_MAX_DIM; i++)
            c.set_ground({i, j}, floor);
    if (do_empty)
        c.set_ground({0, 0}, empty);
    return c;
}

void rebuild(chunk& c)
{
    c.mark_passability_modified();
    c.ensure_passability();
}

void Grid_Build(benchmark::State& state)
{
    auto w = world();
    auto& c1 = w[{1, 0, 0}];
    auto& c2 = make_chunk1(w[{2, 0, 0}], true, false);
    auto& c3 = make_chunk3(w[{3, 0, 0}], false);
    auto& c4 = make_chunk3(w[{4, 0, 0}], true);
    auto& c5 = make_chunk1(w[{5, 0, 0}], false, true);
    auto& c6 = make_chunk1(w[{6, 0, 0}], false, false);
    auto& c7 = make_chunk1(w[{7, 0, 0}], true, true);

    for (auto* cʹ : { &c1, &c2, &c3, &c4, &c5, &c6, &c7 })
        rebuild(*cʹ);

    Pass::Pool pool{Pass::Params{(u32)state.range(0), pass_mode::pass}};
    pool.build_if_stale_all();

    Pass::Grid g1 = pool[c1];
    Pass::Grid g2 = pool[c2];
    Pass::Grid g3 = pool[c3];
    Pass::Grid g4 = pool[c4];
    Pass::Grid g5 = pool[c5];
    Pass::Grid g6 = pool[c6];
    Pass::Grid g7 = pool[c7];
    g1.build_if_stale();
    g2.build_if_stale();
    g3.build_if_stale();
    g4.build_if_stale();
    g5.build_if_stale();
    g6.build_if_stale();
    g7.build_if_stale();

    for (auto _ : state)
    {
        g1.mark_stale();
        g2.mark_stale();
        g3.mark_stale();
        g4.mark_stale();
        g5.mark_stale();
        g6.mark_stale();
        g7.mark_stale();

        g1.build_if_stale();
        g2.build_if_stale();
        g3.build_if_stale();
        g4.build_if_stale();
        g5.build_if_stale();
        g6.build_if_stale();
        g7.build_if_stale();
    }
}

BENCHMARK(Grid_Build)->Arg(16)->Arg(8)->Unit(benchmark::kMillisecond);

void Object_Grid_Build(benchmark::State& state)
{
    auto w = world();
    auto cp = critter_proto{};
    cp.bbox_size = Vector2ub{32};
    cp.pass = pass_mode::blocked;
    u32 seed = 0x2545f491;
    const auto next_tile = [&] {
        seed = seed * 1664525u + 1013904223u;
        return (u8)((seed >> 8) % TILE_MAX_DIM);
    };
    for (i16 cy = -1; cy <= 1; cy++)
        for (i16 cx = -1; cx <= 1; cx++)
        {
            const auto ch = chunk_coords_{cx, cy, 0};
            make_chunk3(w[ch], false);
            for (auto i = 0u; i < (u32)state.range(1); i++)
            {
                const auto x = next_tile(), y = next_tile();
                w.make_object<critter>(w.make_id(), {ch, {x, y}}, cp);
            }
        }

    Pass::Pool pass_pool{Pass::Params{(u32)state.range(0), pass_mode::pass}};
    Grid::Object::Pool pool{pass_pool};
    auto g = pool[w[chunk_coords_{0, 0, 0}]];
    g.build_if_stale();

    for (auto _ : state)
    {
        g.mark_stale();
        g.build_if_stale();
    }
}

BENCHMARK(Object_Grid_Build)->ArgNames({"div", "critters"})->Args({16, 16})->Args({8, 16})->Unit(benchmark::kMicrosecond);

void Cover_Build(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    auto& c = w[{0, 0, 0}];

    const auto div_size = (u32)state.range(0);
    Pass::Pool pass_pool{Pass::Params{div_size, pass_mode::shoot_through}};
    Grid::Cover::Pool pool{Grid::Cover::Params{div_size}, pass_pool};
    Grid::Cover::Grid g = pool[c];

    for (auto _ : state)
    {
        g.mark_stale();
        g.build_if_stale();
        // The rebuild filled octant 0, which only counts cells. Octant 1 is non-octilinear.
        (void)g.ensure_octant(1);
    }
}

BENCHMARK(Cover_Build)->Arg(16)->Arg(8)->Unit(benchmark::kMillisecond);

// The eight octants along an axis or a diagonal.
void Cover_Aligned(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    auto& c = w[{0, 0, 0}];

    const auto div_size = (u32)state.range(0);
    Pass::Pool pass_pool{Pass::Params{div_size, pass_mode::shoot_through}};
    Grid::Cover::Pool pool{Grid::Cover::Params{div_size}, pass_pool};
    Grid::Cover::Grid g = pool[c];

    for (auto _ : state)
    {
        g.mark_stale();
        g.build_if_stale();
        for (auto k = 4u; k < Grid::Cover::octant_count; k += 4)
            (void)g.ensure_octant(k);
    }
}

BENCHMARK(Cover_Aligned)->Arg(64)->Arg(16)->Arg(8)->Arg(2)->Unit(benchmark::kMicrosecond);

// Fills octants 0 and 16, which read a pass bit per cell.
void Cover_Horizontal(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    auto& c = w[{0, 0, 0}];

    const auto div_size = (u32)state.range(0);
    Pass::Pool pass_pool{Pass::Params{div_size, pass_mode::shoot_through}};
    Grid::Cover::Pool pool{Grid::Cover::Params{div_size}, pass_pool};
    Grid::Cover::Grid g = pool[c];

    const auto fill = [&] {
        g.mark_stale();
        g.build_if_stale();
        (void)g.ensure_octant(Grid::Cover::octant_count / 2);
    };
    fill();
    for (auto _ : state)
        fill();
}

BENCHMARK(Cover_Horizontal)->Arg(64)->Arg(16)->Arg(8)->Arg(2)->Unit(benchmark::kMicrosecond);

// The 24 non-octilinear octants.
void Cover_Non_Aligned(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    auto& c = w[{0, 0, 0}];

    const auto div_size = (u32)state.range(0);
    Pass::Pool pass_pool{Pass::Params{div_size, pass_mode::shoot_through}};
    Grid::Cover::Pool pool{Grid::Cover::Params{div_size}, pass_pool};
    Grid::Cover::Grid g = pool[c];

    for (auto _ : state)
    {
        g.mark_stale();
        g.build_if_stale();
        for (auto k = 0u; k < Grid::Cover::octant_count; k++)
            if (k % 4 != 0)
                (void)g.ensure_octant(k);
    }
}

BENCHMARK(Cover_Non_Aligned)->Arg(64)->Arg(16)->Arg(8)->Arg(2)->Unit(benchmark::kMicrosecond);

constexpr auto cover_body = Vector2ui{24, 24};

struct find_case
{
    Vector2i npc;
    float bearing_deg, dist;
};

// The npc stands on a tile corner in chunk (0, 0). Case 4's threat is past the cover grid's 1024 px cap.
constexpr find_case find_cases[] = {
    { {  96, 544 },  10,  256 },
    { { 800,  96 }, 100,  192 },
    { { 416, 800 }, 200,  512 },
    { { 864, 864 }, 300,  384 },
    { { 160, 160 }, 140, 1536 },
    { { 352, 416 }, 250,   96 },
};

Cover::Point::query make_cover_query(world& w, const find_case& f)
{
    const auto a = Rad{Deg{f.bearing_deg}};
    const auto threat = f.npc + Vector2i(Math::round(Vector2{Math::cos(a), Math::sin(a)} * f.dist));
    const auto npc = point{Vector3i{f.npc, 0}};
    const auto min = Vector2(npc.intra().center_shifted() - Vector2i(cover_body/2u));
    fm_assert(Search::is_passable(w, npc.chunk3(), Range2D::fromSize(min, Vector2(cover_body)), Search::never_continue));
    return { npc, cover_body, point{Vector3i{threat, 0}}, 3*(u32)tile_size_xy };
}

void set_find_counters(benchmark::State& state, const Cover::Point::result& r)
{
    state.counters["found"] = r.found;
    state.counters["candidates"] = r.candidates;
}

// Counts the octants built on the 3×3 chunks, those along an axis or a diagonal apart from the rest.
void set_built_octant_counters(benchmark::State& state, world& w, Grid::Cover::Pool& pool,
                               u32 num_octilinear_octants_built_before)
{
    constexpr u32 octilinear_octants = 0x11111111u;
    u32 num_non_octilinear_octants = 0, num_octilinear_octants = 0;
    for_cover_chunks([&](chunk_coords_ ch) {
        const auto k = pool[w[ch]].built_octants();
        num_non_octilinear_octants += (u32)std::popcount(k & ~octilinear_octants);
        num_octilinear_octants += (u32)std::popcount(k & octilinear_octants);
    });
    state.counters["num_non_octilinear_octants"] = num_non_octilinear_octants;
    state.counters["num_octilinear_octants"] = num_octilinear_octants - num_octilinear_octants_built_before;
}

// Every grid and octant the query reads is built, as for each later seek from the same threat.
void Cover_Find(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    const auto params = Grid::Cover::Params{(u32)state.range(0)};
    const auto q = make_cover_query(w, find_cases[state.range(1)]);
    Grid::GridRegistry pools;
    Cover::Point::finder finder;
    const Search::pred pred{Search::never_continue};
    auto r = finder.find(w, pools, params, q, pred);
    for (auto _ : state)
        r = finder.find(w, pools, params, q, pred);
    set_find_counters(state, r);
}

// As Cover_Find, through the read-only overload. The writable one builds the grids first.
void Cover_Find_Read_Only(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    const auto params = Grid::Cover::Params{(u32)state.range(0)};
    const auto q = make_cover_query(w, find_cases[state.range(1)]);
    Grid::GridRegistry pools;
    Cover::Point::finder finder;
    const Search::pred pred{Search::never_continue};
    (void)finder.find(w, pools, params, q, pred);
    const world& cw = w;
    const Grid::Cover::Pool& cover_pool = pools.cover_pool(params);
    Array<grid_order> orders;
    Cover::Point::result r;
    for (auto _ : state)
        r = finder.find(cw, cover_pool, q, pred, orders);
    fm_assert(orders.isEmpty());
    set_find_counters(state, r);
}

// The first seek from a threat at a bearing no cover grid has seen: the pass grids and cover grids
// are built, but only octant 0 of each.
void Cover_Find_Octants(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    const auto params = Grid::Cover::Params{(u32)state.range(0)};
    const auto q = make_cover_query(w, find_cases[state.range(1)]);
    Optional<Grid::GridRegistry> pools;
    Cover::Point::finder finder;
    Cover::Point::result r;
    for (auto _ : state)
    {
        state.PauseTiming();
        pools = NullOpt;
        pools.emplace();
        auto& pass_pool = pools->pass_pool(Pass::Params{params.div_size, pass_mode::shoot_through});
        auto& cover_pool = pools->cover_pool(params);
        for_cover_chunks([&](chunk_coords_ ch) {
            pass_pool[w[ch]].build_if_stale();
            cover_pool[w[ch]].build_if_stale();
        });
        state.ResumeTiming();
        r = finder.find(w, *pools, params, q, Search::never_continue);
    }
    set_find_counters(state, r);
    set_built_octant_counters(state, w, pools->cover_pool(params), 9);
}

// The first seek in an area: every grid the query reads is built from nothing.
void Cover_Find_Fresh(benchmark::State& state)
{
    auto w = world();
    make_cover_world(w);
    const auto params = Grid::Cover::Params{(u32)state.range(0)};
    const auto q = make_cover_query(w, find_cases[state.range(1)]);
    Optional<Grid::GridRegistry> pools;
    Cover::Point::finder finder;
    Cover::Point::result r;
    for (auto _ : state)
    {
        state.PauseTiming();
        pools = NullOpt;
        pools.emplace();
        state.ResumeTiming();
        r = finder.find(w, *pools, params, q, Search::never_continue);
    }
    set_find_counters(state, r);
    set_built_octant_counters(state, w, pools->cover_pool(params), 0);
}

void find_args(benchmark::Benchmark* b)
{
    b->ArgNames({"div", "case"})->ArgsProduct({{8, 16}, benchmark::CreateDenseRange(0, (i64)std::size(find_cases) - 1, 1)});
}

BENCHMARK(Cover_Find)->Apply(find_args)->Unit(benchmark::kMicrosecond);
BENCHMARK(Cover_Find_Read_Only)->Apply(find_args)->Unit(benchmark::kMicrosecond);
BENCHMARK(Cover_Find_Octants)->Apply(find_args)->Unit(benchmark::kMillisecond);
BENCHMARK(Cover_Find_Fresh)->Apply(find_args)->Unit(benchmark::kMillisecond);

struct cover_world_5x5
{
    world w;
    chunk* chunks_3x3[9];
    chunk* chunks_5x5[25];
    Pass::Pool pass_pool;
    Grid::Object::Pool object_pool;
    Pass::Pool shoot_through_pool;
    Optional<Grid::Cover::Pool> cover_pool;

    cover_world_5x5(u32 div_size, bool has_cover_grids);
    void build_grids_and_octants();
};

cover_world_5x5::cover_world_5x5(u32 div_size, bool has_cover_grids):
    pass_pool{Pass::Params{div_size, pass_mode::pass}},
    object_pool{pass_pool},
    shoot_through_pool{Pass::Params{div_size, pass_mode::shoot_through}}
{
    u32 num_chunks_3x3 = 0, num_chunks_5x5 = 0;
    for (i16 y = -2; y <= 2; y++)
        for (i16 x = -2; x <= 2; x++)
        {
            auto& c = w[chunk_coords_{x, y, 0}];
            make_cover_chunk(w, c);
            chunks_5x5[num_chunks_5x5++] = &c;
            if (Math::abs(x) <= 1 && Math::abs(y) <= 1)
                chunks_3x3[num_chunks_3x3++] = &c;
        }
    if (has_cover_grids)
        cover_pool.emplace(Grid::Cover::Params{div_size}, shoot_through_pool);
}

void cover_world_5x5::build_grids_and_octants()
{
    for (auto* c : chunks_3x3)
    {
        auto pass_grid = pass_pool[*c];
        pass_grid.build_if_stale();
        auto object_grid = object_pool[*c];
        object_grid.build_if_stale();
    }
    if (cover_pool)
        for (auto* c : chunks_5x5)
        {
            auto cover_grid = (*cover_pool)[*c];
            cover_grid.build_if_stale();
            for (auto k = 0u; k < Grid::Cover::octant_count; k++)
                (void)cover_grid.ensure_octant(k);
        }
}

// Reads every grid that mark_grids_stale() marks for the door's chunk, all 32 octants of each cover grid included.
void Grids_After_Door_Swing(benchmark::State& state)
{
    cover_world_5x5 cw{(u32)state.range(0), state.range(1) != 0};
    auto& w = cw.w;
    auto proto = loader.scenery("door1");
    proto.pass = pass_mode::blocked;
    proto.frame = (u16)(proto.atlas->info().nframes - 1);
    const auto door_object = w.make_scenery(w.make_id(), {chunk_coords_{0, 0, 0}, {8, 5}}, move(proto));
    auto& door = static_cast<door_scenery&>(*door_object);

    cw.build_grids_and_octants();
    const auto octant_fills_before = cw.cover_pool ? cw.cover_pool->octant_fills() : 0u;
    const auto frame_duration = door.atlas->frame_duration();
    for (auto _ : state)
    {
        auto i = door_object->index();
        fm_assert(door.activate(i));
        do
        {
            door.update(door_object, i, frame_duration);
            cw.build_grids_and_octants();
        }
        while (door.active);
    }
    if (cw.cover_pool)
        state.counters["octant_fills"] = benchmark::Counter(
            (double)(cw.cover_pool->octant_fills() - octant_fills_before), benchmark::Counter::kAvgIterations);
}

BENCHMARK(Grids_After_Door_Swing)
    ->ArgNames({"div", "cover"})->ArgsProduct({{16, 8}, {0, 1}})->Unit(benchmark::kMicrosecond);

// Each iteration puts the objects on other tiles, so that the branch predictor can't learn a single input.
// An object on a tile that make_cover_chunk() already blocked would change no grid.
void Grids_After_Adding_And_Removing_Scenery(benchmark::State& state)
{
    cover_world_5x5 cw{(u32)state.range(0), state.range(1) != 0};
    auto& w = cw.w;
    scenery_proto proto;
    proto.atlas     = loader.invalid_scenery_atlas().proto->atlas;
    proto.subtype   = generic_scenery_proto{};
    proto.bbox_size = {24, 24};
    proto.pass      = pass_mode::blocked;

    constexpr auto ch = chunk_coords_{0, 0, 0};
    local_coords free_tiles[TILE_COUNT];
    u32 num_free_tiles = 0;
    for (auto j = 0u; j < TILE_MAX_DIM; j++)
        for (auto i = 0u; i < TILE_MAX_DIM; i++)
        {
            const auto pt = point{ch, local_coords{i, j}, {}};
            const auto min = Vector2(pt.intra().center_shifted() - Vector2i(proto.bbox_size)/2);
            if (Search::is_passable(w, ch, Range2D::fromSize(min, Vector2(proto.bbox_size))))
                free_tiles[num_free_tiles++] = local_coords{i, j};
        }
    fm_assert(num_free_tiles > 0);

    const auto num_objects = (u32)state.range(2);
    bptr<scenery> objects[16];
    fm_assert(num_objects <= std::size(objects));
    u32 iteration = 0;
    const auto add_and_remove_objects = [&] {
        for (auto k = 0u; k < num_objects; k++)
        {
            const auto tile = free_tiles[(iteration*37 + k*11) % num_free_tiles];
            objects[k] = w.make_scenery(w.make_id(), {ch, tile}, scenery_proto{proto});
        }
        cw.build_grids_and_octants();
        for (auto k = num_objects; k-- > 0; )
            objects[k]->chunk().remove_object(*objects[k], objects[k]->index());
        cw.build_grids_and_octants();
        iteration++;
    };

    cw.build_grids_and_octants();
    add_and_remove_objects();
    const auto octant_fills_before = cw.cover_pool ? cw.cover_pool->octant_fills() : 0u;
    for (auto _ : state)
        add_and_remove_objects();
    if (cw.cover_pool)
        state.counters["octant_fills"] = benchmark::Counter(
            (double)(cw.cover_pool->octant_fills() - octant_fills_before), benchmark::Counter::kAvgIterations);
}

BENCHMARK(Grids_After_Adding_And_Removing_Scenery)
    ->ArgNames({"div", "cover", "objects"})->ArgsProduct({{16, 8}, {0, 1}, {1, 16}})
    ->Unit(benchmark::kMicrosecond);

} // namespace

} // namespace floormat
