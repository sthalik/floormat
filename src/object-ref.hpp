#pragma once
#include "object-components.hpp"
#include "scenery.hpp"

namespace floormat::detail::object_ref {

// Gives the data member of today's objects that holds a component field.
template<auto Enumerator> struct data_member;

template<> struct data_member<position_field::coord> { static auto& get(auto& x) { return x.coord; } };
template<> struct data_member<position_field::offset> { static auto& get(auto& x) { return x.offset; } };
template<> struct data_member<position_field::z_offset> { static auto& get(auto& x) { return x.z_offset; } };

template<> struct data_member<collider_field::bbox_offset> { static auto& get(auto& x) { return x.bbox_offset; } };
template<> struct data_member<collider_field::bbox_size> { static auto& get(auto& x) { return x.bbox_size; } };
template<> struct data_member<collider_field::pass> { static auto& get(auto& x) { return x.pass; } };

template<> struct data_member<renderable_field::atlas> { static auto& get(auto& x) { return x.atlas; } };
template<> struct data_member<renderable_field::r> { static auto& get(auto& x) { return x.r; } };
template<> struct data_member<renderable_field::frame> { static auto& get(auto& x) { return x.frame; } };
template<> struct data_member<renderable_field::delta> { static auto& get(auto& x) { return x.delta; } };

template<> struct data_member<persistence_field::ephemeral>
{
    static bool get(const auto& x) { return x.ephemeral; }
    static void set(auto& x, bool value) { x.ephemeral = value; }
};

template<> struct data_member<interactible_field::flags>
{
    static interactible_flags get(const auto& x) { return {.active = x.active, .interactive = x.interactive}; }
    static void set(auto& x, interactible_flags value)
    {
        x.active = value.active;
        x.interactive = value.interactive;
    }
};

template<> struct data_member<door_field::closing>
{
    static bool get(const auto& x) { return x.closing; }
    static void set(auto& x, bool value) { x.closing = value; }
};

template<typename C> struct archetype_of;
template<> struct archetype_of<door_scenery> { using type = door_scenery_archetype; };

} // namespace floormat::detail::object_ref

namespace floormat {

// Holds the functions that read and write one component's fields, for object_ref to inherit.
// They call get<Enumerator>() and set<Enumerator>(value) of the class that inherits them.
template<typename Component> struct component_accessors;

template<> struct component_accessors<Position>
{
    const auto& coord(this const auto& self) { return self.template get<position_field::coord>(); }
    const auto& offset(this const auto& self) { return self.template get<position_field::offset>(); }
    const auto& z_offset(this const auto& self) { return self.template get<position_field::z_offset>(); }
};

template<> struct component_accessors<Collider>
{
    const auto& bbox_offset(this const auto& self) { return self.template get<collider_field::bbox_offset>(); }
    const auto& bbox_size(this const auto& self) { return self.template get<collider_field::bbox_size>(); }
    const auto& pass(this const auto& self) { return self.template get<collider_field::pass>(); }
};

template<> struct component_accessors<Renderable>
{
    const auto& atlas(this const auto& self) { return self.template get<renderable_field::atlas>(); }
    const auto& r(this const auto& self) { return self.template get<renderable_field::r>(); }
    auto& frame(this const auto& self) { return self.template get<renderable_field::frame>(); }
    auto& delta(this const auto& self) { return self.template get<renderable_field::delta>(); }
};

template<> struct component_accessors<Persistence>
{
    bool is_ephemeral(this const auto& self) { return self.template get<persistence_field::ephemeral>(); }
    void set_ephemeral(this const auto& self, bool value) { self.template set<persistence_field::ephemeral>(value); }
};

template<> struct component_accessors<Scenery> {};

template<> struct component_accessors<Interactible>
{
    bool is_active(this const auto& self) { return self.template get<interactible_field::flags>().active; }
    bool is_interactive(this const auto& self) { return self.template get<interactible_field::flags>().interactive; }

    void set_active(this const auto& self, bool value)
    {
        interactible_flags flags = self.template get<interactible_field::flags>();
        flags.active = value;
        self.template set<interactible_field::flags>(flags);
    }

    void set_interactive(this const auto& self, bool value)
    {
        interactible_flags flags = self.template get<interactible_field::flags>();
        flags.interactive = value;
        self.template set<interactible_field::flags>(flags);
    }
};

template<> struct component_accessors<Door>
{
    bool is_closing(this const auto& self) { return self.template get<door_field::closing>(); }
    void set_closing(this const auto& self, bool value) { self.template set<door_field::closing>(value); }
};

} // namespace floormat

namespace floormat::detail::object_ref {

template<typename Archetype> struct archetype_accessors;

#ifdef _MSC_VER
// Otherwise the MSVC ABI gives every empty base after the first an address of its own.
template<typename... Components>
struct __declspec(empty_bases) archetype_accessors<type_list<Components...>> : component_accessors<Components>... {};
#else
template<typename... Components>
struct archetype_accessors<type_list<Components...>> : component_accessors<Components>... {};
#endif

template<typename C>
using accessors_for = archetype_accessors<typename archetype_of<std::remove_const_t<C>>::type>;

} // namespace floormat::detail::object_ref

namespace floormat {

// Refers to an object, which must outlive it. A const C gives read-only access.
template<typename C>
class object_ref final : public detail::object_ref::accessors_for<C>
{
    C* _object;

public:
    explicit object_ref(C& object);

    // Returns a copy of a field that the object keeps in bit-fields, and a reference to any other.
    template<auto Enumerator> decltype(auto) get() const;
    template<auto Enumerator> void set(auto value) const;

    void set_bbox(Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size, pass_mode pass) const;
};

template<typename C> object_ref<C>::object_ref(C& object) : _object{&object} {}

template<typename C>
template<auto Enumerator>
decltype(auto) object_ref<C>::get() const
{
    return detail::object_ref::data_member<Enumerator>::get(*_object);
}

template<typename C>
template<auto Enumerator>
void object_ref<C>::set(auto value) const
{
    detail::object_ref::data_member<Enumerator>::set(*_object, value);
}

template<typename C>
void object_ref<C>::set_bbox(Vector2b offset, Vector2b bbox_offset, Vector2ub bbox_size, pass_mode pass) const
{
    _object->set_bbox(offset, bbox_offset, bbox_size, pass);
}

} // namespace floormat
