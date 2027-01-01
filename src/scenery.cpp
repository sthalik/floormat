#include "scenery.hpp"
#include "scenery-proto.hpp"
#include "tile-constants.hpp"
#include "anim-atlas.hpp"
#include "rotation.inl"
#include "compat/assert.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/nanosecond.hpp"
#include "compat/variant.hpp"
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

void door_scenery::update(const bptr<object>&, usize&, const Ns& dt)
{
    if (!active)
        return;

    auto& anim = *atlas;
    const auto nframes = (int)anim.info().nframes;
    const auto n = (int)alloc_frame_time(dt, delta, atlas->frame_duration(), 1);
    if (n == 0)
        return;
    const i8 dir = closing ? 1 : -1;
    const int fr = frame + dir*n;
    active = fr > 0 && fr < nframes-1;
    pass_mode p;
    if (fr <= 0)
        p = pass_mode::pass;
    else if (fr >= nframes-1)
        p = pass_mode::blocked;
    else
        p = pass_mode::see_through;
    set_bbox(offset, bbox_offset, bbox_size, p);
    const auto new_frame = (u16)Math::clamp(fr, 0, nframes-1);
    //Debug{} << "frame" << new_frame << nframes-1;
    frame = new_frame;
    if (!active)
    {
        closing = false;
        delta = 0;
    }
    //if ((p == pass_mode::pass) != (old_pass == pass_mode::pass)) Debug{} << "update: need reposition" << (frame == 0 ? "-1" : "1");
}

i32 door_scenery::depth_offset() const
{
    constexpr Vector2i off_closed{0, 0}, off_opened{tile_size_xy+1, 0}, off_swing{0, 0};
    const auto swing_frame = atlas->info().action_frame;
    const auto vecʹ =
        frame == atlas->info().nframes-1 ? off_closed : frame >= swing_frame ? off_swing : off_opened;
    const auto vec = rotate_point(vecʹ, rotation::W, r);
    return vec.sum();
}

bool door_scenery::can_activate(usize) const { return interactive; }

bool door_scenery::activate(usize)
{
    if (active)
        return false;
    const auto nframes = (int)atlas->info().nframes;
    fm_assert(frame == 0 || frame == nframes-1);
    closing = frame == 0;
    // The missing-atlas stand-in has 1 frame.
    frame = (u16)Math::clamp(frame + (closing ? 1 : -1), 0, nframes-1);
    active = true;
    return true;
}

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
