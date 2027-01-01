#include "app.hpp"
#include "compat/assert.hpp"
#include "compat/variant.h"

namespace floormat {

namespace {

struct idle_state { int time; };

// Moving from it leaves -1, so a value read after it was moved away fails the tests.
struct walking_state
{
    int n;

    constexpr explicit walking_state(int n) noexcept: n{n} {}
    constexpr walking_state(walking_state&& other) noexcept: n{other.n} { other.n = -1; }
};

struct fleeing_state { walking_state next; };

using moving_state = variant<walking_state, fleeing_state>;
using nested_state = variant<idle_state, moving_state>;

// A header that holds a variant includes only variant.h, so these checks come before variant.hpp is included.
struct npc { nested_state state; };
static_assert(!std::is_copy_constructible_v<npc> && !std::is_copy_assignable_v<npc>);
static_assert(std::is_nothrow_move_constructible_v<npc> && std::is_nothrow_move_assignable_v<npc>);

} // namespace

} // namespace floormat

#include "compat/variant.inl"
#include <cr/Array.h>
#include <cr/Optional.h>
#include <cr/Pointer.h>
#include <utility>

namespace floormat {

namespace {

static_assert(!std::is_copy_constructible_v<moving_state>);
static_assert(!std::is_copy_assignable_v<moving_state>);
static_assert(!std::is_constructible_v<moving_state, walking_state&>);
static_assert(!std::is_assignable_v<moving_state&, walking_state&>);
static_assert(!std::is_constructible_v<variant<int, char>, short>);
static_assert(!std::is_default_constructible_v<moving_state>);
static_assert(!std::is_constructible_v<moving_state, idle_state>);
static_assert(std::is_nothrow_move_constructible_v<moving_state>);
static_assert(std::is_nothrow_move_assignable_v<moving_state>);

struct flags_a { u8 x : 3; u8 y : 1; };
struct flags_b { u8 x : 7; };
using small_variant = variant<monostate, flags_a, flags_b>;

static_assert(sizeof(small_variant) == 2);
static_assert(std::is_trivially_copyable_v<small_variant>);
static_assert(std::is_trivially_destructible_v<small_variant>);
static_assert(std::is_trivially_copyable_v<variant<int, float, char, short, long>>);
static_assert(!std::is_trivially_copyable_v<moving_state>);

constexpr bool test_assign_from_current_alternative()
{
    moving_state v{fleeing_state{walking_state{5}}};
    v = move(v.get_if<fleeing_state>()->next);
    fm_assert(v.get_if<walking_state>()->n == 5);

    v = fleeing_state{walking_state{7}};
    v.emplace<walking_state>(move(v.get_if<fleeing_state>()->next));
    fm_assert(v.get_if<walking_state>()->n == 7);

    auto& self = v;
    v = move(self);
    fm_assert(v.get_if<walking_state>()->n == 7);
    return true;
}

constexpr int get_number(nested_state& state)
{
    return visit(overloaded {
        [](idle_state& s) { return s.time; },
        [](moving_state& s) {
            return visit(overloaded {
                [](walking_state& w) { return w.n; },
                [](fleeing_state& f) { return f.next.n * 100; },
            }, s);
        },
    }, state);
}

constexpr bool test_nested()
{
    nested_state v{moving_state{fleeing_state{walking_state{11}}}};
    fm_assert(get_number(v) == 1100);

    auto& moving = *v.get_if<moving_state>();
    moving = move(moving.get_if<fleeing_state>()->next);
    fm_assert(get_number(v) == 11);

    nested_state other = move(v);
    fm_assert(get_number(v) == -1);
    fm_assert(get_number(other) == 11);
    other = idle_state{13};
    fm_assert(get_number(other) == 13);
    v = move(other);
    fm_assert(get_number(v) == 13);
    return true;
}

constexpr bool test_visit_returning_next_state()
{
    moving_state v{walking_state{17}};
    const auto update = [](moving_state& state) {
        state = visit<moving_state>(overloaded {
            [](walking_state& w) { return fleeing_state{walking_state{w.n + 2}}; },
            [](fleeing_state& f) { return walking_state{f.next.n * 3}; },
        }, state);
    };
    update(v);
    fm_assert(v.get_if<fleeing_state>()->next.n == 19);
    fm_assert(!v.get_if<walking_state>());
    update(v);
    fm_assert(v.get_if<walking_state>()->n == 57);
    return true;
}

constexpr bool test_visit_value_categories()
{
    using number = variant<int, long>;
    const auto get_category = []<typename T>(T&&) {
        return std::is_same_v<T, int&> ? 1 : std::is_same_v<T, const int&> ? 2 : std::is_same_v<T, int> ? 3 :
               std::is_same_v<T, const int> ? 4 : std::is_same_v<T, long> ? 5 : 6;
    };
    number v{23};
    const number c{29};
    fm_assert(visit(get_category, v) == 1);
    fm_assert(visit(get_category, c) == 2);
    fm_assert(visit(get_category, move(v)) == 3);
    fm_assert(visit(get_category, move(c)) == 4);
    fm_assert(visit(get_category, number{31L}) == 5);
    return true;
}

constexpr bool test_visit_return_type()
{
    variant<int> v{37};
    visit([](int& x) -> int& { return x; }, v) = 41;
    fm_assert(*v.get_if<int>() == 41);

    int num_calls = 0;
    visit<void>([&](int) { return ++num_calls; }, v);
    fm_assert(num_calls == 1);

    const auto x = visit<long>([](int x) { return x; }, v);
    static_assert(std::is_same_v<decltype(x), const long>);
    fm_assert(x == 41);
    return true;
}

struct in_cover { int spot; };
struct crouching_state : in_cover {};
struct peeking_state : in_cover {};

constexpr bool test_base_class_handler()
{
    using state = variant<idle_state, crouching_state, peeking_state>;
    const auto get_spot = overloaded {
        [](const idle_state&) { return -1; },
        [](const in_cover& s) { return s.spot; },
        [](const peeking_state& s) { return s.spot * 10; },
    };
    fm_assert(visit(get_spot, state{idle_state{3}}) == -1);
    fm_assert(visit(get_spot, state{crouching_state{{43}}}) == 43);
    fm_assert(visit(get_spot, state{peeking_state{{47}}}) == 470);
    return true;
}

struct machine : variant<idle_state, peeking_state> { using variant::variant; };

constexpr bool test_derived_class()
{
    machine m{idle_state{3}};
    m = peeking_state{{5}};
    fm_assert(visit(overloaded {
        [](idle_state& s) { return s.time; },
        [](peeking_state& s) { return s.spot; },
    }, m) == 5);
    return true;
}

template<typename F, typename T> constexpr inline bool is_handler_for = detail::variant::is_handler_for<F, T>;

using int_handler = decltype([](int) {});
using rvalue_handler = decltype([](int&&) {});
using generic_handler = decltype([](auto&&) {});

static_assert(is_handler_for<int_handler, int&> && is_handler_for<int_handler, const char&>);
static_assert(!is_handler_for<int_handler, int*&>);
static_assert(is_handler_for<rvalue_handler, int&&> && !is_handler_for<rvalue_handler, int&>);
static_assert(is_handler_for<generic_handler, int&>);
static_assert(is_handler_for<decltype([](in_cover) {}), peeking_state&>);
static_assert(!is_handler_for<decltype([](peeking_state&) {}), const peeking_state&>);
// The handlers would build a moving_state from the walking_state.
static_assert(!is_handler_for<decltype([](moving_state) {}), walking_state&&>);
static_assert(!is_handler_for<decltype([](const moving_state&) {}), walking_state&&>);

constexpr bool test_equality()
{
    using value = variant<monostate, int, char>;
    fm_assert(value{} == value{});
    fm_assert(value{53} == value{53});
    fm_assert(value{53} != value{59});
    fm_assert(value{'5'} != value{53});
    fm_assert(value{} != value{0});
    return true;
}

// Has no assignment operator.
struct const_member { const int x; };

template<typename V> concept HasGetIf = requires(V&& v) { forward<V>(v).template get_if<int>(); };

static_assert(HasGetIf<variant<int>&> && HasGetIf<const variant<int>&>);
static_assert(!HasGetIf<variant<int>> && !HasGetIf<const variant<int>>);

struct not_copy_assignable
{
    int x;
    constexpr explicit not_copy_assignable(int x) noexcept: x{x} {}
    constexpr not_copy_assignable(const not_copy_assignable&) = default;
    [[maybe_unused]] not_copy_assignable& operator=(not_copy_assignable&&) = default;
};

constexpr bool test_alternative_without_copy_assignment()
{
    using value = variant<not_copy_assignable, int>;
    value a{not_copy_assignable{127}};
    const value b{not_copy_assignable{131}};
    a = b;
    fm_assert(a.get_if<not_copy_assignable>()->x == 131);
    return true;
}

struct explicitly_movable
{
    int x;
    constexpr explicit explicitly_movable(int x) noexcept: x{x} {}
    constexpr explicit explicitly_movable(explicitly_movable&& other) noexcept: x{other.x} {}
};

constexpr bool test_explicit_move_constructor()
{
    using value = variant<explicitly_movable, int>;
    value a{73};
    a = value{explicitly_movable{79}};
    fm_assert(a.get_if<explicitly_movable>()->x == 79);
    return true;
}

constexpr bool test_alternative_without_assignment()
{
    using value = variant<const_member, int>;
    value a{const_member{61}};
    const value b{const_member{67}};
    a = b;
    fm_assert(a.get_if<const_member>()->x == 67);
    a = value{const_member{71}};
    fm_assert(a.get_if<const_member>()->x == 71);
    return true;
}

template<u32 N> struct numbered { u32 value; };

template<u32... Ns>
constexpr bool test_num_alternatives(std::integer_sequence<u32, Ns...>)
{
    using V = variant<numbered<Ns>...>;
    static_assert(V::num_alternatives == sizeof...(Ns));
    static_assert(((V::template index_of<numbered<Ns>> == Ns) && ...));
    V v;
    fm_assert(v.index() == 0);
    const auto test_alternative = [&]<u32 N>(numbered<N>) {
        constexpr u32 value = N * 73 + 1;
        fm_assert(v.template emplace<numbered<N>>(value).value == value);
        fm_assert(v.index() == N);
        fm_assert(visit([](const auto& x) { return x.value; }, v) == value);
        const V copy = v;
        fm_assert(get_if<numbered<N>>(&copy)->value == value);
    };
    (test_alternative(numbered<Ns>{}), ...);
    return true;
}

template<u32 N> constexpr bool test_num_alternatives()
{
    return test_num_alternatives(std::make_integer_sequence<u32, N>{});
}

// Counts its live instances in *num_live.
template<u32 N>
struct counted
{
    int* num_live;
    int value;

