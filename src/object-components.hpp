#pragma once
#include "critter.hpp"
#include "hole.hpp"
#include "light-falloff.hpp"
#include "ecs/aligned-array.hpp"
#include "ecs/type-list.hpp"
#include "ecs/component.hpp"
#include "ecs/sort-by-name.hpp"
#include <array>
#include <cr/String.h>
#include <cr/StringView.h>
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

enum class position_field : u8 { coord, offset, z_offset };
enum class collider_field : u8 { bbox_offset, bbox_size, pass };
enum class renderable_field : u8 { atlas, r, frame, delta };
enum class persistence_field : u8 { ephemeral };
enum class interactible_field : u8 { flags };
enum class door_field : u8 { closing };
enum class critter_field : u8
{
    speed, moves, last_walk, playable, anim_speed, anim_progress, last_frame_no,
};
enum class named_field : u8 { name };
enum class scripted_field : u8 { script };
enum class light_field : u8 { max_distance, radius, color, flags };
enum class hole_field : u8 { height, flags };

struct interactible_flags
{
    bool active      : 1 = false;
    bool interactive : 1 = false;

    bool operator==(const interactible_flags&) const = default;
    static consteval auto bit_field_names() { return std::array{ "active"_s, "interactive"_s }; }
};

struct light_flags
{
    light_falloff falloff : 2 = light_falloff::linear;
    bool enabled          : 1 = true;

    bool operator==(const light_flags&) const = default;
    static consteval auto bit_field_names() { return std::array{ "falloff"_s, "enabled"_s }; }
};

template<> constexpr inline bool is_trivially_relocatable<global_coords> = true;

template<> struct component_fields<Position>
{
    static consteval auto fields()
    {
        using enum position_field;
        return field_list<
            interleaved_fields<
                field<coord, global_coords>,
                field<offset, Vector2b>,
                field<z_offset, u8>>>{};
    }
};

template<> struct component_fields<Collider>
{
    static consteval auto fields()
    {
        using enum collider_field;
        return field_list<
            interleaved_fields<
                field<bbox_offset, Vector2b>,
                field<bbox_size, Vector2ub>,
                field<pass, pass_mode>>>{};
    }
};

template<> struct component_fields<Renderable>
{
    static consteval auto fields()
    {
        using enum renderable_field;
        return field_list<
            interleaved_fields<
                field<atlas, bptr<anim_atlas>>,
                field<r, rotation>,
                field<frame, u16>,
                field<delta, u32>>>{};
    }
};

template<> struct component_fields<Persistence>
{
    static consteval auto fields()
    {
        using enum persistence_field;
        return field_list<
            field<ephemeral, bool>>{};
    }
};

template<> struct component_fields<Scenery>
{
    static consteval auto fields()
    {
        return field_list<>{};
    }
};

template<> struct component_fields<Interactible>
{
    static consteval auto fields()
    {
        using enum interactible_field;
        return field_list<
            field<flags, interactible_flags>>{};
    }
};

template<> struct component_fields<Door>
{
    static consteval auto fields()
    {
        using enum door_field;
        return field_list<
            field<closing, bool>>{};
    }
};

template<> struct component_fields<Critter>
{
    static consteval auto fields()
    {
        using enum critter_field;
        return field_list<
            field<speed, float>,
            field<moves, critter::move_s>,
            field<last_walk, critter::walk_result>,
            field<playable, bool>,
            field<anim_speed, float>,
            field<anim_progress, u32>,
            field<last_frame_no, u64>>{};
    }
};

template<> struct component_fields<Named>
{
    static consteval auto fields()
    {
        using enum named_field;
        return field_list<
            field<name, String>>{};
    }
};

template<> struct component_fields<Scripted>
{
    static consteval auto fields()
    {
        using enum scripted_field;
        return field_list<
            field<script, Script<critter_script, critter>>>{};
    }
};

template<> struct component_fields<Light>
{
    static consteval auto fields()
    {
        using enum light_field;
        return field_list<
            field<max_distance, float>,
            field<radius, float>,
            field<color, Vector4ub>,
            field<flags, light_flags>>{};
    }
};

template<> struct component_fields<Hole>
{
    static consteval auto fields()
    {
        using enum hole_field;
        return field_list<
            field<height, u8>,
            field<flags, hole_proto::Flags>>{};
    }
};

static_assert(has_trivially_relocatable_fields<Position, Collider, Renderable, Persistence, Scenery, Interactible,
                                               Door, Critter, Named, Scripted, Light, Hole>,
              "specialize is_trivially_relocatable for the field's type");

template<typename... Components>
using object_archetype = sort_by_name<type_list, Position, Collider, Renderable, Persistence, Components...>;

using generic_scenery_archetype = object_archetype<Scenery, Interactible>;
using door_scenery_archetype = object_archetype<Scenery, Interactible, Door>;
using critter_archetype = object_archetype<Critter, Named, Scripted>;
using light_archetype = object_archetype<Light>;
using hole_archetype = object_archetype<Hole>;

} // namespace floormat
