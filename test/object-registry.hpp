#pragma once
#include "compat/assert.hpp"
#include "ecs/object-registry.inl"
#include <vector>
#include <cr/String.h>

namespace floormat::object_registry_test {

struct Place;
struct Owner;
struct Health;
struct Label;
struct Marked;

enum class place_field : u8 { x, y };
enum class owner_field : u8 { number };
enum class health_field : u8 { hit_points, regeneration };
enum class label_field : u8 { text };

// Counts its allocations, so a test can tell whether erased values were destroyed.
struct owned_number
{
    static i32 num_allocated;
    u64* ptr = nullptr;

    owned_number() noexcept = default;
    explicit owned_number(u64 value);
    owned_number(owned_number&& other) noexcept;
    owned_number& operator=(owned_number&& other) noexcept;
    ~owned_number() noexcept;
};

} // namespace floormat::object_registry_test

namespace floormat {

template<> struct component_fields<object_registry_test::Place>
{
    static consteval auto fields()
    {
        using enum object_registry_test::place_field;
        return field_list<
            interleaved_fields<
                field<x, i32>,
                field<y, i16>>>{};
    }
};

template<> struct component_fields<object_registry_test::Owner>
{
    static consteval auto fields()
    {
        using enum object_registry_test::owner_field;
        return field_list<
            field<number, object_registry_test::owned_number>>{};
    }
};

template<> struct component_fields<object_registry_test::Health>
{
    static consteval auto fields()
    {
        using enum object_registry_test::health_field;
        return field_list<
            field<hit_points, u32>,
            field<regeneration, float>>{};
    }
};

template<> struct component_fields<object_registry_test::Label>
{
    static consteval auto fields()
    {
        using enum object_registry_test::label_field;
        return field_list<
            field<text, String>>{};
    }
};

template<> struct component_fields<object_registry_test::Marked>
{
    static consteval auto fields()
    {
        return field_list<>{};
    }
};

} // namespace floormat

namespace floormat::Test {

struct object_registry_access
{
    template<typename Registry> static u32 generation(const Registry& registry, u32 row);
    template<typename Registry> static void set_generation(Registry& registry, u32 row, u32 generation);
    // Returns how many rows fit into the component's table before it has to grow.
    template<typename Component, typename Registry> static u32 num_unused_rows(const Registry& registry);
    // Checks that the entries, the tables and the free rows agree with each other.
    template<typename... SharedComponents, typename... OptionalComponents>
    static void check_rows(const object_registry<type_list<SharedComponents...>, OptionalComponents...>& registry);
};

template<typename Registry>
u32 object_registry_access::generation(const Registry& registry, u32 row)
{
    return registry._entries.data()[row].generation;
}

template<typename Registry>
void object_registry_access::set_generation(Registry& registry, u32 row, u32 generation)
{
    registry._entries.data()[row].generation = generation;
}

template<typename Component, typename Registry>
u32 object_registry_access::num_unused_rows(const Registry& registry)
{
    const auto& table = registry.template table_of<Component>();
    return table.capacity() - table.size();
}

template<typename... SharedComponents, typename... OptionalComponents>
void object_registry_access::check_rows(
    const object_registry<type_list<SharedComponents...>, OptionalComponents...>& registry)
{
    using registry_type = object_registry<type_list<SharedComponents...>, OptionalComponents...>;
    const auto shared_ids = registry._shared_table.ids();
    fm_assert(!shared_ids.isEmpty() && shared_ids[0] == 0);

    std::vector<u32> num_times_free(shared_ids.size());
    for (const u32 row : registry._free_rows)
    {
        fm_assert(row != 0 && row < shared_ids.size());
        num_times_free[row]++;
    }

    u32 num_component_rows[sizeof...(OptionalComponents)] = {};
    const auto check_component_row = [&]<typename Component>(type_list<Component>, object_id id, u32 row)
    {
        if (row != registry_type::no_row)
        {
            const auto ids = registry.template ids<Component>();
            fm_assert(id != 0 && row < ids.size() && ids[row] == id);
            num_component_rows[index_of<Component, OptionalComponents...>]++;
        }
    };

    for (u32 row = 0; row < shared_ids.size(); row++)
    {
        const object_id id = shared_ids[row];
        const auto& entry = registry._entries.data()[row];
        fm_assert(id == 0 || id == ((object_id)entry.generation << 32 | row));
        const bool is_free = id == 0 && row != 0 && entry.generation != registry_type::last_generation;
        fm_assert(num_times_free[row] == is_free);
        (check_component_row(type_list<OptionalComponents>{}, id,
                             entry.rows[index_of<OptionalComponents, OptionalComponents...>]), ...);
    }

    // An entry led to each counted row, so a table with more rows has one that no entry leads to.
    (fm_assert(num_component_rows[index_of<OptionalComponents, OptionalComponents...>] ==
               registry.template ids<OptionalComponents>().size()), ...);
}

} // namespace floormat::Test

namespace floormat::object_registry_test {

using registry = object_registry<type_list<Place, Owner>, Health, Label, Marked>;

constexpr inline u32 has_health = 1, has_label = 2, is_marked = 4, num_combinations = 8;

object_handle<> make_object(registry& r, u32 combination);
void check_combination(const registry& r, object_handle<> object, u32 combination);

} // namespace floormat::object_registry_test
