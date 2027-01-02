#include "app.hpp"
#include "ecs/component.hpp"
#include "entity/name-of.hpp"
#include "ecs/component-table.inl"
#include "random/random.hpp"
#include <type_traits>
#include <utility>
#include <vector>
#include <cr/ArrayView.h>
#include <cr/Format.h>
#include <cr/String.h>
#include <cr/StringView.h>
#include <cr/StridedArrayView.h>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace floormat::component_table_test {

enum class stats_field : u8 { level, hit_points, experience, alive };
enum class label_field : u8 { text, tracked };
enum class owner_field : u8 { name, number, locked };
enum class velocity_field : u8 { dx, dy };

struct counted
{
    static inline i32 num_live = 0;
    u64 value = 0;

    counted() noexcept { num_live++; }
    explicit counted(u64 value) noexcept : value{value} { num_live++; }
    counted(counted&& other) noexcept : value{other.value} { num_live++; }
    counted& operator=(counted&&) noexcept = default;
    ~counted() noexcept { num_live--; }
};

struct owned_number
{
    static inline i32 num_allocated = 0;
    static inline u32 num_moves = 0;
    u64* ptr = nullptr;

    owned_number() noexcept = default;
    explicit owned_number(u64 value) : ptr{new u64{value}} { num_allocated++; }
    owned_number(owned_number&& other) noexcept : ptr{std::exchange(other.ptr, nullptr)} { num_moves++; }
    owned_number& operator=(owned_number&& other) noexcept
    {
        std::swap(ptr, other.ptr);
        num_moves++;
        return *this;
    }
    ~owned_number() noexcept
    {
        if (ptr)
            num_allocated--;
        delete ptr;
    }
};

using level_field = field<stats_field::level, u8>;
using hit_points_field = field<stats_field::hit_points, u32>;
using experience_field = field<stats_field::experience, u64>;
using alive_field = field<stats_field::alive, bool>;
using text_field = field<label_field::text, String>;
using tracked_field = field<label_field::tracked, counted>;
using name_field = field<owner_field::name, String>;
using number_field = field<owner_field::number, owned_number>;
using locked_field = field<owner_field::locked, bool>;

// Each namespace has Stats, Label and Owner with the same fields, put into different arrays.
namespace separate { struct Stats; struct Label; struct Owner; }
namespace reordered { struct Stats; struct Label; struct Owner; }
namespace interleaved { struct Stats; struct Label; struct Owner; }
namespace mixed { struct Stats; struct Label; struct Owner; }
struct Marked;
struct Velocity;

} // namespace floormat::component_table_test

namespace floormat {

template<> constexpr inline bool is_trivially_relocatable<component_table_test::owned_number> = true;

template<> struct component_fields<component_table_test::separate::Stats>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<level_field, hit_points_field, experience_field, alive_field>{};
    }
};

template<> struct component_fields<component_table_test::separate::Label>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<text_field, tracked_field>{};
    }
};

template<> struct component_fields<component_table_test::separate::Owner>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<name_field, number_field, locked_field>{};
    }
};

template<> struct component_fields<component_table_test::reordered::Stats>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<experience_field, alive_field, hit_points_field, level_field>{};
    }
};

template<> struct component_fields<component_table_test::reordered::Label>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<tracked_field, text_field>{};
    }
};

template<> struct component_fields<component_table_test::reordered::Owner>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<locked_field, number_field, name_field>{};
    }
};

template<> struct component_fields<component_table_test::interleaved::Stats>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<interleaved_fields<level_field, hit_points_field, experience_field, alive_field>>{};
    }
};

template<> struct component_fields<component_table_test::interleaved::Label>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<interleaved_fields<tracked_field, text_field>>{};
    }
};

template<> struct component_fields<component_table_test::interleaved::Owner>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<interleaved_fields<number_field, name_field, locked_field>>{};
    }
};

template<> struct component_fields<component_table_test::mixed::Stats>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<experience_field, interleaved_fields<alive_field, hit_points_field, level_field>>{};
    }
};

template<> struct component_fields<component_table_test::mixed::Label>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<tracked_field, text_field>{};
    }
};