    constexpr counted(int* num_live, int value): num_live{num_live}, value{value} { ++*num_live; }
    constexpr counted(const counted& other): num_live{other.num_live}, value{other.value} { ++*num_live; }
    constexpr counted(counted&& other) noexcept: num_live{other.num_live}, value{other.value} { ++*num_live; }
    counted& operator=(const counted&) = delete;
    constexpr ~counted() { --*num_live; }
    constexpr bool operator==(const counted& other) const { return value == other.value; }
};

template<u32... Ns>
constexpr bool test_num_live_instances(std::integer_sequence<u32, Ns...>)
{
    using V = variant<counted<Ns>...>;
    static_assert(std::is_copy_constructible_v<V> && !std::is_trivially_destructible_v<V>);
    int num_live = 0;
    const auto test_alternative = [&]<u32 N>(std::integral_constant<u32, N>) {
        using T = counted<N>;
        using U = counted<(N + 1) % sizeof...(Ns)>;
        V a{T{&num_live, 79}};
        V b = a;
        fm_assert(num_live == 2 && a == b);
        b = U{&num_live, 79};
        fm_assert(num_live == 2 && a != b);
        b = a;
        fm_assert(num_live == 2 && a == b);
        b.template emplace<T>(&num_live, 83);
        fm_assert(num_live == 2 && a != b);
        a = V{U{&num_live, 89}};
        a = move(b);
        fm_assert(num_live == 2 && get_if<T>(&a)->value == 83);
        const V& self = a;
        a = self;
        a = *get_if<T>(&self);
        fm_assert(num_live == 2 && get_if<T>(&a)->value == 83);
        const V c = move(a);
        fm_assert(num_live == 3 && visit([](const auto& x) { return x.value; }, c) == 83);
    };
    ((test_alternative(std::integral_constant<u32, Ns>{}), fm_assert(num_live == 0)), ...);
    return true;
}

template<u32 N> constexpr bool test_num_live_instances()
{
    return test_num_live_instances(std::make_integer_sequence<u32, N>{});
}

constexpr bool (*constexpr_tests[])() = {
    test_assign_from_current_alternative,
    test_nested,
    test_visit_returning_next_state,
    test_visit_value_categories,
    test_visit_return_type,
    test_base_class_handler,
    test_derived_class,
    test_equality,
    test_alternative_without_copy_assignment,
    test_explicit_move_constructor,
    test_alternative_without_assignment,
    test_num_alternatives<1>,
    test_num_alternatives<4>,
    test_num_alternatives<5>,
    test_num_alternatives<16>,
    test_num_alternatives<17>,
    test_num_alternatives<32>,
    test_num_alternatives<33>,
    test_num_alternatives<255>,
    test_num_live_instances<2>,
    test_num_live_instances<4>,
    test_num_live_instances<5>,
    test_num_live_instances<16>,
    test_num_live_instances<17>,
    test_num_live_instances<32>,
    test_num_live_instances<33>,
};

constexpr bool run_constexpr_tests()
{
    for (auto* test : constexpr_tests)
        test();
    return true;
}

static_assert(run_constexpr_tests());

struct seeking_state { int time; };
struct hidden_state { int spot, time; };

// Its constructor takes only the state before it, so exposed_state{move(s)} doesn't compile for any other state s.
struct exposed_state
{
    int spot, num_shots;
    constexpr explicit exposed_state(hidden_state&& s) noexcept: spot{s.spot}, num_shots{0} {}
};

struct lost_state
{
    int spot;
    constexpr explicit lost_state(exposed_state&& s) noexcept: spot{s.spot} {}
};

using cover_state = variant<seeking_state, hidden_state, exposed_state, lost_state>;

// Bit i is set when the variant's alternative i can be constructed from From.
template<typename From, typename V> constexpr inline u32 next_state_mask = 0;
template<typename From, typename... Ts>
constexpr inline u32 next_state_mask<From, variant<Ts...>> =
    ((u32{std::is_constructible_v<Ts, From&&>} << variant<Ts...>::template index_of<Ts>) | ...);

static_assert(next_state_mask<seeking_state, cover_state> == 0b0001);
static_assert(next_state_mask<hidden_state,  cover_state> == 0b0110);
static_assert(next_state_mask<exposed_state, cover_state> == 0b1100);
static_assert(next_state_mask<lost_state,    cover_state> == 0b1000);

void test_optional_next_state()
{
    cover_state v{hidden_state{101, 0}};
    const auto update = [&] {
        auto next = visit<Optional<cover_state>>(overloaded {
            [](hidden_state& s) -> Optional<cover_state> {
                if (++s.time < 2)
                    return {};
                else
                    return cover_state{exposed_state{move(s)}};
            },
            [](exposed_state& s) { return Optional<cover_state>{lost_state{move(s)}}; },
            [](auto&) { return Optional<cover_state>{}; },
        }, v);
        if (next)
            v = move(*next);
    };
    update();
    fm_assert(v.get_if<hidden_state>()->time == 1);
    update();
    fm_assert(v.get_if<exposed_state>()->spot == 101);
    update();
    update();
    fm_assert(v.get_if<lost_state>()->spot == 101);
}

struct planning_state { Array<int> path; };
struct following_state { Array<int> path; u32 index; };

void test_state_owning_array()
{
    using state = variant<monostate, planning_state, following_state>;
    static_assert(!std::is_copy_constructible_v<state>);
    state v{planning_state{Array<int>{InPlaceInit, {103, 107, 109}}}};
    const int* const data = v.get_if<planning_state>()->path.data();

    v = visit<state>(overloaded {
        [](planning_state& s) { return following_state{move(s.path), 1}; },
        [](auto&) { return monostate{}; },
    }, v);
    const auto& s = *v.get_if<following_state>();
    fm_assert(s.path.data() == data);
    fm_assert(s.path.size() == 3 && s.path[s.index] == 107);

    v.emplace<planning_state>(move(v.get_if<following_state>()->path));
    fm_assert(v.get_if<planning_state>()->path.data() == data);
    v = monostate{};
    fm_assert(!v.get_if<planning_state>());
}

struct stacked_state;
using stack = variant<idle_state, stacked_state>;
struct stacked_state { Pointer<stack> previous; };

void test_assign_from_owned_variant()
{
    stack v{idle_state{113}};
    for (int i = 0; i < 2; i++)
        v = stacked_state{Pointer<stack>{InPlaceInit, move(v)}};
    v = move(*v.get_if<stacked_state>()->previous);
    v = move(*v.get_if<stacked_state>()->previous);
    fm_assert(v.get_if<idle_state>()->time == 113);
}

} // namespace

void Test::test_variant()
{
    // Inside fm_assert() the compiler evaluates the call and emits no code for the tests.
    run_constexpr_tests();
    test_assign_from_owned_variant();
    test_optional_next_state();
    test_state_owning_array();
}

} // namespace floormat
