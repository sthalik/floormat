#include "app.hpp"
#include "object-registry.hpp"
#include "random/random.hpp"
#include <vector>
#include <cr/Format.h>
#include <cr/String.h>

namespace floormat::object_registry_test {

namespace {

using access = Test::object_registry_access;

constexpr u32 last_generation = (u32)-1;
constexpr u32 all_components = has_health|has_label|is_marked;

// Each field's value depends on the object's id, so a wrong row number gives a wrong value.
struct values_from_id
{
    i32 x;
    i16 y;
    u64 number;
    u32 hit_points;
    float regeneration;
    String text;

    explicit values_from_id(object_id id)
    {
        Random::xoshiro256starstar random;
        Random::seed(random, id);
        x = (i32)Random::next(random);
        y = (i16)Random::next(random);
        number = Random::next(random);
        hit_points = (u32)Random::next(random);
        regeneration = (float)(Random::next(random) % 1000003);
        text = Utility::format("text {}, longer than the small string buffer", Random::next(random));
    }
};

struct living_object
{
    object_handle<> object;
    u32 combination;
    values_from_id values;
};

// Compares all objects and row numbers after each operation.
struct registry_of_known_values
{
    registry r;
    std::vector<living_object> objects; // in the order they were made
    std::vector<object_handle<>> erased;
    std::vector<u32> min_next_generations; // by shared row
    Random::xoshiro256starstar random;

    explicit registry_of_known_values(u64 seed) { Random::seed(random, seed); }

    u32 random_below(u32 n) { return (u32)(Random::next(random) % n); }

    void write_values(const living_object& o)
    {
        r.get<place_field::x>(o.object) = o.values.x;
        r.get<place_field::y>(o.object) = o.values.y;
        r.get<owner_field::number>(o.object) = owned_number{o.values.number};
        if (const auto h = r.find_handle<Health>(o.object))
        {
            r.get<health_field::hit_points>(h) = o.values.hit_points;
            r.get<health_field::regeneration>(h) = o.values.regeneration;
        }
        if (const auto h = r.find_handle<Label>(o.object))
            r.get<label_field::text>(h) = o.values.text;
    }

    void make(u32 combination)
    {
        const auto object = make_object(r, combination);
        const auto row = (u32)object.raw_object_id(), generation = (u32)(object.raw_object_id() >> 32);
        if (row >= min_next_generations.size())
            min_next_generations.resize(row + 1);
        fm_assert(generation >= min_next_generations[row] && generation != last_generation);
        min_next_generations[row] = generation + 1;

        objects.push_back({object, combination, values_from_id{object.raw_object_id()}});
        write_values(objects.back());
        check();
    }

    void erase(u32 i)
    {
        erased.push_back(objects[i].object);
        r.erase_object(objects[i].object);
        objects.erase(objects.begin() + (std::ptrdiff_t)i);
        check();
    }

    void check_values(const living_object& o) const
    {
        fm_assert(r.get<place_field::x>(o.object) == o.values.x && r.get<place_field::y>(o.object) == o.values.y);
        fm_assert(*r.get<owner_field::number>(o.object).ptr == o.values.number);
        if (const auto h = r.find_handle<Health>(o.object))
            fm_assert(r.get<health_field::hit_points>(h) == o.values.hit_points &&
                      r.get<health_field::regeneration>(h) == o.values.regeneration);
        if (const auto h = r.find_handle<Label>(o.object))
            fm_assert(r.get<label_field::text>(h) == o.values.text);
    }

    void check() const
    {
        access::check_rows(r);
        for (const auto& o : objects)
        {
            check_combination(r, o.object, o.combination);
            check_values(o);
        }
        for (const auto object : erased)
            fm_assert(!r.find_handle<>(object));
        fm_assert(owned_number::num_allocated == (i32)objects.size());
    }