template<> struct component_fields<component_table_test::mixed::Owner>
{
    static consteval auto fields()
    {
        using namespace component_table_test;
        return field_list<interleaved_fields<name_field, number_field>, locked_field>{};
    }
};

template<> struct component_fields<component_table_test::Marked>
{
    static consteval auto fields()
    {
        return field_list<>{};
    }
};

template<> struct component_fields<component_table_test::Velocity>
{
    static consteval auto fields()
    {
        using enum component_table_test::velocity_field;
        return field_list<
            field<dx, i16>,
            field<dy, float>>{};
    }
};

} // namespace floormat

namespace floormat::component_table_test {

using separate_table = component_table<separate::Stats, separate::Label, separate::Owner, Marked>;
using reordered_table = component_table<Marked, reordered::Owner, reordered::Stats, reordered::Label>;
using interleaved_table = component_table<interleaved::Label, Marked, interleaved::Owner, interleaved::Stats>;
using mixed_table = component_table<mixed::Owner, mixed::Label, Marked, mixed::Stats>;

static_assert(std::is_same_v<component_table<Marked, Velocity>, component_table<Velocity, Marked>>);
static_assert(std::is_same_v<mixed_table, component_table<mixed::Stats, Marked, mixed::Label, mixed::Owner>>);
static_assert(!std::is_same_v<mixed_table, component_table<mixed::Stats, Marked, mixed::Label>>);
static_assert(!std::is_same_v<separate_table, reordered_table>);

static_assert(has_distinct_fields<>);
static_assert(has_distinct_fields<level_field>);
static_assert(has_distinct_fields<alive_field, interleaved_fields<level_field, hit_points_field>, text_field>);
static_assert(!has_distinct_fields<level_field, alive_field, level_field>);
static_assert(!has_distinct_fields<level_field, field<stats_field::level, u32>>);
static_assert(!has_distinct_fields<level_field, interleaved_fields<alive_field, level_field>>);
static_assert(!has_distinct_fields<interleaved_fields<alive_field, level_field, alive_field>>);

static_assert(has_one_field_enum<>);
static_assert(has_one_field_enum<alive_field, interleaved_fields<level_field, hit_points_field>>);
static_assert(!has_one_field_enum<level_field, tracked_field>);
static_assert(!has_one_field_enum<level_field, interleaved_fields<alive_field, tracked_field>>);

static_assert(std::is_same_v<field_type<stats_field::level, separate::Stats, Marked, Velocity>, u8>);
static_assert(std::is_same_v<field_type<stats_field::hit_points, Velocity, mixed::Stats>, u32>);
static_assert(std::is_same_v<field_type<stats_field::experience, mixed::Stats, mixed::Label>, u64>);
static_assert(std::is_same_v<field_type<label_field::text, interleaved::Stats, interleaved::Label>, String>);
static_assert(std::is_same_v<field_type<label_field::tracked, reordered::Label, Velocity>, counted>);
static_assert(std::is_same_v<field_type<velocity_field::dx, separate::Stats, Marked, Velocity>, i16>);
static_assert(std::is_same_v<field_type<velocity_field::dy, Velocity>, float>);

template<typename Table, auto Enumerator>
using field_array_type = decltype(std::declval<Table&>().template field_array<Enumerator>());

static_assert(std::is_same_v<field_array_type<separate_table, label_field::text>, ArrayView<String>>);
static_assert(std::is_same_v<field_array_type<const separate_table, label_field::text>, ArrayView<const String>>);
static_assert(std::is_same_v<field_array_type<separate_table, stats_field::alive>, ArrayView<bool>>);
static_assert(std::is_same_v<field_array_type<const separate_table, stats_field::alive>, ArrayView<const bool>>);
static_assert(std::is_same_v<field_array_type<interleaved_table, stats_field::level>, StridedArrayView1D<u8>>);
static_assert(std::is_same_v<field_array_type<const interleaved_table, stats_field::level>,
                             StridedArrayView1D<const u8>>);
static_assert(std::is_same_v<field_array_type<interleaved_table, stats_field::alive>, StridedArrayView1D<bool>>);
static_assert(std::is_same_v<field_array_type<mixed_table, stats_field::hit_points>, StridedArrayView1D<u32>>);
static_assert(std::is_same_v<field_array_type<mixed_table, stats_field::experience>, ArrayView<u64>>);
static_assert(std::is_same_v<field_array_type<mixed_table, owner_field::locked>, ArrayView<bool>>);
static_assert(std::is_same_v<field_array_type<reordered_table, stats_field::level>, ArrayView<u8>>);
static_assert(std::is_same_v<field_array_type<reordered_table, stats_field::alive>, ArrayView<bool>>);

template<typename Table, typename Tracked, typename HitPoints, typename Alive>
constexpr inline bool has_returned_types =
    std::is_same_v<decltype(std::declval<Table&>().template get<stats_field::hit_points>(0)), HitPoints> &&
    std::is_same_v<decltype(std::declval<Table&>()[0].template get<stats_field::hit_points>()), HitPoints> &&
    std::is_same_v<decltype(std::declval<Table&>()[0].template get<label_field::tracked>()), Tracked> &&
    std::is_same_v<decltype(std::declval<Table&>()[0].template get<stats_field::alive>()), Alive>;

template<typename Table>
constexpr inline bool is_table_interface_correct =
    has_returned_types<Table, counted&, u32&, bool&> &&
    has_returned_types<const Table, const counted&, const u32&, const bool&> &&
    !std::is_copy_constructible_v<Table> && !std::is_copy_assignable_v<Table> &&
    std::is_nothrow_move_constructible_v<Table> && std::is_nothrow_move_assignable_v<Table>;

static_assert(is_table_interface_correct<separate_table>);
static_assert(is_table_interface_correct<interleaved_table>);
static_assert(is_table_interface_correct<mixed_table>);
static_assert(is_table_interface_correct<reordered_table>);

static_assert(is_trivially_relocatable<u32> && is_trivially_relocatable<String> && !is_trivially_relocatable<counted>);

static_assert(enumerator_name<label_field::tracked> == "tracked"_s);

namespace {

struct random_source
{
    Random::xoshiro256starstar state;

