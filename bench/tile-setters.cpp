#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/tile-image.hpp"
#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "loader/loader.hpp"
#include "compat/borrowed-ptr.hpp"
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

// Both atlases have pass mode pass, so set_ground() leaves the R-tree alone.
void Chunk_Set_Ground(benchmark::State& state)
{
    world w;
    auto& c = w[chunk_coords_{0, 0, 0}];
    const bptr<ground_atlas> atlases[2] = { loader.ground_atlas("tiles"), loader.ground_atlas("floor-tiles") };
    for (u32 i = 0; i < TILE_COUNT; i++)
        c.set_ground(i, { atlases[0], 0 });
    c.ensure_passability();

    u32 k = 0;
    for (auto _ : state)
    {
        k ^= 1;
        for (u32 i = 0; i < TILE_COUNT; i++)
            c.set_ground(i, { atlases[k], 0 });
    }
    state.SetItemsProcessed(state.iterations() * (int64_t)TILE_COUNT);
}
BENCHMARK(Chunk_Set_Ground);

// A new chunk is already marked, so mark_passability_modified() returns at once.
void Chunk_Set_Wall_North(benchmark::State& state)
{
    world w;
    auto& c = w[chunk_coords_{0, 0, 0}];
    const bptr<wall_atlas> atlases[2] = { loader.wall_atlas("empty"), loader.wall_atlas("test1") };

    u32 k = 0;
    for (auto _ : state)
    {
        k ^= 1;
        for (u32 i = 0; i < TILE_COUNT; i++)
            c.set_wall_north(i, { atlases[k], 0 });
    }
    state.SetItemsProcessed(state.iterations() * (int64_t)TILE_COUNT);
}
BENCHMARK(Chunk_Set_Wall_North);

} // namespace

} // namespace floormat
