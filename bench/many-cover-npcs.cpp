#include "compat/assert.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/function-view.hpp"
#include "compat/nanosecond.inl"
#include "loader/loader.hpp"
#include "src/chunk.hpp"
#include "src/critter.hpp"
#include "src/critter-script.hpp"
#include "src/critter-script-cover.hpp"
#include "src/critter-script-cover-search.hpp"
#include "src/ground-atlas.hpp"
#include "src/hole.hpp"
#include "src/light.hpp"
#include "src/object-storage.inl"
#include "src/point.inl"
#include "src/scenery.hpp"
#include "src/search-astar.hpp"
#include "src/search-pred.hpp"
#include "src/search-result.hpp"
#include "src/tile-image.hpp"
#include "src/wall-atlas.hpp"
#include "src/world.hpp"
#include <cr/GrowableArray.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

constexpr local_coords map_west_walls[] = {
    {5, 5}, {5, 6}, {11, 7}, {11, 8}, {9, 10}, {9, 11}, {8, 7},
};
constexpr local_coords map_north_walls[] = {
    {9, 4}, {10, 4}, {11, 9}, {12, 9}, {4, 10}, {5, 10}, {6, 10}, {8, 7},
};
constexpr local_coords waypoint_tile{14, 5};
constexpr i16 num_chunks_per_side = 4;
constexpr u32 num_chunks = num_chunks_per_side * num_chunks_per_side;
constexpr u32 frames_per_player_walk_script = 120, num_warmup_frames = 60, num_timed_frames = 3000;

void make_map_chunk(chunk& c)
{
    auto floor = loader.ground_atlas("floor-tiles");
    auto wall = loader.wall_atlas("test1", loader_policy::warn);
    for (auto k = 0u; k < TILE_COUNT; k++)
        c.set_ground(k, { floor, variant_t(k % floor->num_tiles()) });
    for (const auto tile : map_west_walls)
        c.set_wall_west(tile, { wall, (variant_t)-1 });
    for (const auto tile : map_north_walls)
        c.set_wall_north(tile, { wall, (variant_t)-1 });
    c.mark_modified();
}

critter_proto make_npc_proto(point pt, Vector2ub bbox_size)
{
    critter_proto p;
    p.name = "npc"_s;
    p.offset = pt.offset();
    p.bbox_size = bbox_size;
    return p;
}

point waypoint(u32 i)
{
    const auto y = (i16)(i / num_chunks_per_side % num_chunks_per_side);
    const auto k = (i16)(i % num_chunks_per_side);
    const auto x = y % 2 == 0 ? k : (i16)(num_chunks_per_side - 1 - k);
    return point{chunk_coords_{x, y, 0}, waypoint_tile, {}};
}

void update_every_object(world& w, ArrayView<const chunk_coords_> chunks, Ns dt)
{
    const auto frame_no = w.increment_frame_no();
    w.advance_game_time(dt);
    for (auto ch : chunks)
    {
        auto* const c = w.at(ch);
        if (!c)
            continue;
        c->objects().visit_lists([&]<typename T>(object_list<T>& l) {
            auto size = l.size();
            for (auto i = 0u; i < size; i++)
            {
                auto index = usize{i};
                T& e = l[i];
                if (e.last_frame_no == frame_no) [[unlikely]]
                    continue;
                e.last_frame_no = frame_no;
                e.update(l.ptr(i), index, dt);
                if (&e.chunk() != c || index > i) [[unlikely]]
                {
                    i--;
                    size = l.size();
                }
            }
        });
    }
}