    explicit random_source(u64 seed) { Random::seed(state, seed); }
    u64 next() { return Random::next(state); }
    u32 below(u32 n) { return (u32)(next() % n); }
    bool flip() { return next() >> 63; }

    String text()
    {
        const u64 number = next();
        return flip() ? Utility::format("{}", (u16)number)
                      : Utility::format("random text {}, longer than the small string buffer", number);
    }
};

struct expected_row
{
    object_id id;
    u8 level;
    u32 hit_points;
    u64 experience;
    bool is_alive;
    String text;
    u64 tracked;
    String name;
    u64 number;
    bool is_locked;
};

expected_row random_row(object_id id, random_source& random)
{
    return {
        id, (u8)random.next(), (u32)random.next(), random.next(), random.flip(),
        random.text(), random.next(),
        random.text(), random.next(), random.flip(),
    };
}

template<typename Table>
struct checked_table
{
    Table table;
    std::vector<expected_row> expected;

    void insert(expected_row e)
    {
        const u32 num_moves = owned_number::num_moves;
        const u32 row = table.insert_row(e.id);
        fm_assert(owned_number::num_moves == num_moves);
        fm_assert(row == expected.size());
        check_default_values(row);
        set_values(row, e);
        expected.push_back(move(e));
    }

    void check_default_values(u32 row) const
    {
        const Table& t = table;
        fm_assert(t.template get<stats_field::level>(row) == 0);
        fm_assert(t.template get<stats_field::hit_points>(row) == 0);
        fm_assert(t.template get<stats_field::experience>(row) == 0);
        fm_assert(!t.template get<stats_field::alive>(row));
        fm_assert(t.template get<label_field::text>(row).isEmpty());
        fm_assert(t.template get<label_field::tracked>(row).value == 0);
        fm_assert(t.template get<owner_field::name>(row).isEmpty());
        fm_assert(!t.template get<owner_field::number>(row).ptr);
        fm_assert(!t.template get<owner_field::locked>(row));
    }

