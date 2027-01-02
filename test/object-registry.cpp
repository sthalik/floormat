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

template<typename Registry, auto Enumerator, typename Handle, typename T>
constexpr inline bool is_get_type =
    std::is_same_v<decltype(std::declval<Registry&>().template get<Enumerator>(Handle{})), T>;

static_assert(is_get_type<registry, place_field::x, object_handle<>, i32&>);
static_assert(is_get_type<const registry, place_field::x, object_handle<Label>, const i32&>);
static_assert(is_get_type<registry, label_field::text, object_handle<Label>, String&>);
static_assert(is_get_type<const registry, label_field::text, object_handle<Health, Label>, const String&>);
static_assert(!std::is_copy_constructible_v<registry> && !std::is_copy_assignable_v<registry>);

template<auto Enumerator, typename Handle>
concept can_get = requires(registry& r, Handle object) { r.get<Enumerator>(object); };

static_assert(can_get<health_field::hit_points, object_handle<Health>>);
static_assert(!can_get<health_field::hit_points, object_handle<>>);
static_assert(!can_get<health_field::hit_points, object_handle<Label, Marked>>);
static_assert(!can_get<place_field::x, object_id>);

static_assert(std::is_convertible_v<object_handle<Health, Label>, object_handle<Label, Health>>);
static_assert(std::is_convertible_v<object_handle<Health, Label>, object_handle<Label>>);
static_assert(std::is_convertible_v<object_handle<Health>, object_handle<>>);
static_assert(!std::is_constructible_v<object_handle<Health>, object_handle<>>);
static_assert(!std::is_constructible_v<object_handle<Health, Label>, object_handle<Label>>);
static_assert(!std::is_constructible_v<object_handle<>, object_id>);
static_assert(!std::is_convertible_v<object_handle<>, object_id> && !std::is_convertible_v<object_handle<>, bool>);
static_assert(sizeof(object_handle<Health, Label>) == sizeof(object_id));
static_assert(std::is_trivially_copyable_v<object_handle<Health>>);

namespace {

constexpr u32 has_health = 1, has_label = 2, is_marked = 4, num_combinations = 8;

object_handle<> make_object(registry& r, u32 combination)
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

void check_combination(const registry& r, object_handle<> object, u32 combination)
{
    fm_assert(r.is_alive(object) && r.has_component<Place>(object) && r.has_component<Owner>(object));
    fm_assert(r.has_component<Health>(object) == !!(combination & has_health));
    fm_assert(r.has_component<Label>(object) == !!(combination & has_label));
    fm_assert(r.has_component<Marked>(object) == !!(combination & is_marked));

    constexpr u32 label_and_marked = has_label|is_marked;
    fm_assert(!!r.find_handle<Label, Marked>(object) == ((combination & label_and_marked) == label_and_marked));
}

void check_default_values(const registry& r, object_handle<> object)
{
    fm_assert(r.get<place_field::x>(object) == 0 && r.get<place_field::y>(object) == 0);
    fm_assert(!r.get<owner_field::number>(object).ptr);
    if (const auto h = r.find_handle<Health>(object))
        fm_assert(r.get<health_field::hit_points>(h) == 0 && r.get<health_field::regeneration>(h) == 0);
    if (const auto h = r.find_handle<Label>(object))
        fm_assert(r.get<label_field::text>(h).isEmpty());
}

struct expected_object
{
    object_handle<> object = {};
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
    std::vector<object_handle<>> erased;
    Random::xoshiro256starstar random;

    explicit checked_registry(u64 seed) { Random::seed(random, seed); }

    u32 random_below(u32 n) { return (u32)(Random::next(random) % n); }

    void write_random_values(expected_object& e)
    {
        const u64 value = Random::next(random);
        r.get<place_field::x>(e.object) = e.x = (i32)value;
        r.get<place_field::y>(e.object) = e.y = (i16)(value >> 32);
        r.get<owner_field::number>(e.object) = owned_number{e.number = value};
        if (const auto h = r.find_handle<Health>(e.object))
        {
            r.get<health_field::hit_points>(h) = e.hit_points = (u32)(value >> 16);
            r.get<health_field::regeneration>(h) = e.regeneration = (float)(value >> 48);
        }
        if (const auto h = r.find_handle<Label>(e.object))
        {
            e.text = Utility::format("text {}, longer than the small string buffer", value);
            r.get<label_field::text>(h) = e.text;
        }
    }

    void make(u32 combination)
    {
        const auto object = make_object(r, combination);
        fm_assert(object);
        check_combination(r, object, combination);
        check_default_values(r, object);
        auto& e = expected.emplace_back(expected_object{.object = object, .combination = combination});
        write_random_values(e);
    }

    void erase(u32 i)
    {
        erased.push_back(expected[i].object);
        r.erase_object(expected[i].object);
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
                fm_assert(r.find_handle<Component>(id).raw_object_id() == id);
                num_found++;
            }
        fm_assert(num_found == num_expected);
    }

