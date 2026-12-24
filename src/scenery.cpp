#include "scenery.hpp"
#include "scenery-proto.hpp"
#include "object-ref.hpp"
#include "tile-constants.hpp"
#include "anim-atlas.hpp"
#include "rotation.inl"
#include "compat/assert.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/nanosecond.hpp"
#include <mg/Functions.h>

namespace floormat {

template class basic_bptr<generic_scenery, non_atomic_refcount>;
template class basic_bptr<const generic_scenery, non_atomic_refcount>;
template class basic_bptr<scenery, non_atomic_refcount>;
template class basic_bptr<const scenery, non_atomic_refcount>;
template class basic_bptr<door_scenery, non_atomic_refcount>;
template class basic_bptr<const door_scenery, non_atomic_refcount>;

// --- scenery ---

enum scenery_type scenery::scenery_type() const { return _scenery_type; }

scenery::operator scenery_proto() const
{
    switch (_scenery_type)
    {
    case scenery_type::generic:
        return static_cast<const generic_scenery&>(*this).operator scenery_proto();
    case scenery_type::door:
        return static_cast<const door_scenery&>(*this).operator scenery_proto();
    case scenery_type::none:
    case scenery_type::COUNT:
        break;
    }
    fm_abort("invalid scenery type %d", (int)_scenery_type);
}

scenery::scenery(object_id id, class chunk& c, const scenery_proto& proto, enum scenery_type scenery_type) :
    object{id, c, proto, object_type_<scenery>::value, scenery_type}
{
#ifndef FM_NO_DEBUG
    if (id != 0)
        fm_debug_assert(atlas); // todo add placeholder graphic
#endif
}

// ---------- generic_scenery ----------

void generic_scenery::update(const bptr<object>&, usize&, const Ns&) {}

i32 generic_scenery::depth_offset() const
{
    return atlas->group(r).depth_offset.sum(); // todo replace with an integer
}

bool generic_scenery::can_activate(usize) const { return interactive; }
bool generic_scenery::activate(usize) { return false; }

generic_scenery::operator scenery_proto() const
{
    scenery_proto p;
    static_cast<object_proto&>(p) = object::operator object_proto();
    p.subtype = operator generic_scenery_proto();
    return p;
}

generic_scenery::operator generic_scenery_proto() const
{
    return {
        .active = active,
        .interactive = interactive,
    };
}

generic_scenery::generic_scenery(object_id id, class chunk& c, const generic_scenery_proto& p, const scenery_proto& p0) :
    scenery{id, c, p0, scenery_type_<generic_scenery>::value}, active{p.active}, interactive{p.interactive}
{}

// ---------- door_scenery ----------

void update_door(door_ref door, const Ns& dt)
{
    if (!door.is_active())
        return;

    auto& anim = *door.atlas();
    const auto nframes = (int)anim.info().nframes;
    const auto n = (int)object::alloc_frame_time(dt, door.delta(), anim.frame_duration(), 1);
    if (n == 0)
        return;
    const i8 dir = door.is_closing() ? 1 : -1;
    const int fr = door.frame() + dir*n;
    door.set_active(fr > 0 && fr < nframes-1);
    pass_mode p;
    if (fr <= 0)
        p = pass_mode::pass;
    else if (fr >= nframes-1)
        p = pass_mode::blocked;
    else
        p = pass_mode::see_through;
    door.set_bbox(door.offset(), door.bbox_offset(), door.bbox_size(), p);
    const auto new_frame = (u16)Math::clamp(fr, 0, nframes-1);
    //Debug{} << "frame" << new_frame << nframes-1;
    door.frame() = new_frame;
    if (!door.is_active())
    {
        door.set_closing(false);
        door.delta() = 0;
    }
    //if ((p == pass_mode::pass) != (old_pass == pass_mode::pass)) Debug{} << "update: need reposition" << (frame == 0 ? "-1" : "1");
}

i32 door_depth_offset(const_door_ref door)
{
    constexpr Vector2i off_closed{0, 0}, off_opened{tile_size_xy+1, 0}, off_swing{0, 0};
    const auto& info = door.atlas()->info();
    const auto swing_frame = info.action_frame;
    const auto frame = door.frame();
    const auto vecʹ = frame == info.nframes-1 ? off_closed : frame >= swing_frame ? off_swing : off_opened;
    const auto vec = rotate_point(vecʹ, rotation::W, door.r());
    return vec.sum();
}

bool activate_door(door_ref door)
{
    if (door.is_active())
        return false;
    const auto nframes = (int)door.atlas()->info().nframes;
    fm_assert(door.frame() == 0 || door.frame() == nframes-1);
    door.set_closing(door.frame() == 0);
    // The missing-atlas stand-in has 1 frame.
    door.frame() = (u16)Math::clamp(door.frame() + (door.is_closing() ? 1 : -1), 0, nframes-1);
    door.set_active(true);
    return true;
}

void door_scenery::update(const bptr<object>&, usize&, const Ns& dt) { update_door(door_ref{*this}, dt); }
i32 door_scenery::depth_offset() const { return door_depth_offset(const_door_ref{*this}); }
bool door_scenery::can_activate(usize) const { return const_door_ref{*this}.is_interactive(); }
bool door_scenery::activate(usize) { return activate_door(door_ref{*this}); }

door_scenery::operator scenery_proto() const
{
    scenery_proto p;
    static_cast<object_proto&>(p) = object::operator object_proto();
    p.subtype = operator door_scenery_proto();
    return p;
}

door_scenery::operator door_scenery_proto() const
{
    return {
        .active = active,
        .interactive = interactive,
        .closing = closing,
    };
}

door_scenery::door_scenery(object_id id, class chunk& c, const door_scenery_proto& p, const scenery_proto& p0) :
    scenery{id, c, p0, scenery_type_<door_scenery>::value}, closing{p.closing}, active{p.active},
    interactive{p.interactive}
{}

} // namespace floormat
