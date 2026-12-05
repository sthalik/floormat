#include "chunk.hpp"
#include "object-storage.inl"
#include "ground-atlas.hpp"
#include "object.hpp"
#include "world.hpp"
#include "pass-through.hpp"
#include "search.hpp"
#include "spatial-index.hpp"
#include "rect-intersects.hpp"
#include "hole.hpp"
#include "hole-cut.hpp"
#include "rotation.inl"
#include "tile-bbox.hpp"
#include "wall-atlas.hpp"
#include "grid.hpp"
#include "compat/function-view.hpp"
#include "compat/constantly.hpp"
#include "compat/zip.hpp"
#include <bit>
#include <utility>
#include <cr/GrowableArray.h>
#include <cr/StructuredBindings.h>
#include <cr/Optional.h>
#include <cr/Pair.h>
#include <mg/Range.h>

namespace floormat {

bool collision_data::operator==(const collision_data&) const noexcept = default;
bool chunk::bbox::operator==(const floormat::chunk::bbox& other) const noexcept = default;
Chunk_RTree* chunk::rtree() noexcept { ensure_passability(); return &*_rtree; }
Chunk_RTree* chunk::hole_rtree() noexcept { ensure_passability(); return &*_hole_rtree; }
world& chunk::world() noexcept { return *_world; }
const class world& chunk::world() const noexcept { return *_world; }

const chunk::RTree* chunk::rtree() const noexcept
{
    fm_assert(!is_passability_modified());
    return _rtree.get();
}

const chunk::RTree* chunk::hole_rtree() const noexcept
{
    fm_assert(!is_passability_modified());
    return _hole_rtree.get();
}

namespace {

constexpr collision_data make_id_(collision_type type, pass_mode p, object_id id)
{
    fm_debug_assert(id < object_id{1} << collision_data_BITS);
    return collision_data { (object_id)type, (object_id)p, id };
}

constexpr object_id make_id(collision_type type, pass_mode p, object_id id)
{
    return std::bit_cast<object_id>(make_id_(type, p, id));
}

template<bool IsNeighbor>
bool add_holes_from_chunk(Chunk_RTree& rtree, chunk& c, Vector2b chunk_offset)
{
    bool has_holes = false;
    constexpr auto bounds = chunk_collision_bounds<Range2Di>;
    for (const struct hole& e : c.objects().list<struct hole>())
    {
        if (!e.flags.enabled)
            continue;
        if (Vector2ui{e.bbox_size}.product() == 0)
            continue;
        auto center = Vector2i(e.offset) + Vector2i(e.bbox_offset) + Vector2i(e.coord.local()) * iTILE_SIZE2;
        if constexpr(IsNeighbor)
        {
            const auto off = Vector2i(chunk_offset)*chunk_size<Vector2i>;
            center += off;
        }
        const auto min = center - Vector2i(e.bbox_size/2), max = min + Vector2i(e.bbox_size);
        if constexpr(IsNeighbor)
            if (!rect_intersects(min, max, bounds.min(), bounds.max())) [[likely]]
                continue;
        fm_assert((max > min).all());
        rtree.Insert({Vector2s{min}, Vector2s{max}}, make_id(collision_type::none, e.pass, e.id));
        has_holes = true;
    }
    return has_holes;
}

// raycast-loop.cpp's integer query finds every rect a float query would only while corners
// are whole numbers. Magnum's float == is fuzzy.
[[maybe_unused]] bool has_integer_corners(Range2D r)
{
    for (auto x : { r.min().x(), r.min().y(), r.max().x(), r.max().y() })
        if (x != Math::floor(x))
            return false;
    return true;
}

// The covered part recurses with a threshold above the hole's, so the recursion ends.
void filter_bbox_through_holes(Chunk_RTree& rtree, const Chunk_RTree& holes, object_id id, Range2D bbox,
                               pass_mode min_pass, bool has_holes)
{
    fm_assert((bbox.max() > bbox.min()).all());
    fm_debug3_assert(has_integer_corners(bbox));
    if (!has_holes || min_pass > pass_mode::pass)
        return rtree.Insert(Chunk_RTree::Rect{bbox}, id);
    const auto x = std::bit_cast<collision_data>(id);
start:
    fm_assert((bbox.max() > bbox.min()).all());
    fm_debug3_assert(has_integer_corners(bbox));

    auto found = chunk::find_hole_in_bbox(holes, bbox, min_pass);

    if (!found) [[likely]]
        rtree.Insert(Chunk_RTree::Rect{bbox}, id);
    else
    {
        const auto [hole, hole_pass] = *found;
        auto res = CutResult<float>::cut(bbox, hole);
        if (!res.found())
        {
            rtree.Insert(Chunk_RTree::Rect{bbox}, id);
            return;
        }
        if (hole_pass != pass_mode::pass)
        {
            auto xʹ = x;
            xʹ.pass = (u64)hole_pass;
            filter_bbox_through_holes(rtree, holes, std::bit_cast<object_id>(xʹ), Math::intersect(bbox, hole),
                                      pass_mode((unsigned)hole_pass + 1), has_holes);
        }
        if (res.size == 1)
        {
            bbox = res.array[0];
            goto start;
        }
        else
        {
            for (auto i = 0u; i < res.size; i++)
                filter_bbox_through_holes(rtree, holes, id, res.array[i], min_pass, has_holes);
        }
    }
}

} // namespace

Optional<Pair<Range2D, pass_mode>> chunk::find_hole_in_bbox(const Chunk_RTree& rtree, Range2D bbox, pass_mode min_pass)
{
    Optional<Pair<Range2D, pass_mode>> ret;
    rtree.Search<cmp::less<>>(bbox.min().data(), bbox.max().data(), [&](u64 data, const Chunk_RTree::Rect& r) {
        auto x = std::bit_cast<collision_data>(data);
        if (x.pass >= (u64)min_pass /*&& x.type == (u64)collision_type::none*/)
        {
            ret = {InPlaceInit, Range2D{r}, pass_mode(x.pass)};
            return false;
        }
        return true;
    });
    return ret;
}
void chunk::get_all_holes_in_bbox(const hole_callback& fn, chunk& c, Vector2 bb_min, Vector2 bb_max,
                                  pass_through_mask mask)
{
    const auto& rtree = *c.hole_rtree();
    rtree.Search<cmp::less<>>(bb_min.data(), bb_max.data(), [&](u64 data, const Chunk_RTree::Rect& r) {
        auto x = std::bit_cast<collision_data>(data);
        if (can_pass_through_mask(mask, pass_mode(x.pass)) /*&& x.type == (u64)collision_type::none*/)
        {
            auto obj = c.world().find_object<struct hole>(x.id);
            fm_assert(obj);
            int zmaxʹ = (int)obj->z_offset + (int)obj->height;
            auto zmax = (u8)Math::clamp(zmaxʹ, 0, tile_size_z);
            fn({Vector2{r.min()}, Vector2{r.max()}}, {obj->z_offset, zmax});
        }
        return true;
    });
}

void chunk::ensure_passability() noexcept
{
    fm_assert(_objects._sorted); // not strictly necessary

    if (_pass_modified) [[unlikely]]
        _rebuild_spatial_indexes();
}

// Inlined into ensure_passability(), this function's register saves would run on every call.
[[fm_noinline]]
void chunk::_rebuild_spatial_indexes() noexcept
{
    fm_assert(!_world->is_thread_pool_running() || _world->running_job_kind() == job_kind::rebuild_rtrees);
    _pass_modified = false;

    _rtree->RemoveAll();
    _hole_rtree->RemoveAll();

    //Debug{} << ".. reset passability" << _coord;

    bool has_holes = false;
    auto& rtree = *_rtree;
    auto& holes = *_hole_rtree;
    {
        has_holes |= add_holes_from_chunk<false>(holes, *this, {});
        const auto nbs = _world->neighbors(_coord);
        for (auto [nb, off] : zip(nbs, world::neighbor_offsets))
            if (nb)
                has_holes |= add_holes_from_chunk<true>(holes, *nb, off);
    }

    for (auto i = 0u; i < TILE_COUNT; i++)
    {
        if (const auto* atlas = ground_atlas_at(i))
        {
            auto pass = atlas->pass_mode();
            if (pass == pass_mode::pass) [[likely]]
                continue;
            auto id = make_id(collision_type::geometry, pass, i+1);
            filter_bbox_through_holes(rtree, holes, id, whole_tile(i), pass_mode((unsigned)pass + 1), has_holes);
        }
    }
    for (auto i = 0u; i < TILE_COUNT; i++)
    {
        const auto tile = std::as_const(*this)[i];
        if (const auto* atlas = tile.wall_north_atlas())
        {
            auto depth = (float)atlas->info().depth;
            auto pass = atlas->info().passability;
            auto id = make_id(collision_type::geometry, pass, TILE_COUNT+i+1);
            auto min_pass = pass_mode((unsigned)pass + 1);
            filter_bbox_through_holes(rtree, holes, id, wall_north(i, depth), min_pass, has_holes);

            if (const auto* west = tile.wall_west_atlas())
                filter_bbox_through_holes(rtree, holes, id, wall_pillar(i, (float)west->info().depth, depth),
                                          min_pass, has_holes);
        }
        if (const auto* atlas = tile.wall_west_atlas())
        {
            auto depth = (float)atlas->info().depth;
            auto pass = atlas->info().passability;
            auto id = make_id(collision_type::geometry, pass, TILE_COUNT*2+i+1);
            auto min_pass = pass_mode((unsigned)pass + 1);
            filter_bbox_through_holes(rtree, holes, id, wall_west(i, depth), min_pass, has_holes);
        }
    }
    for (const bptr<object>& eʹ : objects())
    {
        auto& e = *eʹ;
        if (e.is_virtual())
            continue;
        if (e.updates_passability())
            continue;
        if (Vector2ui{e.bbox_size}.product() == 0)
            continue;
        bbox bb;
        if (_bbox_for_scenery(e, bb))
        {
            // a hole of equal mode cuts scenery too, so the editor can't pick a pass scenery under a pass hole
            if (!Search::is_dynamic_object(e))
                filter_bbox_through_holes(rtree, holes, std::bit_cast<object_id>(bb.data),
                                          Math::Range2D<float>{bb.pos}, e.pass, has_holes);
            else
                _add_bbox_dynamic(bb);
        }
    }
    fm_assert(!_pass_modified);
}

u64 chunk::pass_gen() const noexcept { return _pass_gen; }
u64 chunk::objects_gen() const noexcept { return _objects_gen; }

bool chunk::_bbox_for_scenery(const object& s, local_coords local, Vector2b offset,
                              Vector2b bbox_offset, Vector2ub bbox_size, bbox& value) noexcept
{
    auto [start, end] = scenery_tile(local, offset, bbox_offset, bbox_size);
    auto id = make_id_(collision_type::object, s.pass, s.id);
    value = { .data = id, .pos = { start, end } };
    return Vector2ui(bbox_size).product() > 0;
}

bool chunk::_bbox_for_scenery(const object& s, bbox& value) noexcept
{
    return _bbox_for_scenery(s, s.coord.local(), s.offset, s.bbox_offset, s.bbox_size, value);
}

void chunk::_remove_bbox_static(const bptr<object>& e)
{
    if (e->updates_passability())
        e->mark_modified_with_neighbors();
    // A rebuild would read _objects, which still holds e.
    else if (_pass_modified)
        mark_passability_modified();
    else if (bbox x; _bbox_for_scenery(*e, x))
        _replace_bbox_static_in_place(x, x, true, false);
}

void chunk::_add_bbox_static(const bptr<object>& e)
{
    if (e->updates_passability())
        e->mark_modified_with_neighbors();
    // A rebuild would read _objects, which doesn't hold e yet.
    else if (_pass_modified)
        mark_passability_modified();
    else if (bbox x; _bbox_for_scenery(*e, x))
        _replace_bbox_static_in_place(x, x, false, true);
}

void chunk::_rtree_remove(RTree& t, const bbox& x)
{
    t.Remove(RTree::Rect{x.pos}, std::bit_cast<object_id>(x.data));
}

void chunk::_rtree_insert(RTree& t, const bbox& x)
{
    fm_assert((x.pos.max() > x.pos.min()).all());
    t.Insert(RTree::Rect{x.pos}, std::bit_cast<object_id>(x.data));
}

void chunk::_rtree_move(RTree& t, const bbox& x0, const bbox& x1)
{
    fm_assert((x1.pos.max() > x1.pos.min()).all());
    const auto rect0 = RTree::Rect{x0.pos}, rect1 = RTree::Rect{x1.pos};
    const auto id0 = std::bit_cast<object_id>(x0.data), id1 = std::bit_cast<object_id>(x1.data);
    if (!t.Move(rect0, id0, rect1, id1))
        t.Insert(rect1, id1);
}

void chunk::_remove_bbox_dynamic(const bbox& x)
{
    fm_assert(!_world->is_thread_pool_running());
    _rtree_remove(*_rtree, x);
    //Debug{} << "bbox <<< dynamic" << x.data.pass << x.data.data << x.start << x.end << _rtree->Count();
}

void chunk::_add_bbox_dynamic(const bbox& x)
{
    fm_assert(!_world->is_thread_pool_running() || _world->running_job_kind() == job_kind::rebuild_rtrees);
    _rtree_insert(*_rtree, x);
    //Debug{} << "bbox >>> dynamic" << x.data.pass << x.data.data << x.start << x.end << _rtree->Count();
}

void chunk::_replace_bbox_dynamic(const bbox& x0, const bbox& x, bool b0, bool b)
{
    // While _pass_modified is set, the next rtree() call rebuilds the index.
    if (!_pass_modified)
    {
        if (b0 && b && x0 != x)
        {
            fm_assert(!_world->is_thread_pool_running());
            _rtree_move(*_rtree, x0, x);
        }
        else if (b0 && !b)
            _remove_bbox_dynamic(x0);
        else if (!b0 && b)
            _add_bbox_dynamic(x);
    }
}

void chunk::_replace_bbox_static(const bptr<object>& e, const bbox& x0, const bbox& x, bool b0, bool b)
{
    if (b0 != b || b && x0 != x)
    {
        if (e->updates_passability())
            e->mark_modified_with_neighbors();
        else
            _replace_bbox_static_in_place(x0, x, b0, b);
    }
}

void chunk::_replace_bbox_static_in_place(const bbox& x0, const bbox& x, bool b0, bool b)
{
    fm_assert(!_world->is_thread_pool_running());
    fm_debug_assert(b0 || b);
    // rtree() asserts that the objects are sorted.
    if (!_objects._sorted) [[unlikely]]
        mark_passability_modified();
    else
    {
        _pass_gen_without_marking_grids = _world->next_pass_gen();

        auto& entries = _world->_rtree_entries_of_changed_object;
        arrayClear(entries);
        const auto type = x.data.type, id = x.data.id;
        // A hole cuts the collider into pieces within its rect, each with the collider's type and id.
        const auto append_entries_within = [&](const RTree& t, const Range2Di& r) {
            t.Search(r.min(), r.max(), [&](object_id data, const RTree::Rect& rect) {
                const auto e = std::bit_cast<collision_data>(data);
                if (e.type == type && e.id == id)
                    arrayAppend(entries, Grid::detail::rtree_entry{Range2Di{rect}, data});
                return true;
            });
        };
        if (b0)
            append_entries_within(*_rtree, x0.pos);
        const auto num_old_entries = (u32)entries.size();
        if (!_pass_modified)
        {
            for (auto i = 0u; i < num_old_entries; i++)
                _rtree->Remove(RTree::Rect{entries[i].rect}, entries[i].data);
            if (b)
            {
                auto min_pass = pass_mode(x.data.pass);
                if (type == (u64)collision_type::geometry)
                    min_pass = pass_mode((unsigned)min_pass + 1);
                filter_bbox_through_holes(*_rtree, *_hole_rtree, std::bit_cast<object_id>(x.data),
                                          Range2D{x.pos}, min_pass, _hole_rtree->Count() != 0);
            }
        }
        if (b)
            append_entries_within(*rtree(), x.pos);
        Grid::detail::update_grids_in_place(*_world, _coord, entries.prefix(num_old_entries),
                                            entries.exceptPrefix(num_old_entries));
    }
}

void chunk::set_ground(u32 i, const tile_image_proto& img)
{
    fm_debug_assert(i < TILE_COUNT);
    const auto* atlas0 = ground_atlas_at(i);
    const auto pass0 = atlas0 ? atlas0->pass_mode() : pass_mode::pass;
    const auto pass = img.atlas ? img.atlas->pass_mode() : pass_mode::pass;
    ensure_alloc_ground();
    _ground->atlases[i] = img.atlas;
    _ground->variants[i] = img.variant;
    _ground_modified = true;
    _maybe_empty = true;
    if (pass0 != pass)
    {
        // _replace_bbox_static_in_place() rebuilds a marked chunk's R-tree first, so setting walls between
        // ground changes would rebuild it once per tile.
        if (_pass_modified)
            mark_passability_modified();
        else
        {
            const auto [min, max] = whole_tile(i);
            const auto tile = Range2Di{Vector2i{min}, Vector2i{max}};
            const auto x0 = bbox{make_id_(collision_type::geometry, pass0, i+1), tile};
            const auto x = bbox{make_id_(collision_type::geometry, pass, i+1), tile};
            _replace_bbox_static_in_place(x0, x, pass0 != pass_mode::pass, pass != pass_mode::pass);
        }
    }
}

void chunk::set_ground(local_coords pos, const tile_image_proto& img) { set_ground(pos.to_index(), img); }

void chunk::_replace_bbox_(const bptr<object>& e, const bbox& x0, const bbox& x, bool b0, bool b, bool upd)
{
    if (Search::is_dynamic_object(*e))
        _replace_bbox_dynamic(x0, x, b0, b);
    else if (!e->is_virtual() || upd)
        _replace_bbox_static(e, x0, x, b0, b);
}

bool chunk::can_place_object(const object_proto& proto, local_coords pos)
{
    return can_place_object(*_world, _coord, proto, pos);
}

bool chunk::can_place_object(class world& w, chunk_coords_ coord, const object_proto& proto, local_coords pos)
{
    fm_assert(proto.pass < pass_mode::COUNT);
    switch (proto.pass)
    {
    case pass_mode::COUNT: std::unreachable();
    case pass_mode::blocked:
    case pass_mode::see_through:
    case pass_mode::shoot_through:
        break;
    case pass_mode::pass:
        return true;
    }

    const auto bbox_size = Vector2(proto.bbox_size);
    const auto center = Vector2(pos)*TILE_SIZE2 + Vector2(proto.offset) + Vector2(clamp_bbox_offset(proto.bbox_offset));
    const auto min = center - Vector2(proto.bbox_size/2), max = min + bbox_size;
    const auto pred = constantly(path_search_continue::blocked);
    const auto neighbors = w.neighbors(coord);
    if (auto* c = w.at(coord))
        return Search::is_passable_(c, neighbors, min, max, pred);
    return Search::is_passable_neighbors_(neighbors, min, max, pred);
}

} // namespace floormat