    void check() const
    {
        for (const auto& e : expected)
        {
            check_combination(r, e.object, e.combination);
            fm_assert(r.get<place_field::x>(e.object) == e.x && r.get<place_field::y>(e.object) == e.y);
            fm_assert(*r.get<owner_field::number>(e.object).ptr == e.number);
            if (const auto h = r.find_handle<Health>(e.object))
                fm_assert(r.get<health_field::hit_points>(h) == e.hit_points &&
                          r.get<health_field::regeneration>(h) == e.regeneration);
            if (const auto h = r.find_handle<Label>(e.object))
                fm_assert(r.get<label_field::text>(h) == e.text);
        }
        for (const auto object : erased)
            fm_assert(!r.is_alive(object) && !r.find_handle<>(object.raw_object_id()));
        fm_assert(owned_number::num_allocated == (i32)expected.size());

        check_ids<Place>(0);
        check_ids<Health>(has_health);
        check_ids<Label>(has_label);
        check_ids<Marked>(is_marked);
        fm_assert(r.field_array<place_field::x>().size() == r.ids<Place>().size());
        fm_assert(r.field_array<health_field::hit_points>().size() == r.ids<Health>().size());
        for (u32 row = 0; row < r.ids<Health>().size(); row++)
            fm_assert(&r.field_array<health_field::hit_points>()[row] ==
                      &r.get<health_field::hit_points>(r.find_handle<Health>(r.ids<Health>()[row])));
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

void check_erased(const registry& r, object_handle<Health, Label> object)
{
    fm_assert(!r.is_alive(object) && !r.has_component<Place>(object) && !r.has_component<Label>(object));
    fm_assert(!r.find_handle<>(object) && !r.find_handle<Label>(object));
    fm_assert(!r.find_handle<>(object.raw_object_id()) && !r.find_handle<Label>(object.raw_object_id()));
}

void test_erased_object()
{
    constexpr u32 num_objects = 12, erased_index = 5, combination = has_health|has_label;
    checked_registry c{103};
    for (u32 i = 0; i < num_objects; i++)
        c.make(combination);

    std::vector<const i32*> addresses;
    for (const auto& e : c.expected)
        addresses.push_back(&c.r.get<place_field::x>(e.object));

    const auto erased = c.r.find_handle<Health, Label>(c.expected[erased_index].object);
    fm_assert(erased);
    c.r.erase_object(erased);
    check_erased(c.r, erased);
    fm_assert(owned_number::num_allocated == (i32)num_objects - 1);
    for (u32 i = 0; i < num_objects; i++)
        if (i != erased_index)
        {
            fm_assert(c.r.is_alive(c.expected[i].object));
            fm_assert(&c.r.get<place_field::x>(c.expected[i].object) == addresses[i]);
        }

    const auto next = c.r.make_object<Label>();
    fm_assert(next != erased && (u32)next.raw_object_id() == (u32)erased.raw_object_id());
    check_erased(c.r, erased);
    check_combination(c.r, next, has_label);
    check_default_values(c.r, next);
}

void test_handles()
{
    registry r;
    const object_handle<Health, Label> both = r.make_object<Health, Label>();
    const object_handle<Label, Health> reordered = both;
    const object_handle<Label> label = both;
    const object_handle<> object = label;
    fm_assert(both == reordered && both == label && both == object);
    fm_assert(r.find_handle<Health>(object) == both && r.find_handle<Health, Label>(object.raw_object_id()) == both);
    fm_assert(!r.find_handle<Marked>(object) && !r.find_handle<Health, Marked>(object));

    r.get<label_field::text>(reordered) = "abc";
    r.get<place_field::x>(label) = 109;
    fm_assert(r.get<label_field::text>(label) == "abc" && r.get<place_field::x>(object) == 109);

    const object_handle<Health> other = r.make_object<Health>();
    fm_assert(other != both && !r.find_handle<Label>(other));

    constexpr object_handle<Health> empty;
    fm_assert(!empty && empty.raw_object_id() == 0 && empty != other);
    fm_assert(!r.is_alive(empty) && !r.has_component<Health>(empty) && !r.find_handle<>(empty));
}

void test_ids_of_no_object()
{
    registry r;
    for (const object_id id : {object_id{0}, object_id{1}, ~object_id{0}})
        fm_assert(!r.find_handle<>(id));
    const object_id id = r.make_object<>().raw_object_id();
    fm_assert(r.find_handle<>(id));
    for (const object_id other : {object_id{0}, id + 1, id | u64{1} << 32})
        fm_assert(!r.find_handle<>(other));
}

void test_last_generation()
{
    constexpr u32 max = (u32)-1;
    registry r;
    auto object = r.make_object<Health>();
    const auto row = (u32)object.raw_object_id();
    r.erase_object(object);
    Test::object_registry_access::set_generation(r, row, max - 2);

    for (const u32 generation : {max - 2, max - 1})
    {
        object = r.make_object<Health>();
        fm_assert(object.raw_object_id() == ((u64)generation << 32 | row));
        r.erase_object(object);
        fm_assert(!r.is_alive(object));
    }
    for (u32 i = 0; i < 20; i++)
    {
        object = r.make_object<Health>();
        fm_assert((u32)object.raw_object_id() != row && r.is_alive(object));
    }
    fm_assert(r.ids<Place>()[row] == 0);
}

void test_reserve()
{
    constexpr u32 num_objects = 300;
    registry r;
    const auto first = r.make_object<>();
    r.reserve(num_objects);
    r.get<place_field::x>(first) = 107;
    const i32* const address = &r.get<place_field::x>(first);
    for (u32 i = 1; i < num_objects; i++)
        r.make_object<>();
    fm_assert(&r.get<place_field::x>(first) == address && *address == 107);
    r.reserve(1);
    fm_assert(&r.get<place_field::x>(first) == address);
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
    test_handles();
    test_ids_of_no_object();
    test_last_generation();
    test_reserve();
    fm_assert(owned_number::num_allocated == 0);
}

} // namespace floormat
