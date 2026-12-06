#include "hole.hpp"
#include "tile-defs.hpp"
#include "tile-bbox.hpp"
#include "rect-intersects.hpp"
#include "chunk.hpp"
#include "world.hpp"
#include "loader/loader.hpp"
#include "loader/vobj-cell.hpp"
#include "compat/non-const.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/zip.hpp"
#include <cr/StructuredBindings.h>
#include <mg/Range.h>

namespace floormat {

template class basic_bptr<hole, non_atomic_refcount>;
template class basic_bptr<const hole, non_atomic_refcount>;

hole_proto::~hole_proto() noexcept = default;
hole_proto::hole_proto(const hole_proto&) = default;
hole_proto& hole_proto::operator=(const hole_proto&) = default;
hole_proto::hole_proto(hole_proto&&) noexcept = default;
hole_proto& hole_proto::operator=(hole_proto&&) noexcept = default;
bool hole_proto::Flags::operator==(const struct Flags&) const noexcept = default;

bool hole_proto::operator==(const object_proto& oʹ) const
{
    if (type != oʹ.type)
        return false;

    if (!object_proto::operator==(oʹ))
        return false;

    const auto& o = static_cast<const hole_proto&>(oʹ);
    return height == o.height && z_offset == o.z_offset && flags == o.flags;
}

hole_proto::hole_proto()
{
    atlas = loader.vobj("hole"_s).atlas;
    pass = pass_mode::pass;
    type = object_type::hole;
}

hole_proto::hole_proto(object_proto base) : object_proto{move(base)} {}

hole::hole(object_id id, floormat::chunk& c, const hole_proto& proto):
    object{id, c, proto, object_type_<hole>::value, scenery_type::none}, height{proto.height}, z_offset{proto.z_offset}, flags{proto.flags}
{
}

hole::~hole() noexcept
{
    if (c->is_teardown()) [[unlikely]]
        return;
}

void hole::update(const bptr<object>&, usize&, const Ns&) {}

hole::operator hole_proto() const
{
    hole_proto ret{object_proto(*this)};
    ret.height = height;
    ret.z_offset = z_offset;
    ret.flags = flags;
    return ret;
}

void hole::mark_modified_with_neighbors()
{
    const auto [min, max] = scenery_tile(coord.local(), offset, bbox_offset, bbox_size);
    mark_modified_with_neighbors(Range2Di{min, max});
}

namespace {

void mark_neighbors(chunk& c, Range2Di rect, Range2Di old_rect, void (chunk::*mark_neighbor)() noexcept)
{
    constexpr auto bounds = chunk_collision_bounds<Range2Di>;
    const auto neighbors = c.world().neighbors(c.coord());
    for (auto [nb, off] : zip(neighbors, world::neighbor_offsets))
    {
        // add_holes_from_chunk() adds the hole to nb's hole_rtree() only when this holds. A rect failing it
        // overlaps none of nb's colliders, as long as they lie inside chunk_collision_bounds.
        const auto neighbor_origin = Vector2i(off) * chunk_size<Vector2i>;
        if (nb && (rect_intersects(rect.min() - neighbor_origin, rect.max() - neighbor_origin,
                                   bounds.min(), bounds.max()) ||
                   rect_intersects(old_rect.min() - neighbor_origin, old_rect.max() - neighbor_origin,
                                   bounds.min(), bounds.max())))
            (nb->*mark_neighbor)();
    }
}

} // namespace

void hole::mark_modified_with_neighbors(Range2Di old_rect)
{
    //c->mark_ground_modified(); // todo!
    const auto [min, max] = scenery_tile(coord.local(), offset, bbox_offset, bbox_size);
    mark_neighbors(*c, Range2Di{min, max}, old_rect, &chunk::mark_modified_by_neighbor);
    c->mark_walls_modified();
}

void hole::mark_wall_mesh_modified_with_neighbors()
{
    const auto [min, max] = scenery_tile(coord.local(), offset, bbox_offset, bbox_size);
    mark_neighbors(*c, Range2Di{min, max}, Range2Di{min, max}, &chunk::mark_wall_mesh_modified);
    c->mark_wall_mesh_modified();
}

i32 hole::depth_offset() const
{
    return tile_size_xy * 4;
}

void hole::set_height(u8 heightʹ)
{
    if (height != heightʹ)
    {
        non_const(height) = heightʹ;
        mark_wall_mesh_modified_with_neighbors();
    }
}

void hole::set_z_offset(u8 z)
{
    if (z_offset != z)
    {
        non_const(z_offset) = z;
        mark_wall_mesh_modified_with_neighbors();
    }
}

void hole::set_enabled(bool value)
{
    if (flags.enabled != value)
    {
        non_const(flags).enabled = value;
        mark_modified_with_neighbors();
    }
}

} // namespace floormat
