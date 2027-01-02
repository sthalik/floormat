#include "app.hpp"
#include "ecs/object-registry.inl"
#include "random/random.hpp"
#include <type_traits>
#include <utility>
#include <vector>
#include <cr/Format.h>
#include <cr/String.h>
#include <cr/StridedArrayView.h>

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

struct owned_number
{
    static inline i32 num_allocated = 0;
    u64* ptr = nullptr;

    owned_number() noexcept = default;
    explicit owned_number(u64 value) : ptr{new u64{value}} { num_allocated++; }
    owned_number(owned_number&& other) noexcept : ptr{std::exchange(other.ptr, nullptr)} {}
    owned_number& operator=(owned_number&& other) noexcept
    {
        std::swap(ptr, other.ptr);
        return *this;
    }
    ~owned_number() noexcept
    {
        if (ptr)
            num_allocated--;
        delete ptr;
    }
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
    template<typename Registry>
    static void set_generation(Registry& registry, u32 row, u32 generation)
    {
        registry._entries.data()[row].generation = generation;
    }
};

} // namespace floormat::Test

namespace floormat::object_registry_test {

using registry = object_registry<type_list<Place, Owner>, Health, Label, Marked>;

template<typename Registry, auto Enumerator, typename T>
constexpr inline bool is_get_type =
    std::is_same_v<decltype(std::declval<Registry&>().template get<Enumerator>(object_id{})), T>;

static_assert(is_get_type<registry, place_field::x, i32&>);
static_assert(is_get_type<const registry, place_field::x, const i32&>);
static_assert(is_get_type<registry, label_field::text, String&>);
static_assert(is_get_type<const registry, label_field::text, const String&>);
static_assert(!std::is_copy_constructible_v<registry> && !std::is_copy_assignable_v<registry>);

namespace {

constexpr u32 has_health = 1, has_label = 2, is_marked = 4, num_combinations = 8;

object_id make_object(registry& r, u32 combination)
{
    switch (combination)
    {
    case 0: return r.make_object<>();
    case has_health: return r.make_object<Health>();
    case has_label: return r.make_object<Label>();
    case has_health|has_label: return r.make_object<Label, Health>();
    case is_marked: return r.make_object<Marked>();
    case is_marked|has_health: return r.make_object<Health, Marked>();
    case is_marked|has_label: return r.make_object<Marked, Label>();
    case is_marked|has_health|has_label: return r.make_object<Marked, Health, Label>();
    default: fm_assert(false);
    }
}

void check_combination(const registry& r, object_id id, u32 combination)
{
    fm_assert(r.is_alive(id) && r.has_component<Place>(id) && r.has_component<Owner>(id));
    fm_assert(r.has_component<Health>(id) == !!(combination & has_health));
    fm_assert(r.has_component<Label>(id) == !!(combination & has_label));
    fm_assert(r.has_component<Marked>(id) == !!(combination & is_marked));
}

void check_default_values(const registry& r, object_id id, u32 combination)
{
    fm_assert(r.get<place_field::x>(id) == 0 && r.get<place_field::y>(id) == 0);
    fm_assert(!r.get<owner_field::number>(id).ptr);
    if (combination & has_health)
        fm_assert(r.get<health_field::hit_points>(id) == 0 && r.get<health_field::regeneration>(id) == 0);
    if (combination & has_label)
        fm_assert(r.get<label_field::text>(id).isEmpty());
}

struct expected_object
{
    object_id id = 0;
    u32 combination = 0;
    i32 x = 0;
    i16 y = 0;
    u64 number = 0;
    u32 hit_points = 0;
    float regeneration = 0;
    String text = {};
};

struct checked_registry
{
    registry r;
    std::vector<expected_object> expected;
    std::vector<object_id> erased;
    Random::xoshiro256starstar random;

    explicit checked_registry(u64 seed) { Random::seed(random, seed); }

    u32 random_below(u32 n) { return (u32)(Random::next(random) % n); }

    void write_random_values(expected_object& e)
    {
        const u64 value = Random::next(random);
        r.get<place_field::x>(e.id) = e.x = (i32)value;
        r.get<place_field::y>(e.id) = e.y = (i16)(value >> 32);
        r.get<owner_field::number>(e.id) = owned_number{e.number = value};
        if (e.combination & has_health)
        {
            r.get<health_field::hit_points>(e.id) = e.hit_points = (u32)(value >> 16);
            r.get<health_field::regeneration>(e.id) = e.regeneration = (float)(value >> 48);
        }
        if (e.combination & has_label)
        {
            e.text = Utility::format("text {}, longer than the small string buffer", value);
            r.get<label_field::text>(e.id) = e.text;
        }
    }

    void make(u32 combination)
    {
        const object_id id = make_object(r, combination);
        fm_assert(id != 0);
        check_combination(r, id, combination);
        check_default_values(r, id, combination);
        auto& e = expected.emplace_back(expected_object{.id = id, .combination = combination});
        write_random_values(e);
    }

    void erase(u32 i)
    {
        erased.push_back(expected[i].id);
        r.erase_object(expected[i].id);
        fm_assert(!r.is_alive(erased.back()));
        if (i != expected.size() - 1)
            expected[i] = move(expected.back());
        expected.pop_back();
    }

    template<typename Component>
    void check_ids(u32 component_flag) const
    {
        u32 num_expected = 0, num_found = 0;
        for (const auto& e : expected)
            num_expected += (e.combination & component_flag) == component_flag;
        for (const object_id id : r.ids<Component>())
            if (id)
            {
                fm_assert(r.has_component<Component>(id));
                num_found++;
            }
        fm_assert(num_found == num_expected);
    }

