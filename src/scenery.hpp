#pragma once
#include "object.hpp"
#include "scenery-type.hpp"

namespace floormat {

class chunk;
class anim_atlas;
class world;
struct scenery_proto;
struct generic_scenery_proto;
struct door_scenery_proto;

struct scenery : object
{
    enum scenery_type scenery_type() const;
    explicit operator scenery_proto() const; // todo make protected?

protected:
    scenery(object_id id, class chunk& c, const scenery_proto& proto, enum scenery_type scenery_type);
};

struct generic_scenery final : scenery
{
    bool active      : 1 = false;
    bool interactive : 1 = false;

    void update(const bptr<object>& ptr, usize& i, const Ns& dt);
    i32 depth_offset() const;
    bool can_activate(usize i) const;
    bool activate(usize i);

    explicit operator scenery_proto() const;
    explicit operator generic_scenery_proto() const;

private:
    friend class world;
    generic_scenery(object_id id, class chunk& c, const generic_scenery_proto& p, const scenery_proto& p0);
};

struct door_scenery final : scenery
{
    bool closing     : 1 = false;
    bool active      : 1 = false;
    bool interactive : 1 = false;

    void update(const bptr<object>& ptr, usize& i, const Ns& dt);
    Int depth_offset() const;
    bool can_activate(usize i) const;
    bool activate(usize i);

    explicit operator scenery_proto() const;
    explicit operator door_scenery_proto() const;

private:
    friend class world;
    door_scenery(object_id id, class chunk& c, const door_scenery_proto& p, const scenery_proto& p0);
};

template<typename C> class object_ref;
using door_ref = object_ref<door_scenery>;
using const_door_ref = object_ref<const door_scenery>;

void update_door(door_ref door, const Ns& dt);
i32 door_depth_offset(const_door_ref door);
// Returns false if the door is already moving.
bool activate_door(door_ref door);

template<> struct object_type_<scenery> : std::integral_constant<object_type, object_type::scenery> {};
template<> struct object_type_<generic_scenery> : std::integral_constant<object_type, object_type::scenery> {};
template<> struct object_type_<door_scenery> : std::integral_constant<object_type, object_type::scenery> {};
template<> struct object_type_<scenery_proto> : std::integral_constant<object_type, object_type::scenery> {};

template<> struct scenery_type_<generic_scenery> : std::integral_constant<scenery_type, scenery_type::generic> {};
template<> struct scenery_type_<door_scenery> : std::integral_constant<scenery_type, scenery_type::door> {};

} // namespace floormat
