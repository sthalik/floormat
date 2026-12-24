#pragma once
#include "critter.hpp"
#include "hole.hpp"
#include "light-falloff.hpp"
#include "compat/type-list.hpp"
#include "entity/component.hpp"
#include "entity/sort-by-name.hpp"
#include <cr/String.h>
#include <mg/Vector4.h>

namespace floormat {

struct Position;
struct Collider;
struct Renderable;
struct Persistence;
struct Scenery;
struct Interactible;
struct Door;
struct Critter;
struct Named;
struct Scripted;
struct Light;
struct Hole;

enum class position_field : u8 { coord, offset, z_offset, COUNT };
enum class collider_field : u8 { bbox_offset, bbox_size, pass, COUNT };
enum class renderable_field : u8 { atlas, r, frame, delta, COUNT };
enum class persistence_field : u8 { ephemeral, COUNT };
enum class interactible_field : u8 { active, interactive, COUNT };
enum class door_field : u8 { closing, COUNT };
enum class critter_field : u8
{
    speed, moves, last_walk, playable, anim_speed, anim_progress, last_frame_no, COUNT,
};
enum class named_field : u8 { name, COUNT };
enum class scripted_field : u8 { script, COUNT };
enum class light_field : u8 { max_distance, radius, color, falloff, enabled, COUNT };
enum class hole_field : u8 { height, flags, COUNT };

template<> struct component_fields<Position>
{
    static consteval auto fields()
    {
        using enum position_field;
        return field_list<COUNT,
            component_field<coord, global_coords>,
            component_field<offset, Vector2b>,
            component_field<z_offset, u8>>{};
    }
};

template<> struct component_fields<Collider>
{
    static consteval auto fields()
    {
        using enum collider_field;
        return field_list<COUNT,
            component_field<bbox_offset, Vector2b>,
            component_field<bbox_size, Vector2ub>,
            component_field<pass, pass_mode>>{};
    }
};

template<> struct component_fields<Renderable>
{
    static consteval auto fields()
    {
        using enum renderable_field;
        return field_list<COUNT,
            component_field<atlas, bptr<anim_atlas>>,
            component_field<r, rotation>,
            component_field<frame, u16>,
            component_field<delta, u32>>{};
    }
};

template<> struct component_fields<Persistence>
{
    static consteval auto fields()
    {
        using enum persistence_field;
        return field_list<COUNT,
            component_field<ephemeral, bool>>{};
    }
};

template<> struct component_fields<Scenery>
{
    static consteval auto fields()
    {
        return no_fields{};
    }
};

template<> struct component_fields<Interactible>
{
    static consteval auto fields()
    {
        using enum interactible_field;
        return field_list<COUNT,
            component_field<active, bool>,
            component_field<interactive, bool>>{};
    }
};

template<> struct component_fields<Door>
{
    static consteval auto fields()
    {
        using enum door_field;
        return field_list<COUNT,
            component_field<closing, bool>>{};
    }
};

template<> struct component_fields<Critter>
{
    static consteval auto fields()
    {
        using enum critter_field;
        return field_list<COUNT,
            component_field<speed, float>,
            component_field<moves, critter::move_s>,
            component_field<last_walk, critter::walk_result>,
            component_field<playable, bool>,
            component_field<anim_speed, float>,
            component_field<anim_progress, u32>,
            component_field<last_frame_no, u64>>{};
    }
};

template<> struct component_fields<Named>
{
    static consteval auto fields()
    {
        using enum named_field;
        return field_list<COUNT,
            component_field<name, String>>{};
    }
};

template<> struct component_fields<Scripted>
{
    static consteval auto fields()
    {
        using enum scripted_field;
        return field_list<COUNT,
            component_field<script, Script<critter_script, critter>>>{};
    }
};

template<> struct component_fields<Light>
{
    static consteval auto fields()
    {
        using enum light_field;
        return field_list<COUNT,
            component_field<max_distance, float>,
            component_field<radius, float>,
            component_field<color, Vector4ub>,
            component_field<falloff, light_falloff>,
            component_field<enabled, bool>>{};
    }
};

template<> struct component_fields<Hole>
{
    static consteval auto fields()
    {
        using enum hole_field;
        return field_list<COUNT,
            component_field<height, u8>,
            component_field<flags, hole_proto::Flags>>{};
    }
};

template<typename... Components>
using object_archetype = sort_by_name<type_list, Position, Collider, Renderable, Persistence, Components...>;

using generic_scenery_archetype = object_archetype<Scenery, Interactible>;
using door_scenery_archetype = object_archetype<Scenery, Interactible, Door>;
using critter_archetype = object_archetype<Critter, Named, Scripted>;
using light_archetype = object_archetype<Light>;
using hole_archetype = object_archetype<Hole>;

} // namespace floormat