void Many_Cover_Npcs(benchmark::State& st)
{
    const auto num_npcs = (u32)st.range(0);
    constexpr auto npc_size = Vector2ub{24, 24}, player_bbox_size = Vector2ub{32, 32};

    auto w = world();
    Array<chunk_coords_> chunks;
    arrayReserve(chunks, num_chunks);
    for (i16 y = 0; y < num_chunks_per_side; y++)
        for (i16 x = 0; x < num_chunks_per_side; x++)
        {
            make_map_chunk(w[chunk_coords_{x, y, 0}]);
            arrayAppend(chunks, chunk_coords_{x, y, 0});
        }
    w.init_scripts();

    auto player = w.make_object<critter>(w.make_id(), waypoint(0).coord(),
                                         make_npc_proto(waypoint(0), player_bbox_size));
    astar A;
    const Cover::Script::options options{};
    Array<object_id> npc_ids;
    arrayReserve(npc_ids, num_npcs);
    for (u32 i = 0; i < num_chunks; i++)
    {
        const auto num_chunk_npcs = num_npcs / num_chunks + (i < num_npcs % num_chunks ? 1u : 0u);
        u32 num_placed = 0;
        for (u32 k = 0; k < TILE_COUNT && num_placed < num_chunk_npcs; k++)
        {
            const auto tile = local_coords{(usize)(k * 167 % TILE_COUNT)};
            const auto pt = point{chunks[i], tile, {}};
            if (tile == waypoint_tile || !w[chunks[i]].can_place_object(make_npc_proto(pt, npc_size), tile))
                continue;
            auto c = w.make_object<critter>(w.make_id(), pt.coord(), make_npc_proto(pt, npc_size));
            c->script.do_reassign(critter_script::make_cover_script(A, player->id, options.div_size), c);
            Cover::Script::set_options(*c, options);
            arrayAppend(npc_ids, c->id);
            num_placed++;
        }
        fm_assert(num_placed == num_chunk_npcs);
    }

    const auto player_size = player->circumscribed_bbox_size();
    const auto blocks_all_but_player = Search::blocks_all_but(player->id);
    constexpr auto dt = Second / 60;
    u32 frame = 0, waypoint_index = 0, num_player_teleports = 0;
    const auto send_player_to_next_waypoint = [&] {
        waypoint_index = (waypoint_index + 1) % num_chunks;
        const auto from = player->position(), to = waypoint(waypoint_index);
        const auto max_dist = Cover::max_search_path_length(from, to);
        auto path = A.Dijkstra<0, false>(w, from, to, max_dist, player_size, blocks_all_but_player);
        if (path.is_found())
        {
            (void)A.string_pull(w, path, player_size, blocks_all_but_player);
            player->script.do_reassign(critter_script::make_walk_script(move(path)), player);
        }
        else
        {
            if (player->moves.AUTO)
                player->script.do_clear(player);
            auto index = player->index();
            player->teleport_to(index, to, rotation_COUNT);
            num_player_teleports++;
        }
    };

    for (; frame < num_warmup_frames; frame++)
    {
        if (frame % frames_per_player_walk_script == 0)
            send_player_to_next_waypoint();
        update_every_object(w, chunks, dt);
    }
    for (auto _ : st)
    {
        if (frame % frames_per_player_walk_script == 0)
            send_player_to_next_waypoint();
        update_every_object(w, chunks, dt);
        frame++;
    }

    u32 num_hidden_npcs = 0;
    for (const auto id : npc_ids)
    {
        const auto c = w.find_object<critter>(id);
        fm_assert(c);
        const auto s = Cover::Script::get_status(*c);
        fm_assert(s);
        if (s->st == Cover::Script::status::state::hidden)
            num_hidden_npcs++;
        c->script.do_clear(c);
    }
    if (player->moves.AUTO)
        player->script.do_clear(player);
    w.finish_scripts();

    st.counters["num_hidden_npcs"] = num_hidden_npcs;
    st.counters["num_player_teleports"] = num_player_teleports;
}

BENCHMARK(Many_Cover_Npcs)->ArgName("npcs")->Arg(8)->Arg(16)->Arg(64)
    ->Iterations(num_timed_frames)->Unit(benchmark::kMicrosecond);

} // namespace

} // namespace floormat
