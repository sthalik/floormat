#pragma once
#include "compat/defs.hpp"
#include "grid-pass.hpp"
#include "search-pred.hpp"
#include "tile-defs.hpp"
#include "compat/virtual-memory.hpp"
#include <cr/ArrayView.h>
#include <mg/Vector2.h>

namespace floormat {
class world;
struct point;
struct local_coords;
} // namespace floormat

namespace floormat::Search {

constexpr inline int seed_search_radius = 2*tile_size_xy;

struct cache
{
    // Caps the bytes of one search's cells and nodes together.
    static constexpr usize max_size_bytes = sizeof nullptr > 4 ? 4uz << 30 :
                                            fm_ASAN ? 4uz << 27 : // 32-bit ASan can run out of free 1 GiB ranges.
                                            4uz << 28;
    static constexpr u32 node_size = 16;

    Vector2ui size;
    Vector2i start{(int)((1u << 31) - 1)};
    u32 div_size_ = 0;
    u32 div_count_ = 0;
    // A node's index and dist, both -1 once clear_chunk() ran for the cell's chunk in this search.
    // TODO commit each chunk's cells in clear_chunk(), instead of the whole window in allocate().
    struct cell { u32 index, dist; };
    ArrayView<cell> cells;
    // Holds the nodes from its start and the cells at its end.
    virtual_memory memory;
    usize nodes_committed = 0, cells_committed = 0;

    cache();
    ~cache() noexcept;
    fm_DISABLE_COPY(cache);

    u32 get_chunk_index(Vector2i chunk) const;
    static u32 get_chunk_index(Vector2i start, Vector2ui size, Vector2i coord);
    u32 get_tile_index(intra_coord pos) const;
    static Vector2ui get_size_to_allocate(point from, point to, u32 max_dist);
    // A search appends at most this many nodes.
    static u32 max_node_count(u32 max_dist, u32 div_size);
    // The largest max_dist whose cells and max_node_count() nodes fit in max_size_bytes.
    static u32 max_dist_limit(u32 div_size);

    [[nodiscard]] u32 allocate(point from, point to, u32 max_dist, u32 div_size);
    // Returns the committed bytes below the cells, after committing up to `bytes` of them.
    ArrayView<char> commit_nodes(usize bytes);
    void add_index(u32 chunk_index, u32 tile_index, u32 index, u32 dist);
    u32 lookup_index(u32 chunk_index, u32 tile_index);
    cell& at(u32 chunk_index, u32 tile_index);
    // Sets index and dist of the chunk's cells to -1. Call it once per chunk and search, before the chunk's
    // first lookup.
    void clear_chunk(u32 chunk_index);

    bool is_passable_for_bbox(world& w, Grid::Pass::Pool& pool, point pt, const pred& p);
};

} // namespace floormat::Search
