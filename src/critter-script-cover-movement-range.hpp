#pragma once
#include "object-id.hpp"
#include "point.hpp"
#include <array>
#include <cr/Array.h>
#include <cr/ArrayView.h>
#include <cr/Optional.h>

namespace floormat { class world; }
namespace floormat::Grid { class GridRegistry; }
namespace floormat::Grid::Pass { class Pool; }
namespace floormat::Grid::Object { class Pool; }

namespace floormat::Cover {

class movement_range
{
    struct cache_key
    {
        point from;
        Optional<std::array<object_id, 2>> excluded_blocker_ids;
        Optional<u32> bbox_side;
        u32 radius, spacing, max_walk_dist;
        u64 collider_gen;
        bool operator==(const cache_key&) const;
    };

    // Returns the first of the (2n + 1)² cells around the cell of from that dist and passable then hold.
    // A negative max_dist marks reached cells with 0 in dist without computing distances.
    Vector2i compute_reachable_cells(world& w, Grid::Pass::Pool& pool, Grid::Object::Pool* objects, point from,
                                     std::array<object_id, 2> excluded_blocker_ids, int n, int max_dist);
    // Critters don't count as blockers when excluded_blocker_ids is empty.
    ArrayView<const point> reachable_lattice_points_impl(world& w, Grid::GridRegistry& pools, point from,
                                                         Optional<std::array<object_id, 2>> excluded_blocker_ids,
                                                         Optional<u32> bbox_side, u32 radius, u32 spacing,
                                                         u32 max_walk_dist);

    // The points the last call returned, for _key's arguments, while world::max_pass_gen(), or max_collider_gen()
    // when critters block, over the chunks it read returns _key->collider_gen. The others are scratch arrays.
    Array<point> cached_points;
    Array<u16> dist;
    Array<u8> passable;
    Array<u64> heap;
    Array<bool> entry_blocked;
    Array<u8> cell_labels; // 1 for a reached cell, else 0. trace_borders() sets cells on a border to 2 or 3.
    Optional<cache_key> _key;

public:
    movement_range();

    // todo not thread-safe, rebuilds stale grids and R-trees
    // Returns `from`, then for r = max_dist, 3/4 and 1/2 of it, points about 24 px apart along each border of the
    // area walkable from it within r px. Critters don't count as blockers, since they may move out of the way.
    ArrayView<const point> border(world& w, Grid::GridRegistry& pools, point from, Optional<u32> bbox_side,
                                  u32 max_dist);
    // Returns `from`, then the points `from` + (i, j)*spacing in the square `from` ± radius
    // that are walkable from it within max_walk_dist px without leaving the square.
    ArrayView<const point> reachable_lattice_points(world& w, Grid::GridRegistry& pools, point from,
                                                    std::array<object_id, 2> excluded_blocker_ids,
                                                    Optional<u32> bbox_side, u32 radius, u32 spacing,
                                                    u32 max_walk_dist = (u32)-1);
    // Returns the same points as reachable_lattice_points(), without counting critters as blockers, since they
    // may move out of the way.
    ArrayView<const point> reachable_lattice_points_without_critters(world& w, Grid::GridRegistry& pools,
                                                                     point from, Optional<u32> bbox_side,
                                                                     u32 radius, u32 spacing,
                                                                     u32 max_walk_dist = (u32)-1);
};

} // namespace floormat::Cover