    void set_values(u32 row, const expected_row& e)
    {
        table.template get<stats_field::level>(row) = e.level;
        table[row].template get<stats_field::hit_points>() = e.hit_points;
        table.template get<stats_field::experience>(row) = e.experience;
        table.template get<stats_field::alive>(row) = e.is_alive;
        table.template get<label_field::text>(row) = e.text;
        table[row].template get<label_field::tracked>() = counted{e.tracked};
        table[row].template get<owner_field::name>() = e.name;
        table.template get<owner_field::number>(row) = owned_number{e.number};
        table[row].template get<owner_field::locked>() = e.is_locked;
    }

    void insert_random_rows(u32 count, object_id first_id, u64 seed)
    {
        auto random = random_source{seed};
        for (u32 i = 0; i < count; i++)
            insert(random_row(first_id + i, random));
    }

    void erase(u32 row)
    {
        const u32 num_moves = owned_number::num_moves;
        table.erase_row(row);
        fm_assert(owned_number::num_moves == num_moves);
        remove_expected(row);
    }

    void move_row_to(checked_table& dst, u32 row)
    {
        const u32 num_moves = owned_number::num_moves;
        const u32 dst_row = table.move_row_to(dst.table, row);
        fm_assert(owned_number::num_moves == num_moves);
        fm_assert(dst_row == dst.expected.size());
        dst.expected.push_back(move(expected[row]));
        remove_expected(row);
    }

    void remove_expected(u32 row)
    {
        if (row != expected.size() - 1)
            expected[row] = move(expected.back());
        expected.pop_back();
    }

    void check() const
    {
        fm_assert(table.size() == expected.size() && table.empty() == expected.empty());
        const auto levels = table.template field_array<stats_field::level>();
        const auto alive = table.template field_array<stats_field::alive>();
        const auto locked = table.template field_array<owner_field::locked>();
        fm_assert(levels.size() == expected.size());
        fm_assert(alive.size() == expected.size() && locked.size() == expected.size());

        for (u32 row = 0; row < table.size(); row++)
        {
            const expected_row& e = expected[row];
            fm_assert(table.ids()[row] == e.id && table[row].id() == e.id);
            fm_assert(table.template get<stats_field::level>(row) == e.level && levels[row] == e.level);
            fm_assert(table.template get<stats_field::hit_points>(row) == e.hit_points);
            fm_assert(table.template get<stats_field::experience>(row) == e.experience);
            fm_assert(table.template get<stats_field::alive>(row) == e.is_alive && alive[row] == e.is_alive);
            fm_assert(table.template get<label_field::text>(row) == e.text);
            fm_assert(table.template get<label_field::tracked>(row).value == e.tracked);
            fm_assert(table.template get<owner_field::name>(row) == e.name);
            fm_assert(*table.template get<owner_field::number>(row).ptr == e.number);
            fm_assert(table.template get<owner_field::locked>(row) == e.is_locked && locked[row] == e.is_locked);
        }
    }
};

struct live_counts
{
    const i32 num_counted = counted::num_live, num_owned = owned_number::num_allocated;