    // Returns objects.size() when the component's table is empty.
    template<typename Component>
    u32 index_of_object_in_row(u32 row) const
    {
        const auto ids = r.ids<Component>();
        u32 i = 0;
        while (i < objects.size() && (row >= ids.size() || objects[i].object.raw_object_id() != ids[row]))
            i++;
        return i;
    }
};

void test_random_objects()
{
    registry_of_known_values c{113};
    for (u32 i = 0; i < 2000; i++)
    {
        const auto num_objects = (u32)c.objects.size();
        const u32 kind = num_objects == 0 ? 0 : num_objects == 50 ? 99 : c.random_below(100);
        if (kind < 50)
            c.make(c.random_below(num_combinations));
        else if (kind < 60)
        {
            c.write_values(c.objects[c.random_below(num_objects)]);
            c.check();
        }
        else
            c.erase(c.random_below(num_objects));
    }
}

// Erasing row 0 moves the last row there, so first_row always erases the object that moved last.
enum class erase_order : u8 { oldest_first, newest_first, first_row, last_row, COUNT };

u32 next_object_to_erase(const registry_of_known_values& c, erase_order order)
{
    const auto num_health_rows = (u32)c.r.ids<Health>().size();
    u32 i = 0;
    switch (order)
    {
    case erase_order::oldest_first: return 0;
    case erase_order::newest_first: return (u32)c.objects.size() - 1;
    case erase_order::first_row: i = c.index_of_object_in_row<Health>(0); break;
    case erase_order::last_row: i = c.index_of_object_in_row<Health>(num_health_rows - 1); break;
    case erase_order::COUNT: fm_assert(false);
    }
    return i < c.objects.size() ? i : 0;
}

void test_erase_orders()
{
    for (auto order = erase_order{}; order != erase_order::COUNT; order = (erase_order)((u32)order + 1))
    {
        registry_of_known_values c{127};
        for (u32 i = 0; i < 4*num_combinations; i++)
            c.make(c.random_below(num_combinations));
        while (!c.objects.empty())
            c.erase(next_object_to_erase(c, order));
        fm_assert(c.r.ids<Health>().isEmpty() && c.r.ids<Label>().isEmpty() && c.r.ids<Marked>().isEmpty());
    }
}

// The erased object's row is the last one in one component's table and the first one in the other's.
void test_last_row_and_first_row(u32 first_combination, u32 last_combination)
{
    registry_of_known_values c{131};
    c.make(first_combination);
    c.make(has_health|has_label);
    c.make(last_combination);
    c.erase(1);
    c.make(has_health|has_label);
    c.erase(0);
    c.erase(0);
    c.erase(0);
}

template<typename Component>
void make_rows(registry_of_known_values& c, u32 combination, bool is_full)
{
    for (u32 i = 0; i < 5; i++)
        c.make(combination);
    while (is_full && access::num_unused_rows<Component>(c.r) != 0)
        c.make(combination);
}

// Each of the four tables either has to grow for the last object or doesn't, in all 16 combinations.
void test_growth_while_making_object()
{
    constexpr u32 is_shared_full = num_combinations;
    for (u32 full_tables = 0; full_tables < 2*is_shared_full; full_tables++)
    {
        registry_of_known_values c{137};
        make_rows<Health>(c, has_health, full_tables & has_health);
        make_rows<Label>(c, has_label, full_tables & has_label);
        make_rows<Marked>(c, is_marked, full_tables & is_marked);
        if (full_tables & is_shared_full)
            make_rows<Place>(c, 0, true);
        else if (access::num_unused_rows<Place>(c.r) == 0)
            c.make(0);

        fm_assert((access::num_unused_rows<Health>(c.r) == 0) == !!(full_tables & has_health));
        fm_assert((access::num_unused_rows<Label>(c.r) == 0) == !!(full_tables & has_label));
        fm_assert((access::num_unused_rows<Marked>(c.r) == 0) == !!(full_tables & is_marked));
        fm_assert((access::num_unused_rows<Place>(c.r) == 0) == !!(full_tables & is_shared_full));
        c.make(all_components);
        c.make(all_components);
        c.erase((u32)c.objects.size() - 2);
    }
}

void test_rows_reaching_last_generation()
{
    registry_of_known_values c{139};
    for (u32 i = 0; i < 1000; i++)
        if (c.objects.empty() || c.objects.size() < 6 && c.random_below(2))
            c.make(c.random_below(num_combinations));
        else
        {
            const u32 index = c.random_below((u32)c.objects.size());
            const auto row = (u32)c.objects[index].object.raw_object_id();
            c.erase(index);
            const u32 generation = last_generation - 1 - c.random_below(4);
            if (access::generation(c.r, row) < generation)
                access::set_generation(c.r, row, generation);
        }

    u32 num_unusable_rows = 0;
    for (u32 row = 0; row < c.r.ids<Place>().size(); row++)
        num_unusable_rows += access::generation(c.r, row) == last_generation;
    fm_assert(num_unusable_rows > 50);
}

void check_id(const registry_of_known_values& c, object_id id)
{
    bool is_expected = false;
    for (const auto& o : c.objects)
        is_expected |= o.object.raw_object_id() == id;
    fm_assert(!!c.r.find_handle<>(id) == is_expected);
    if (!is_expected)
        fm_assert(!c.r.find_handle<Place>(id) && !c.r.find_handle<Health>(id) &&
                  !c.r.find_handle<Label, Marked>(id));
}

void test_changed_ids()
{
    registry_of_known_values c{149};
    for (u32 i = 0; i < 60; i++)
        c.make(c.random_below(num_combinations));
    for (u32 i = 0; i < 90; i++)
    {
        c.erase(c.random_below((u32)c.objects.size()));
        if (i % 3)
            c.make(c.random_below(num_combinations));
    }

    for (const auto& o : c.objects)
    {
        const object_id id = o.object.raw_object_id();
        fm_assert(c.r.find_handle<>(id));
        for (u32 bit = 0; bit < 64; bit++)
            check_id(c, id ^ object_id{1} << bit);
        for (const object_id other : {id - 1, id + 1, id - (object_id{1} << 32), id + (object_id{1} << 32), ~id})
            check_id(c, other);
    }
    for (u32 i = 0; i < 1000; i++)
        check_id(c, Random::next(c.random));
}

} // namespace

} // namespace floormat::object_registry_test

namespace floormat {

void Test::test_object_registry_rows()
{
    using namespace floormat::object_registry_test;
    test_random_objects();
    test_erase_orders();
    test_last_row_and_first_row(has_health, has_label);
    test_last_row_and_first_row(has_label, has_health);
    test_growth_while_making_object();
    test_rows_reaching_last_generation();
    test_changed_ids();
    fm_assert(owned_number::num_allocated == 0);
}

} // namespace floormat
