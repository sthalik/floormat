#include "entity/metadata.hpp"
#include "compat/limits.hpp"
#include "src/scenery.hpp"
#include "src/anim-atlas.hpp"
#include "src/tile-defs.hpp"
#include "src/chunk.hpp"
#include "src/critter.hpp"
#include "src/light.hpp"
#include "src/hole.hpp"
#include "src/point.inl"
#include "inspect.hpp"
#include "loader/loader.hpp"
#include <concepts>
#include <imgui.h>
#include <cr/ArrayViewStl.h>
#include <mg/Color.h>

namespace floormat::entities {

namespace {

[[maybe_unused]]
constexpr i32 wraparound(i32 n, i32 N) // for object::frame
{
    fm_assert(N > 0);
    fm_assert(N <= limits<i32>::max/2);
    const auto ret = ((n % N) + N) % N;
    return ret;
}

} // namespace

using st = field_status;

template<>
struct entity_accessors<object, inspect_intent_t> {
    static constexpr bool enable_bbox_editing(const object& x)
    {
        return x.updates_passability() || x.pass != pass_mode::pass;
    }

    static consteval auto accessors()
    {
        using E = Entity<object>;
        return std::tuple{
            E::type<object_id>::field{"id"_s,
                &object::id,
                [](object&, object_id) {},
                constantly(st::readonly),
            },
            E::type<StringView>::field{"atlas"_s,
                [](const object& x) { return x.atlas->name(); },
                ignored_write,
                constantly(st::readonly),
            },
            E::type<bool>::field{"placeholder"_s,
                [](const object& x) { return x.atlas->is_placeholder(); },
                ignored_write,
                [](const object& x) { return x.atlas->is_placeholder() ? st::readonly : st::hidden; },
            },
            E::type<rotation>::field{"rotation"_s,
                [](const object& x) { return x.r; },
                [](object& x, rotation r) {
                    if (x.can_rotate(r))
                        x.rotate(x.index(), r);
                },
            },
            E::type<u16>::field{"frame"_s,
                &object::frame,
                [](object& x, u16 value) { x.frame = value; },
                [](const object& x) {
                    return constraints::range<u16>{0, u16(x.atlas->info().nframes-1)};
                },
            },
            E::type<Vector3i>::field{"chunk"_s,
                [](const object& x) { return Vector3i(x.chunk().coord()); },
                [](object& x, Vector3i cʹ) {
                    auto i  = x.index();
                    auto z  = (i8)Math::clamp(cʹ.z(), (int)chunk_z_min, (int)chunk_z_max);
                    auto xy = Math::clamp(cʹ.xy(), Vector2i{chunk_xy_min}, Vector2i{chunk_xy_max});
                    auto ch = chunk_coords_{(i16)xy.x(), (i16)xy.y(), z};
                    auto g0 = x.coord;
                    auto g  = global_coords{ch, x.coord.local()};
                    if (g0 != g)
                        x.teleport_to(i, g, x.offset, x.r);
                },
            },
            E::type<Vector2i>::field{"tile"_s,
                [](const object& x) {return Vector2i(x.coord.local()); },
                [](object& x, Vector2i tile) {
                    x.move_to((tile - Vector2i{x.coord.local()}) * Vector2i{tile_size_xy});
                },
            },
            E::type<Vector3i>::field{"offset"_s,
                [](const object& x) { return Vector3i{Vector2i(x.offset), (i32)x.z_offset}; },
                [](object& x, Vector3i value) {
                    if (value.xy() != Vector2i(x.offset))
                        x.move_to(value.xy() - Vector2i(x.offset));
                    const auto pos = x.position();
                    const auto z0 = Vector3i(pos).z();
                    const auto z = Math::clamp(z0 + value.z() - (i32)x.z_offset,
                                               most_negative_point_z, most_positive_point_z + tile_size_z - 1);
                    if (z != z0)
                    {
                        auto i = x.index();
                        x.teleport_to(i, point::normalize_coords(pos, Vector3i{0, 0, z - z0}), x.r);
                    }
                },
            },
            E::type<pass_mode>::field{"pass-mode"_s,
                &object::pass,
                [](object& x, pass_mode value) { x.set_bbox(x.offset, x.bbox_offset, x.bbox_size, value); },
            },
            E::type<Vector2b>::field{"bbox-offset"_s,
                &object::bbox_offset,
                [](object& x, Vector2b value)  { x.set_bbox(x.offset, value, x.bbox_size, x.pass); },
                [](const object& x) { return enable_bbox_editing(x) ? st::enabled : st::readonly; },
            },
            E::type<Vector2ub>::field{"bbox-size"_s,
                &object::bbox_size,
                [](object& x, Vector2ub value) { x.set_bbox(x.offset, x.bbox_offset, value, x.pass); },
                [](const object& x) { return enable_bbox_editing(x) ? st::enabled : st::readonly; },
                [](const object& x) -> constraints::range<Vector2ub> {
                    if (x.type() == object_type::critter)
                        return {{1,1}, {255, 255}};
                    else
                        return {{0,0}, {255, 255}};
                },
            },
            E::type<bool>::field{"ephemeral"_s,
                [](const object& x) { return x.ephemeral; },
                [](object& x, bool value) { x.ephemeral = value; },
            },
        };
    }
};

consteval auto light_coefficient_accessor()
{
    return std::tuple{
        Entity<object>::type<float, field_repr_input_with_slider<float>>::field{"light-coefficient"_s,
            &object::light_coefficient,
            &object::set_light_coefficient,
            constantly(constraints::range<float>{.min = 0, .max = max_light_coefficient, .is_slider_logarithmic = true}),
        },
    };
}

template<> struct entity_accessors<generic_scenery, inspect_intent_t>
{
    static consteval auto accessors()
    {
        using E = Entity<generic_scenery>;
        auto tuple0 = entity_accessors<object, inspect_intent_t>::accessors();
        auto tuple = std::tuple{
            E::type<bool>::field{"active"_s,
                [](const generic_scenery& x) { return x.active; },
                [](generic_scenery& x, bool b) { x.active = b; },
                constantly(st::readonly),
            },
            E::type<bool>::field{"interactive"_s,
                [](const generic_scenery& x) { return x.interactive; },
                [](generic_scenery& x, bool b) { x.interactive = b; },
                constantly(st::enabled),
            },
        };
        return std::tuple_cat(tuple0, light_coefficient_accessor(), tuple);
    }
};

template<> struct entity_accessors<door_scenery, inspect_intent_t>
{
    static consteval auto accessors()
    {
        using E = Entity<door_scenery>;
        auto tuple0 = entity_accessors<object, inspect_intent_t>::accessors();
        auto tuple = std::tuple{
            E::type<bool>::field{"closing"_s,
                [](const door_scenery& x) { return x.closing; },
                [](door_scenery& x, bool b) { x.closing = b; },
                constantly(st::readonly),
            },
            E::type<bool>::field{"active"_s,
                [](const door_scenery& x) { return x.active; },
                [](door_scenery& x, bool b) { x.active = b; },
                constantly(st::readonly),
            },
            E::type<bool>::field{"interactive"_s,
                [](const door_scenery& x) { return x.interactive; },
                [](door_scenery& x, bool b) { x.interactive = b; },
                constantly(st::enabled),
            },
        };
        return std::tuple_cat(tuple0, light_coefficient_accessor(), tuple);
    }
};

template<> struct entity_accessors<hole, inspect_intent_t>
{
    static consteval auto accessors()
    {
        using E = Entity<hole>;
        auto tuple0 = entity_accessors<object, inspect_intent_t>::accessors();
        auto tuple = std::tuple{
            E::type<u8>::field{"height"_s,
                &hole::height,
                &hole::set_height,
                constantly(constraints::range<u8>{0, tile_size_z}),
            },
            E::type<bool>::field{ "enabled"_s,
                [](const hole& x) { return x.flags.enabled; },
                [](hole& x, bool value) { x.set_enabled(value); },
            },
        };
        return std::tuple_cat(tuple0, tuple);
    }
};

template<typename, typename = void> struct has_anim_atlas : std::false_type {};

template<typename T>
requires requires (const T& x) { { x.atlas } -> std::convertible_to<const bptr<anim_atlas>&>; }
struct has_anim_atlas<T> : std::true_type {
    static const anim_atlas& get_atlas(const object& x) { return *x.atlas; }
};

using enum_pair = std::pair<StringView, usize>;
template<typename T, typename U> struct enum_values;

template<usize N>
struct enum_pair_array {
    std::array<enum_pair, N> array;
    usize size;
    operator ArrayView<const enum_pair>() const noexcept { return {array.data(), size};  }
};

template<usize N> enum_pair_array(std::array<enum_pair, N> array, usize) -> enum_pair_array<N>;

template<typename T, typename U>
requires (!std::is_enum_v<T>)
struct enum_values<T, U>
{
    static constexpr std::array<enum_pair, 0> get(const U&) { return {}; }
};

template<typename U> struct enum_values<pass_mode, U>
{
    static constexpr auto ret = std::to_array<enum_pair>({
        { "blocked"_s, (usize)pass_mode::blocked, },
        { "see-through"_s, (usize)pass_mode::see_through, },
        { "shoot-through"_s, (usize)pass_mode::shoot_through, },
        { "pass"_s, (usize)pass_mode::pass },
    });
    static constexpr const auto& get(const U&) { return ret; }
};

template<typename U>
requires has_anim_atlas<U>::value
struct enum_values<rotation, U>
{
    static auto get(const U& x) {
        const anim_atlas& atlas = has_anim_atlas<U>::get_atlas(x);
        std::array<enum_pair, (usize)rotation_COUNT> array;
        constexpr std::pair<StringView, rotation> values[] = {
            { "North"_s,     rotation::N  },
            { "Northeast"_s, rotation::NE },
            { "East"_s,      rotation::E  },
            { "Southeast"_s, rotation::SE },
            { "South"_s,     rotation::S  },
            { "Southwest"_s, rotation::SW },
            { "West"_s,      rotation::W  },
            { "Northwest"_s, rotation::NW },
        };
        usize i = 0;
        for (auto [str, val] : values)
            if (atlas.check_rotation(val))
                array[i++] = enum_pair{str, (usize)val};
        return enum_pair_array{array, i};
    }
};

template<typename T, typename Intent>
bool inspect_type(T& x, Intent)
{
    usize width = 0;
    template for (const auto& field : entity_metadata<T, Intent>::accessors)
    {
        const auto& name = field.name;
        auto width_ = (usize)ImGui::CalcTextSize(name.cbegin(), name.cend()).x;
        width = std::max(width, width_);
    }

    bool ret = false;
    template for (const auto& field : entity_metadata<T, Intent>::accessors)
    {
        using type = std::decay_t<decltype(field)>::FieldType;
        using enum_type = enum_values<type, T>;
        const auto& list = enum_type::get(x);
        using repr_type = std::decay_t<decltype(field)>::ReprType;
        ret |= inspect_field<repr_type>(&x, field.erased(), list, width);
    }
    return ret;
}

template<>
struct entity_accessors<critter, inspect_intent_t> {
    static consteval auto accessors()
    {
        using E = Entity<critter>;
        auto prev = entity_accessors<object, inspect_intent_t>::accessors();
        auto t0 = std::tuple{
            E::type<String>::field{"name"_s,
                [](const critter& x) { return x.name; },
                [](critter& x, const String& value) { x.name = value; },
                constantly(constraints::max_length{ 128 }) },
            E::type<float>::field{"speed"_s,
                [](const critter& x) { return x.speed; },
                [](critter& x, float value) { x.speed = Math::clamp(value, 0.f, 1e6f); }
            },
            E::type<float>::field{"anim-speed"_s,
                [](const critter& x) { return x.anim_speed; },
                [](critter& x, float value) { x.anim_speed = Math::clamp(value, 0.f, 64.f); }
            },
        };
        auto t1 = std::tuple{
            E::type<bool>::field{"playable"_s,
                [](const critter& x) { return x.playable; },
                [](critter& x, bool value) { x.playable = value; } },
        };
        return std::tuple_cat(t0, t1, prev, light_coefficient_accessor());
    }
};

template<typename U> struct enum_values<light_falloff, U>
{
    static constexpr auto ret = std::to_array<enum_pair>({
        { "constant"_s, (usize)light_falloff::constant },
        { "linear"_s, (usize)light_falloff::linear },
        { "quadratic"_s, (usize)light_falloff::quadratic },
    });
    static constexpr const auto& get(const U&) { return ret; }
};

template<>
struct entity_accessors<light, inspect_intent_t>
{
    static consteval auto accessors()
    {
        using E = Entity<light>;
        auto tuple0 = entity_accessors<object, inspect_intent_t>::accessors();
        auto tuple = std::tuple{
            E::type<Color4ub>::field{"color"_s,
                [](const light& x) { return x.color; },
                [](light& x, Color4ub value) { x.color = value; },
                constantly(constraints::range<Color4ub>{{0, 0, 0, 0}, {255, 255, 255, 255}}),
            },
            E::type<light_falloff>::field{"falloff"_s,
                [](const light& x) { return x.falloff; },
                [](light& x, light_falloff value) { x.falloff = value; },
            },
            E::type<float>::field{"range"_s,
                [](const light& x) { return x.max_distance; },
                [](light& x, float value) { x.max_distance = value; },
                constantly(constraints::range<float>{0, 999999}),
            },
            E::type<float>::field{"radius"_s,
                [](const light& x) { return x.radius; },
                [](light& x, float value) { x.radius = value; },
                constantly(constraints::range<float>{0, 999999}),
            },
            E::type<bool>::field{"enabled"_s,
                [](const light& x) { return !!x.enabled; },
                [](light& x, bool value) { x.enabled = value; },
            },
        };
        return std::tuple_cat(tuple0, tuple);
    }
};

template bool inspect_type(generic_scenery&, inspect_intent_t);
template bool inspect_type(door_scenery&, inspect_intent_t);
template bool inspect_type(critter&, inspect_intent_t);
template bool inspect_type(light&, inspect_intent_t);

bool inspect_object_subtype(object& x)
{
    const auto type = x.type();
    switch (type)
    {
    case object_type::none:
    case object_type::COUNT:
        break;
    case object_type::scenery: {
        auto& sc = static_cast<scenery&>(x);
        const auto sc_type = sc.scenery_type();
        switch (sc_type)
        {
        case scenery_type::none:
        case scenery_type::COUNT:
            break;
        case scenery_type::generic:
            return inspect_type(static_cast<generic_scenery&>(sc), inspect_intent_t{});
        case scenery_type::door:
            return inspect_type(static_cast<door_scenery&>(sc), inspect_intent_t{});
        }
        fm_warn_once("unknown scenery subtype '%d'", (int)sc_type); [[fallthrough]];
    }
    case object_type::critter: return inspect_type(static_cast<critter&>(x), inspect_intent_t{});
    case object_type::light:   return inspect_type(static_cast<light&>(x), inspect_intent_t{});
    case object_type::hole:    return inspect_type(static_cast<hole&>(x), inspect_intent_t{});
    }
    fm_warn_once("unknown object subtype '%d'", (int)type);
    return false;
}

} // namespace floormat::entities