    void check_added(u32 num_rows) const
    {
        fm_assert(counted::num_live == num_counted + (i32)num_rows);
        fm_assert(owned_number::num_allocated == num_owned + (i32)num_rows);
    }
};

template<typename Table>
void test_erase_row()
{
    const live_counts counts;
    checked_table<Table> t;
    t.insert_random_rows(100, 1, 29);
    t.check();
    counts.check_added(100);

    const auto erase_and_check = [&](u32 row) {
        const u32 last = t.table.size() - 1;
        const object_id last_id = t.table.ids()[last];
        t.erase(row);
        fm_assert(t.table.size() == last);
        fm_assert(row == last || t.table.ids()[row] == last_id);
        t.check();
        counts.check_added(last);
    };
    erase_and_check(0);
    erase_and_check(t.table.size() / 2);
    while (!t.table.empty())
        erase_and_check(t.table.size() - 1);
    t.insert_random_rows(20, 1, 31);
    t.check();
}

template<typename Table>
void test_reset_row()
{
    constexpr u32 num_rows = 23;
    const live_counts counts;
    checked_table<Table> t;
    t.insert_random_rows(num_rows, 1, 83);
    auto random = random_source{89};
    for (const u32 row : {0u, 11u, num_rows - 1})
    {
        const u32 num_moves = owned_number::num_moves;
        t.table.reset_row(row);
        fm_assert(owned_number::num_moves == num_moves);
        fm_assert(t.table.size() == num_rows && t.table.ids()[row] == 0);
        t.check_default_values(row);
        fm_assert(counted::num_live == counts.num_counted + (i32)num_rows);
        fm_assert(owned_number::num_allocated == counts.num_owned + (i32)num_rows - 1);

        t.expected[row] = random_row(1000 + row, random);
        t.table.set_id(row, t.expected[row].id);
        t.set_values(row, t.expected[row]);
        t.check();
        counts.check_added(num_rows);
    }
}

template<typename Table>
void test_move_row_to()
{
    const live_counts counts;
    checked_table<Table> a, b;
    a.insert_random_rows(60, 1, 37);
    b.insert_random_rows(5, 1001, 41);
    auto random = random_source{43};
    while (!a.table.empty())
    {
        a.move_row_to(b, random.below(a.table.size()));
        a.check();
        b.check();
        counts.check_added(65);
    }
}

template<auto Enumerator, typename Table>
void check_field_reference(Table& table, u32 row)
{
    const Table& const_table = table;
    fm_assert(&table[row].template get<Enumerator>() == &table.template field_array<Enumerator>()[row]);
    fm_assert(&const_table[row].template get<Enumerator>() == &const_table.template field_array<Enumerator>()[row]);
}

template<typename Table>
void test_references()
{
    checked_table<Table> t;
    t.insert_random_rows(50, 1, 47);
    for (u32 row = 0; row < t.table.size(); row++)
    {
        check_field_reference<stats_field::level>(t.table, row);
        check_field_reference<stats_field::hit_points>(t.table, row);
        check_field_reference<stats_field::experience>(t.table, row);
        check_field_reference<stats_field::alive>(t.table, row);
        check_field_reference<label_field::text>(t.table, row);
        check_field_reference<label_field::tracked>(t.table, row);
        check_field_reference<owner_field::name>(t.table, row);
        check_field_reference<owner_field::number>(t.table, row);
        check_field_reference<owner_field::locked>(t.table, row);
    }
    for (u32 row = 0; row < t.table.size(); row += 3)
    {
        expected_row& e = t.expected[row];
        e.is_alive = !e.is_alive;
        t.table[row].template get<stats_field::alive>() = e.is_alive;
        t.check();
        e.is_locked = !e.is_locked;
        t.table.template get<owner_field::locked>(row) = e.is_locked;
        t.check();
    }
}

template<typename Table>
void test_lifetime()
{
    const live_counts counts;
    {
        checked_table<Table> a;
        a.insert_random_rows(50, 1, 53);
        {
            checked_table<Table> b{move(a.table), move(a.expected)};
            fm_assert(a.table.empty());
            b.check();
            counts.check_added(50);
        }
        counts.check_added(0);
        a.expected.clear();
        a.insert_random_rows(21, 1, 59);
        a.check();

        checked_table<Table> c;
        c.insert_random_rows(34, 1001, 61);
        c.table = move(a.table);
        c.expected = move(a.expected);
        c.check();
        a.table.clear();
        a.expected.clear();
        counts.check_added(21);
        a.insert_random_rows(40, 2001, 67);
        a.check();
        c.check();
    }
    counts.check_added(0);

    checked_table<Table> t;
    t.table.reserve(100);
    t.insert_random_rows(30, 1, 71);
    t.table.reserve(200);
    t.check();
    t.table.clear();
    t.expected.clear();
    t.check();
    counts.check_added(0);
    t.insert_random_rows(30, 1, 73);
    t.check();
}

template<typename Table>
void test_random_operations()
{
    const live_counts counts;
    auto random = random_source{79};
    checked_table<Table> tables[2];
    object_id next_id = 1;

    for (u32 i = 0; i < 10000; i++)
    {
        const u32 k = random.below(2);
        checked_table<Table>& t = tables[k];
        const u32 kind = t.table.empty() ? 0 : random.below(100);
        const u32 row = t.table.empty() ? 0 : random.below(t.table.size());

        if (kind < 32)
            t.insert(random_row(next_id++, random));
        else if (kind < 60)
            t.erase(row);
        else if (kind < 80)
            t.move_row_to(tables[1 - k], row);
        else
        {
            expected_row& e = t.expected[row];
            switch (random.below(5))
            {
            case 0: t.table.template get<stats_field::level>(row) = e.level = (u8)random.next(); break;
            case 1: t.table.template get<stats_field::alive>(row) = e.is_alive = random.flip(); break;
            case 2: t.table.template get<label_field::text>(row) = e.text = random.text(); break;
            case 3: t.table.template get<label_field::tracked>(row).value = e.tracked = random.next(); break;
            case 4: t.table.template get<owner_field::number>(row) = owned_number{e.number = random.next()}; break;
            default: fm_assert(false);
            }
        }

        counts.check_added(tables[0].table.size() + tables[1].table.size());
        if (i % 64 == 63)
        {
            tables[0].check();
            tables[1].check();
        }
    }
    tables[0].check();
    tables[1].check();
}

void test_order_of_interleaved_fields()
{
    mixed_table table;
    table.insert_row(1);
    table.insert_row(2);
    const auto address = [](const auto& value) { return reinterpret_cast<const char*>(&value); };
    const auto alive = table.field_array<stats_field::alive>();
    const auto hit_points = table.field_array<stats_field::hit_points>();
    const auto level = table.field_array<stats_field::level>();
    for (u32 row = 0; row < 2; row++)
    {
        fm_assert(address(alive[row]) < address(hit_points[row]));
        fm_assert(address(hit_points[row]) < address(level[row]));
    }
    fm_assert(address(level[0]) < address(alive[1]));
}

void test_alignment()
{
    separate_table table;
    const auto is_aligned = [](auto array) { return (uintptr_t)array.data() % 64 == 0; };
    for (u32 i = 0; i < 200; i++)
    {
        table.insert_row(i);
        fm_assert(is_aligned(table.ids()));
        fm_assert(is_aligned(table.field_array<stats_field::level>()));
        fm_assert(is_aligned(table.field_array<stats_field::hit_points>()));
        fm_assert(is_aligned(table.field_array<stats_field::alive>()));
        fm_assert(is_aligned(table.field_array<label_field::text>()));
        fm_assert(is_aligned(table.field_array<label_field::tracked>()));
    }
}

#if fm_ASAN
void test_poisoned_rows()
{
    constexpr u32 capacity = 20;
    separate_table a, b;
    a.reserve(capacity);
    b.reserve(capacity);
    const auto check = [](separate_table& table) {
        const auto levels = table.field_array<stats_field::level>();
        const auto names = table.field_array<label_field::text>();
        const bool is_full = table.size() == capacity;
        fm_assert(__asan_region_is_poisoned(levels.data(), capacity) == (is_full ? nullptr : levels.end()));
        fm_assert(__asan_region_is_poisoned(names.data(), capacity * sizeof(String)) ==
                  (is_full ? nullptr : (void*)names.end()));
    };
    for (u32 i = 0; i < capacity; i++)
    {
        check(a);
        a.insert_row(i);
    }
    while (a.size() > 2)
    {
        check(a);
        check(b);
        a.move_row_to(b, 1);
        check(a);
        a.erase_row(0);
    }
    a.clear();
    check(a);
}
#endif

template<typename Table>
void test_table()
{
    test_erase_row<Table>();
    test_reset_row<Table>();
    test_move_row_to<Table>();
    test_references<Table>();
    test_lifetime<Table>();
    test_random_operations<Table>();
}

} // namespace

} // namespace floormat::component_table_test

namespace floormat {

void Test::test_component_table()
{
    using namespace floormat::component_table_test;
    test_order_of_interleaved_fields();
    test_alignment();
#if fm_ASAN
    test_poisoned_rows();
#endif
    test_table<separate_table>();
    test_table<reordered_table>();
    test_table<interleaved_table>();
    test_table<mixed_table>();
}

} // namespace floormat