    void check() const
    {
        for (const auto& e : expected)
        {
            check_combination(r, e.id, e.combination);
            fm_assert(r.get<place_field::x>(e.id) == e.x && r.get<place_field::y>(e.id) == e.y);
            fm_assert(*r.get<owner_field::number>(e.id).ptr == e.number);
            if (e.combination & has_health)
                fm_assert(r.get<health_field::hit_points>(e.id) == e.hit_points &&
                          r.get<health_field::regeneration>(e.id) == e.regeneration);
            if (e.combination & has_label)
                fm_assert(r.get<label_field::text>(e.id) == e.text);
        }
        for (const object_id id : erased)
            fm_assert(!r.is_alive(id));
        fm_assert(owned_number::num_allocated == (i32)expected.size());

        check_ids<Place>(0);
        check_ids<Health>(has_health);
        check_ids<Label>(has_label);
        check_ids<Marked>(is_marked);
        fm_assert(r.field_array<place_field::x>().size() == r.ids<Place>().size());
        fm_assert(r.field_array<health_field::hit_points>().size() == r.ids<Health>().size());
        for (u32 row = 0; row < r.ids<Health>().size(); row++)
            fm_assert(&r.field_array<health_field::hit_points>()[row] ==
                      &r.get<health_field::hit_points>(r.ids<Health>()[row]));
    }
};

void test_component_combinations()
{
    checked_registry c{97};
    for (u32 i = 0; i < 5; i++)
        for (u32 combination = 0; combination < num_combinations; combination++)
            c.make(combination);
    c.check();
    while (!c.expected.empty())
    {
        c.erase(c.random_below((u32)c.expected.size()));
        c.check();
    }
    fm_assert(c.r.ids<Health>().isEmpty() && c.r.ids<Label>().isEmpty() && c.r.ids<Marked>().isEmpty());
}

void test_random_operations()
{
    checked_registry c{101};
    for (u32 i = 0; i < 10000; i++)
    {
        const auto num_objects = (u32)c.expected.size();
        const u32 kind = num_objects ? c.random_below(100) : 0;
        if (kind < 40)
            c.make(c.random_below(num_combinations));
        else if (kind < 75)
            c.erase(c.random_below(num_objects));
        else
            c.write_random_values(c.expected[c.random_below(num_objects)]);
        if (i % 64 == 63)
            c.check();
    }
    c.check();
    fm_assert(c.expected.size() > 100);
    // Erased objects' rows were reused.
    fm_assert(c.r.ids<Place>().size() < c.expected.size() + c.erased.size() / 2);
}

void test_erased_object()
{
    constexpr u32 num_objects = 12, erased_index = 5, combination = has_health|has_label;
    checked_registry c{103};
    for (u32 i = 0; i < num_objects; i++)
        c.make(combination);

    std::vector<const i32*> addresses;
    for (const auto& e : c.expected)
        addresses.push_back(&c.r.get<place_field::x>(e.id));

    const object_id old_id = c.expected[erased_index].id;
    c.r.erase_object(old_id);
    fm_assert(!c.r.is_alive(old_id));
    fm_assert(owned_number::num_allocated == (i32)num_objects - 1);
    for (u32 i = 0; i < num_objects; i++)
        if (i != erased_index)
        {
            fm_assert(c.r.is_alive(c.expected[i].id));
            fm_assert(&c.r.get<place_field::x>(c.expected[i].id) == addresses[i]);
        }

    const object_id new_id = c.r.make_object<Label>();
    fm_assert(new_id != old_id && (u32)new_id == (u32)old_id);
    fm_assert(!c.r.is_alive(old_id));
    check_combination(c.r, new_id, has_label);
    check_default_values(c.r, new_id, has_label);
}

void test_ids_of_no_object()
{
    registry r;
    fm_assert(!r.is_alive(0) && !r.is_alive(1) && !r.is_alive(~object_id{}));
    const object_id id = r.make_object<>();
    fm_assert(r.is_alive(id) && !r.is_alive(0) && !r.is_alive(id + 1) && !r.is_alive(id | u64{1} << 32));
}

void test_last_generation()
{
    constexpr u32 max = (u32)-1;
    registry r;
    auto id = r.make_object<Health>();
    const auto row = (u32)id;
    r.erase_object(id);
    Test::object_registry_access::set_generation(r, row, max - 2);

    for (const u32 generation : {max - 2, max - 1})
    {
        id = r.make_object<Health>();
        fm_assert(id == ((u64)generation << 32 | row));
        r.erase_object(id);
        fm_assert(!r.is_alive(id));
    }
    for (u32 i = 0; i < 20; i++)
    {
        id = r.make_object<Health>();
        fm_assert((u32)id != row && r.is_alive(id));
    }
    fm_assert(r.ids<Place>()[row] == 0);
}

void test_reserve()
{
    constexpr u32 num_objects = 300;
    registry r;
    const object_id first_id = r.make_object<>();
    r.reserve(num_objects);
    r.get<place_field::x>(first_id) = 107;
    const i32* const address = &r.get<place_field::x>(first_id);
    for (u32 i = 1; i < num_objects; i++)
        r.make_object<>();
    fm_assert(&r.get<place_field::x>(first_id) == address && *address == 107);
    r.reserve(1);
    fm_assert(&r.get<place_field::x>(first_id) == address);
}

} // namespace

} // namespace floormat::object_registry_test

namespace floormat {

void Test::test_object_registry()
{
    using namespace floormat::object_registry_test;
    test_component_combinations();
    test_random_operations();
    test_erased_object();
    test_ids_of_no_object();
    test_last_generation();
    test_reserve();
    fm_assert(owned_number::num_allocated == 0);
}

} // namespace floormat
