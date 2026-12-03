#include "object.hpp"
#include "tile-constants.hpp"
#include "world.hpp"
#include "scenery.hpp"
#include "critter.hpp"
#include "light.hpp"
#include "hole.hpp"
#include "rotation.inl"
#include "anim-atlas.hpp"
#include "search.hpp"
#include "log.hpp"
#include "compat/function-view.hpp"
#include "compat/exception.hpp"
#include "compat/limits.hpp"
#include "compat/non-const.hpp"
#include "compat/saturate-cast.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/nanosecond.inl"
#include <cr/Pair.h>
#include <cr/StructuredBindings.h>
#include <utility>

namespace floormat {

template class basic_bptr<object, non_atomic_refcount>;
template class basic_bptr<const object, non_atomic_refcount>;

namespace {

// Returns the box of bbox_size centred bbox_offset px from pt, in the coordinates of pt's chunk.
Range2D chunk_local_bbox(point pt, Vector2b bbox_offset, Vector2ub bbox_size)
{
    const auto center = Vector2(pt.coord().local())*TILE_SIZE2 + Vector2(pt.offset()) + Vector2(bbox_offset),
               min = center - Vector2(bbox_size/2), max = min + Vector2(bbox_size);
    return {min, max};
}

} // namespace

bool object_proto::operator==(const object_proto&) const = default;
bool object_proto::operator!=(const object_proto& o) const noexcept { return !operator==(o); }
object_proto::object_proto(const object_proto&) noexcept = default;
object_proto& object_proto::operator=(const object_proto&) noexcept = default;
object_proto::object_proto(object_proto&&) noexcept = default;
object_proto& object_proto::operator=(object_proto&&) noexcept = default;
object_proto::~object_proto() noexcept = default;
object_proto::object_proto() noexcept = default;
object_type object_proto::type_of() const noexcept { return type; }

object::object(object_id id, class chunk& c, const object_proto& proto, object_type type,
               enum scenery_type scenery_type) :
    id{id}, c{&c}, atlas{proto.atlas},
    offset{proto.offset}, bbox_offset{clamp_bbox_offset(proto.bbox_offset)},
    bbox_size{proto.bbox_size}, frame{proto.frame},
    delta{proto.delta}, r{proto.r}, pass{proto.pass},
    _type{type}, _scenery_type{scenery_type}
{
    fm_assert(id);
    fm_assert(atlas);
    fm_soft_assert(atlas->check_rotation(r));
    fm_soft_assert(frame < atlas->info().nframes);
    fm_assert(offset >= -half_tile<Vector2b> && offset < half_tile<Vector2b>);
}

object::~object() noexcept
{
    fm_debug_assert(id);
    if (c->is_teardown()) [[unlikely]]
        return;
#if 0
    if (chunk::bbox bb; c->_bbox_for_scenery(*this, bb))
        c->_remove_bbox_dynamic(bb);
#endif
    c->_world->erase_object(id, this);
    const_cast<object_id&>(id) = 0;
}

usize object::index() const
{
    return chunk().objects().index_of(*this, _index_hint);
}

usize object::index()
{
    const auto i = std::as_const(*this).index();
    _index_hint = (u32)i;
    return i;
}

bool object::can_rotate(global_coords coord, rotation new_r, rotation old_r,
                        Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size)
{
    const auto pred = Search::blocks_all_but(id);
    return can_rotate(coord, new_r, old_r, offset, bbox_offset, bbox_size, pred);
}

bool object::can_rotate(global_coords coord, rotation new_r, rotation old_r,
                        Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size, const Search::pred& p)
{
    // rotate() only rotates the sub-tile offset for non-dynamic objects; mirror that
    const auto [offset_, bbox_offset_] = !is_dynamic() ? rotate_offset(offset, bbox_offset, old_r, new_r)
                                                       : Pair<Vector2b, Vector2b>{offset, rotate_point(bbox_offset, old_r, new_r)};
    const auto bbox_size_ = rotate_size(bbox_size, old_r, new_r);
    return can_move_to({}, coord, offset_, bbox_offset_, bbox_size_, p);
}

bool object::can_rotate(rotation new_r)
{
    if (new_r == r)
        return true;

    return can_rotate(coord, new_r, r, offset, bbox_offset, bbox_size);
}

bool object::can_rotate(global_coords coord, rotation new_r, rotation old_r,
                        Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size) const
{
    const auto pred = Search::blocks_all_but(id);
    return can_rotate(coord, new_r, old_r, offset, bbox_offset, bbox_size, pred);
}

bool object::can_rotate(global_coords coord, rotation new_r, rotation old_r,
                        Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size, const Search::pred& p) const
{
    const auto [offset_, bbox_offset_] = !is_dynamic() ? rotate_offset(offset, bbox_offset, old_r, new_r)
                                                       : Pair<Vector2b, Vector2b>{offset, rotate_point(bbox_offset, old_r, new_r)};
    const auto bbox_size_ = rotate_size(bbox_size, old_r, new_r);
    return can_move_to({}, coord, offset_, bbox_offset_, bbox_size_, p);
}

bool object::can_rotate(rotation new_r) const
{
    if (new_r == r)
        return true;

    return can_rotate(coord, new_r, r, offset, bbox_offset, bbox_size);
}

void object::rotate(usize, rotation new_r)
{
    fm_assert(!world().is_thread_pool_running());
    fm_assert(atlas->check_rotation(new_r));
    const auto [offset_, bbox_offset_] = !is_dynamic() ? rotate_offset(offset, bbox_offset, r, new_r)
                                                       : Pair<Vector2b, Vector2b>{offset, rotate_point(bbox_offset, r, new_r)};
    auto bbox_size_ = rotate_size(bbox_size, r, new_r);
    set_bbox(offset_, bbox_offset_, bbox_size_, pass);
    if (r != new_r && !is_dynamic())
        c->mark_scenery_modified();

    const_cast<rotation&>(r) = new_r;
}

bool object::can_move_to(Vector2i delta, global_coords coord2, Vector2b offset,
                         Vector2b bbox_offset, Vector2ub bbox_size)
{
    const auto pred = Search::blocks_all_but(id);
    return can_move_to(delta, coord2, offset, bbox_offset, bbox_size, pred);
}

bool object::can_move_to(Vector2i delta, global_coords coord2, Vector2b offset,
                         Vector2b bbox_offset, Vector2ub bbox_size, const Search::pred& p)
{
    const auto pt = point::normalize_coords(coord2, offset, delta);
    const auto coord_ = pt.coord();

    if (coord_.z() != coord.z()) [[unlikely]]
        return false;
    if (pass == pass_mode::pass)
        return true;

    auto& w = *c->_world;
    auto& cʹ = coord_.chunk() == coord.chunk() ? *c : w[coord_.chunk3()];

    const auto bb = chunk_local_bbox(pt, bbox_offset, bbox_size);
    if (bb.min() == bb.max())
        return true;
    return Search::is_passable_(&cʹ, w.neighbors(coord_.chunk3()), bb.min(), bb.max(), p);
}

bool object::can_move_to(Vector2i delta)
{
    return can_move_to(delta, coord, offset, bbox_offset, bbox_size);
}

bool object::can_move_to(Vector2i delta, global_coords coord2, Vector2b offset,
                         Vector2b bbox_offset, Vector2ub bbox_size) const
{
    const auto pred = Search::blocks_all_but(id);
    return can_move_to(delta, coord2, offset, bbox_offset, bbox_size, pred);
}

bool object::can_move_to(Vector2i delta, global_coords coord2, Vector2b offset,
                         Vector2b bbox_offset, Vector2ub bbox_size, const Search::pred& p) const
{
    const auto pt = point::normalize_coords(coord2, offset, delta);
    const auto coord_ = pt.coord();

    if (coord_.z() != coord.z()) [[unlikely]]
        return false;
    if (pass == pass_mode::pass)
        return true;

    const auto& w = world();
    const auto* cʹ = coord_.chunk() == coord.chunk() ? &chunk() : w.at(coord_.chunk3());

    const auto bb = chunk_local_bbox(pt, bbox_offset, bbox_size);
    if (bb.min() == bb.max())
        return true;
    return Search::is_passable_(cʹ, w.neighbors(coord_.chunk3()), bb.min(), bb.max(), p);
}

bool object::can_move_to(Vector2i delta) const
{
    return can_move_to(delta, coord, offset, bbox_offset, bbox_size);
}

void object::teleport_to(usize& i, point pt, rotation new_r)
{
    teleport_to(i, pt.coord(), pt.offset(), new_r);
}

void object::teleport_to(usize& i, global_coords coord_, Vector2b offset_, rotation new_r)
{
    if (new_r == rotation_COUNT)
        new_r = r;
    else if (!atlas->check_rotation(new_r))
    {
        const auto& info = atlas->info();
        const auto *obj = info.object_name.data(), *anim = info.anim_name.data();
        fm_abort("wrong rotation %d for %s/%s!", (int)new_r, obj, anim);
    }

    const auto eʹ = c->objects().ptr(*this, i);

    if (coord_ == coord && offset_ == offset && new_r == r)
        return;
    fm_assert(!world().is_thread_pool_running());

    const bool dyn = is_dynamic(), upd_pass = updates_passability(), upd_walls = updates_walls();

    chunk::bbox bb0, bb1;
    // rotate_point(v, r, r) is clamp_bbox_offset(v), and bbox_offset is stored clamped.
    const bool turned = new_r != r;
    const auto bb_offset = turned ? rotate_point(bbox_offset, r, new_r) : bbox_offset;
    const auto bb_size   = turned ? rotate_size(bbox_size, r, new_r) : bbox_size;
    bool b0 = c->_bbox_for_scenery(*this, bb0),
         b1 = c->_bbox_for_scenery(*this, coord_.local(), offset_, bb_offset, bb_size, bb1);

    if (coord_.chunk3() == coord.chunk3())
    {
        c->_replace_bbox_(eʹ, bb0, bb1, b0, b1, upd_pass);
        non_const(coord) = coord_;
        set_bbox_(offset_, bb_offset, bb_size, pass);
        non_const(r) = new_r;
        if (!dyn)
        {
            c->mark_scenery_modified();
            if (upd_walls)
                c->mark_walls_modified();
        }
        else if (Search::is_dynamic_object(*this))
            c->mark_objects_modified();
    }
    else
    {
        auto& w = *c->_world;
        c->remove_object(*this, i);
        auto& c2 = w[coord_.chunk3()];
        c = &c2;
        non_const(coord) = coord_;
        non_const(r) = new_r;
        set_bbox_(offset_, bb_offset, bb_size, pass);
        i = c2.add_objectʹ(eʹ);
    }
}

bool object::move_to(usize& i, Vector2i delta, rotation new_r)
{
    if (!can_rotate(new_r))
        return false;
    teleport_to(i, point::normalize_coords(coord, offset, delta), new_r);
    return true;
}

bool object::move_to(Magnum::Vector2i delta)
{
    auto i = index();
    return move_to(i, delta, r);
}

Ns object::fraction_to_ns(u32 fraction)
{
    constexpr auto max = u64{limits<u32>::max};
    static_assert(Ns{max} * Second.stamp != Ns{}); // check for overflow
    return u64{fraction} * Second / max;
}

u32 object::ns_to_delta(const Ns& time)
{
    return saturate_cast<u32>(time.stamp);
}

Ns object::alloc_ticks(const Ns& dt, u32 delta, Ns frame, float speed)
{
    fm_assert(frame.stamp > 0);
    if (speed <= 0) [[unlikely]]
        return Ns{};
    constexpr auto max_from_dt = double(u64{1} << 53);
    auto from_dt = double(dt.stamp) * double(speed);
    if (from_dt > max_from_dt) [[unlikely]]
    {
        if (is_log_verbose())
            fm_warn_once("alloc_ticks: dt * speed over 2^53 ns, clamped");
        from_dt = max_from_dt;
    }
    auto ticks = Ns(u64(from_dt)) + Ns{delta};
    if (ticks.stamp >> 12 >= frame.stamp) [[unlikely]]
    {
        if (is_log_verbose())
            fm_warn_once("alloc_ticks: %llu ns reach 4096 frames of %llu ns, clamped",
                         (unsigned long long)ticks.stamp, (unsigned long long)frame.stamp);
        ticks = Ns{(frame.stamp << 12) - 1};
    }
    return ticks;
}

Ns object::frame_duration(u32 hz)
{
    // Above alloc_ticks()'s 2^53 + 2^32 - 1 ns.
    constexpr auto never = Ns{u64{1} << 54};
    return hz ? Math::max(Second / hz, Ns{1u}) : never;
}

u32 object::alloc_frame_time(const Ns& dt, u32& delta, Ns frame, float speed)
{
    const auto ticks = alloc_ticks(dt, delta, frame, speed);
    const auto nframes = (u32)(ticks / frame);
    delta = ns_to_delta(Ns{ticks % frame});
    return nframes;
}

void object::set_bbox_(Vector2b offset_, Vector2b bb_offset, Vector2ub bb_size, pass_mode pass_)
{
    fm_assert(offset_ >= -half_tile<Vector2b> && offset_ < half_tile<Vector2b>);
    fm_debug3_assert(bb_offset == clamp_bbox_offset(bb_offset));
    non_const(offset)      = offset_;
    non_const(bbox_offset) = bb_offset;
    non_const(bbox_size)   = bb_size;
    non_const(pass)        = pass_;
}

object::operator object_proto() const
{
    object_proto ret;
    ret.atlas = atlas;
    ret.offset = offset;
    ret.bbox_offset = bbox_offset;
    ret.bbox_size = bbox_size;
    ret.delta = delta;
    ret.frame = frame;
    ret.type = type();
    ret.r = r;
    ret.pass = pass;
    return ret;
}

void object::set_bbox(Vector2b offset_, Vector2b bb_offset_, Vector2ub bb_size_, pass_mode pass_)
{
    const bool pass_changed = pass_ != pass;

    bb_offset_ = clamp_bbox_offset(bb_offset_);

    if (offset_ == offset && bb_offset_ == bbox_offset && bb_size_ == bbox_size && !pass_changed)
        return;
    fm_assert(!world().is_thread_pool_running());

    const bool dyn = is_dynamic();
    const bool upd_pass = updates_passability();
    const bool upd_walls = updates_walls();

    chunk::bbox bb0, bb;
    const bool b0 = c->_bbox_for_scenery(*this, bb0);
    set_bbox_(offset_, bb_offset_, bb_size_, pass_);
    const bool b = c->_bbox_for_scenery(*this, bb);
    if (upd_pass)
        mark_modified_with_neighbors();
    else if (Search::is_dynamic_object(*this))
    {
        c->mark_objects_modified();
        c->_replace_bbox_dynamic(bb0, bb, b0, b);
    }
    else if (!is_virtual())
        c->mark_passability_modified();
    if (!c->are_walls_modified() && upd_walls)
        c->mark_walls_modified();
    if (!dyn && !is_virtual())
        c->mark_scenery_modified();
}

void object::set_bbox_in_place(Vector2b offset_, Vector2b bb_offset_, Vector2ub bb_size_, pass_mode pass_)
{
    fm_assert(_type == object_type::scenery);
    bb_offset_ = clamp_bbox_offset(bb_offset_);
    if (offset_ != offset || bb_offset_ != bbox_offset || bb_size_ != bbox_size || pass_ != pass)
    {
        fm_assert(!world().is_thread_pool_running());
        chunk::bbox bb0, bb;
        const bool b0 = c->_bbox_for_scenery(*this, bb0);
        set_bbox_(offset_, bb_offset_, bb_size_, pass_);
        const bool b = c->_bbox_for_scenery(*this, bb);
        if (b0 || b)
            c->_replace_bbox_static_in_place(bb0, bb, b0, b);
        if (!is_dynamic())
            c->mark_scenery_modified();
    }
}

const class chunk& object::chunk() const { return *c; }
const class world& object::world() const { return c->world(); }
class chunk& object::chunk() { return *c; }
class world& object::world() { return c->world(); }
bool object::is_virtual() const { return _type == object_type::light || _type == object_type::hole; }
point object::position() const
{
    // asserted by both writers: the constructor and set_bbox_()
    const auto off = offset;
    const int x = off.x(), y = off.y();
    [[assume(x >= -half_tile<int> && x < half_tile<int> && y >= -half_tile<int> && y < half_tile<int>)]];
    return {coord, off};
}
object_type object::type() const noexcept { return _type; }
object_type object::type_of() const noexcept { return _type; }

bool object::is_dynamic() const
{
    switch (_type)
    {
    case object_type::critter:
    case object_type::scenery:
        return atlas->info().fps > 0;
    case object_type::light:
    case object_type::hole:
        return true;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d", (int)_type);
}

bool object::updates_walls() const { return _type == object_type::hole; }

void object::update(const bptr<object>& self, usize& i, const Ns& dt)
{
    switch (_type)
    {
    case object_type::critter:
        static_cast<critter&>(*this).update(self, i, dt);
        return;
    case object_type::scenery:
        switch (_scenery_type)
        {
        case scenery_type::generic:
            static_cast<generic_scenery&>(*this).update(self, i, dt);
            return;
        case scenery_type::door:
            static_cast<door_scenery&>(*this).update(self, i, dt);
            return;
        case scenery_type::none:
        case scenery_type::COUNT:
            break;
        }
        break;
    case object_type::light:
        static_cast<light&>(*this).update(self, i, dt);
        return;
    case object_type::hole:
        static_cast<hole&>(*this).update(self, i, dt);
        return;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d/%d", (int)_type, (int)_scenery_type);
}

bool object::can_activate(usize i) const
{
    switch (_type)
    {
    case object_type::scenery:
        switch (_scenery_type)
        {
        case scenery_type::generic:
            return static_cast<const generic_scenery&>(*this).can_activate(i);
        case scenery_type::door:
            return static_cast<const door_scenery&>(*this).can_activate(i);
        case scenery_type::none:
        case scenery_type::COUNT:
            break;
        }
        break;
    case object_type::critter:
    case object_type::light:
    case object_type::hole:
        return false;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d/%d", (int)_type, (int)_scenery_type);
}

bool object::activate(usize i)
{
    switch (_type)
    {
    case object_type::scenery:
        switch (_scenery_type)
        {
        case scenery_type::generic:
            return static_cast<generic_scenery&>(*this).activate(i);
        case scenery_type::door:
            return static_cast<door_scenery&>(*this).activate(i);
        case scenery_type::none:
        case scenery_type::COUNT:
            break;
        }
        break;
    case object_type::critter:
    case object_type::light:
    case object_type::hole:
        return false;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d/%d", (int)_type, (int)_scenery_type);
}

void object::mark_modified_with_neighbors()
{
    switch (_type)
    {
    case object_type::hole:
        static_cast<hole&>(*this).mark_modified_with_neighbors();
        return;
    case object_type::critter:
    case object_type::scenery:
    case object_type::light:
        return;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d", (int)_type);
}

void object::init_script(const bptr<object>& ptr)
{
    switch (_type)
    {
    case object_type::critter:
        static_cast<critter&>(*this).init_script(ptr);
        return;
    case object_type::scenery:
    case object_type::light:
    case object_type::hole:
        return;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d", (int)_type);
}

void object::destroy_script_pre(const bptr<object>& ptr, script_destroy_reason r)
{
    switch (_type)
    {
    case object_type::critter:
        static_cast<critter&>(*this).destroy_script_pre(ptr, r);
        return;
    case object_type::scenery:
    case object_type::light:
    case object_type::hole:
        return;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d", (int)_type);
}

void object::destroy_script_post()
{
    switch (_type)
    {
    case object_type::critter:
        static_cast<critter&>(*this).destroy_script_post();
        return;
    case object_type::scenery:
    case object_type::light:
    case object_type::hole:
        return;
    case object_type::none:
    case object_type::COUNT:
        break;
    }
    fm_abort("invalid object type %d", (int)_type);
}

void object::check_script_update_1(script_lifecycle state)
{
    switch (state)
    {
    case script_lifecycle::no_init:
        //return; // for tests?
    case script_lifecycle::COUNT:
    case script_lifecycle::destroying:
    case script_lifecycle::initializing:
    case script_lifecycle::torn_down:
        break;
    case script_lifecycle::created:
        return;
    }
    fm_abort("bad script state %d in update() #1", (int)state);
}

bool object::check_script_update_2(script_lifecycle state)
{
    switch (state)
    {
    case script_lifecycle::no_init:
        // bad = false; break; // for tests?
    case script_lifecycle::COUNT:
    case script_lifecycle::destroying:
    case script_lifecycle::initializing:
        break;
    case script_lifecycle::torn_down:
        return true;
    case script_lifecycle::created:
        return false;
    }
    fm_abort("bad script state %d in update() #2", (int)state);
}

} // namespace floormat
