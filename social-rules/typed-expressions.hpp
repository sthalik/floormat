#include "reserve-rows.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>
using u64 = std::uint64_t; using u32 = std::uint32_t; using i8 = std::int8_t; using usize = std::size_t;
[[noreturn]] void rule_error(const char* message);

template<usize I, typename R> constexpr auto field(const R& r) { const auto& [...f] = r; return f...[I]; }
template<typename R> constexpr auto as_tuple(const R& r) { const auto& [...f] = r; return std::make_tuple(f...); }
template<typename Row, typename V> constexpr std::pair<usize, usize> find_first(const Row* b, usize n, V v)
{
    auto f = std::partition_point(b, b + n, [&](auto& r) { return field<0>(r) < v; });
    auto l = f;
    while (l != b + n && field<0>(*l) == v)
        ++l;
    return {usize(f - b), usize(l - b)};
}

template<typename T, usize> using plain = T;
template<template<template<typename, usize> typename> typename Fields> struct table
{
    using row = Fields<plain>;
    template<template<typename, usize> typename F> using fields = Fields<F>;
    using row_array = floormat::HeapArray<row[]>;
    row_array rows, fresh, latest;
    usize count = 0, fresh_count = 0, latest_count = 0;

    static constexpr void put(row_array& a, usize& n, row r)
    {
        auto is_less = [&](auto& x) { return as_tuple(x) < as_tuple(r); };
        auto at = usize(std::partition_point(a.get(), a.get() + n, is_less) - a.get());
        if (at != n && as_tuple(a[at]) == as_tuple(r))
            return;
        reserve_rows(a, n, n + 1);
        std::move_backward(a.get() + at, a.get() + n, a.get() + n + 1);
        a[at] = r;
        n++;
    }
    constexpr void add(row r) { put(fresh, fresh_count, r); }
    constexpr void commit()
    {
        latest_count = 0;
        reserve_rows(latest, 0, fresh_count);
        for (usize i = 0; i < fresh_count; i++)
        {
            auto n = count;
            put(rows, count, fresh[i]);
            if (count != n)
                latest[latest_count++] = fresh[i];
        }
        fresh_count = 0;
    }
};

template<typename Tag, typename Row> struct bound_row { const Row* p = nullptr; };
template<typename Tag, typename T> struct bound_value { T v{}; };
template<typename... Bs> struct environment : Bs... {};
template<typename E, typename B> struct extended_environment : E, B {};
template<typename Tag, typename Row> constexpr const Row& row_in(const bound_row<Tag, Row>& b) { return *b.p; }
template<typename Tag, typename T> constexpr T value_in(const bound_value<Tag, T>& b) { return b.v; }

constexpr int unlisted_row = 1 << 30;
template<typename Tag, typename... Tags> consteval int row_mask_of()
{
    int m = 0, i = 0;
    ((m |= std::is_same_v<Tag, Tags> ? 1 << i : 0, i++), ...);
    return m ? m : unlisted_row;
}

struct expression {};
template<typename T> concept is_expression = std::is_base_of_v<expression, T>;
template<typename T> struct literal : expression
{
    using type = T;
    T v;
    constexpr literal(T x) : v{x} {}
    template<typename...> static constexpr int row_mask = 0;
    constexpr T eval(const auto&, const auto&) const { return v; }
};
template<auto V> struct constant_value : expression
{
    using type = decltype(V);
    template<typename...> static constexpr int row_mask = 0;
    constexpr type eval(const auto&, const auto&) const { return V; }
};
template<auto V> constexpr constant_value<V> constant{};
template<typename T> constexpr auto lift(const T& x)
{
    if constexpr (is_expression<T>)
        return x;
    else
    {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>, "operand is no expression");
        return literal<T>{x};
    }
}
template<typename T> using lifted = decltype(lift(std::declval<const T&>()));

template<usize I, auto M, typename E> struct assigned
{
    static constexpr usize index = I;
    static constexpr auto member = M;
    E e;
};
template<typename T, usize I, auto M, typename Tag> struct column : expression
{
    using type = T;
    static constexpr usize index = I;
    template<typename... Tags> static constexpr int row_mask = row_mask_of<Tag, Tags...>();
    constexpr T eval(const auto&, const auto& e) const { return field<I>(row_in<Tag>(e)); }
    constexpr auto operator=(const auto& x) const
    {
        using E = lifted<std::remove_cvref_t<decltype(x)>>;
        static_assert(std::is_same_v<T, typename E::type>, "column assigned a value of another type");
        return assigned<I, M, E>{lift(x)};
    }
};

template<typename L, typename R, bool Equal> struct comparison : expression
{
    using type = bool;
    using left = L;
    using right = R;
    static constexpr bool is_equality = Equal;
    L l;
    R r;
    constexpr comparison(const L& a, const R& b) : l{a}, r{b} {}
    template<typename... Tags> static constexpr int row_mask = L::template row_mask<Tags...> | R::template row_mask<Tags...>;
    constexpr bool eval(const auto& w, const auto& e) const { return (l.eval(w, e) == r.eval(w, e)) == Equal; }
};
template<bool Equal, typename L, typename R> constexpr auto compare(const L& l, const R& r)
{
    static_assert(std::is_same_v<typename lifted<L>::type, typename lifted<R>::type>, "comparison of two different types");
    return comparison<lifted<L>, lifted<R>, Equal>{lift(l), lift(r)};
}
template<typename L, typename R> requires (is_expression<L> || is_expression<R>)
constexpr auto operator==(const L& l, const R& r) { return compare<true>(l, r); }
template<typename L, typename R> requires (is_expression<L> || is_expression<R>)
constexpr auto operator!=(const L& l, const R& r) { return compare<false>(l, r); }

template<typename... Es> struct all_of : expression
{
    using type = bool;
    std::tuple<Es...> e;
    constexpr all_of(const Es&... x) : e{x...} {}
    template<typename... Tags> static constexpr int row_mask = (0 | ... | Es::template row_mask<Tags...>);
    template<int Skipped = -1> constexpr bool eval(const auto& w, const auto& env) const
    {
        return [&]<usize... I>(std::index_sequence<I...>) {
            return ([&] { if constexpr (int(I) != Skipped) return std::get<I>(e).eval(w, env); else return true; }() && ...);
        }(std::index_sequence_for<Es...>{});
    }
};
template<typename E> constexpr all_of<E> as_all(const E& e) { return {e}; }
template<typename... Es> constexpr all_of<Es...> as_all(const all_of<Es...>& e) { return e; }
template<typename... As, typename... Bs> constexpr auto concatenate(const all_of<As...>& l, const all_of<Bs...>& r)
{
    const auto& [...a] = l.e;
    const auto& [...b] = r.e;
    return all_of<As..., Bs...>{a..., b...};
}
template<is_expression L, is_expression R> constexpr auto operator&&(const L& l, const R& r) { return concatenate(as_all(l), as_all(r)); }

template<typename E> struct negation : expression
{
    using type = bool;
    E e;
    constexpr negation(const E& x) : e{x} {}
    template<typename... Tags> static constexpr int row_mask = E::template row_mask<Tags...>;
    constexpr bool eval(const auto& w, const auto& env) const { return !e.eval(w, env); }
};
template<is_expression E> constexpr auto operator!(const E& e) { return negation<E>{e}; }

template<typename F> struct call_traits;
template<typename F, typename R, typename S, typename... Ts> struct call_traits<R (F::*)(const S&, Ts...) const>
{
    using result = R;
    using arguments = std::tuple<Ts...>;
};
template<typename F, typename... As> struct function_call : expression
{
    using traits = call_traits<decltype(&F::operator())>;
    using type = traits::result;
    static_assert(std::is_same_v<typename traits::arguments, std::tuple<typename As::type...>>, "argument of another type");
    std::tuple<As...> a;
    constexpr function_call(const As&... x) : a{x...} {}
    template<typename... Tags> static constexpr int row_mask = (0 | ... | As::template row_mask<Tags...>);
    constexpr auto eval(const auto& w, const auto& e) const { const auto& [...x] = a; return F{}(w, x.eval(w, e)...); }
};
template<typename F> struct cpp_function
{
    constexpr cpp_function(F) {}
    template<typename... As> constexpr auto operator()(const As&... a) const { return function_call<F, lifted<As>...>{lift(a)...}; }
};

template<auto M> struct member_of;
template<typename S, typename Tb, Tb S::* M> struct member_of<M> { using table = Tb; };
template<auto M, typename Tag> struct bound_columns { template<typename T, usize I> using type = column<T, I, M, Tag>; };
template<auto M, typename Tag> struct row_var : member_of<M>::table::template fields<bound_columns<M, Tag>::template type>
{
    using tag = Tag;
    using bound = bound_row<Tag, typename member_of<M>::table::row>;
    static constexpr auto member = M;
};
template<auto M, typename Tag = decltype([] {})> constexpr auto row_of() { return row_var<M, Tag>{}; }

template<typename Tag, typename E> struct value_var : expression
{
    using tag = Tag;
    using type = std::remove_cvref_t<decltype(*std::declval<const typename E::type&>().begin())>;
    using bound = bound_value<Tag, type>;
    using range_type = E;
    E range;
    constexpr value_var(const E& e) : range{e} {}
    template<typename... Tags> static constexpr int row_mask = row_mask_of<Tag, Tags...>();
    constexpr type eval(const auto&, const auto& e) const { return value_in<Tag>(e); }
};
template<typename Tag = decltype([] {}), typename E> constexpr auto each(const E& e) { return value_var<Tag, E>{e}; }

struct condition { int row_mask = 0; std::array<int, 2> first_column{-1, -1}, other_side{}; };
template<typename X, typename... Tags> consteval int first_column_slot()
{
    if constexpr (requires { X::index; })
        if (X::index == 0)
            for (int s = 0; s < int(sizeof...(Tags)); s++)
                if (X::template row_mask<Tags...> == 1 << s)
                    return s;
    return -1;
}
template<typename E, typename... Tags> consteval condition describe_condition()
{
    condition c{.row_mask = E::template row_mask<Tags...>};
    if constexpr (requires { E::is_equality; })
        if constexpr (E::is_equality)
        {
            c.first_column = {first_column_slot<typename E::left, Tags...>(), first_column_slot<typename E::right, Tags...>()};
            c.other_side = {E::right::template row_mask<Tags...>, E::left::template row_mask<Tags...>};
        }
    return c;
}

struct search_key { int condition_index = -1; bool is_left = false; };
constexpr search_key key_for(const auto& cs, int slot, int bound)
{
    for (int c = 0; c < int(cs.size()); c++)
        for (int side : {0, 1})
            if (cs[usize(c)].first_column[usize(side)] == slot && !(cs[usize(c)].other_side[usize(side)] & ~bound))
                return {c, side == 1};
    return {};
}
template<search_key Key> constexpr auto eval_key(const auto& conditions, const auto& w, const auto& e)
{
    const auto& c = std::get<usize(Key.condition_index)>(conditions);
    if constexpr (Key.is_left)
        return c.l.eval(w, e);
    else
        return c.r.eval(w, e);
}

template<typename K, typename... Es> struct any_row : expression
{
    using type = bool;
    all_of<Es...> conditions;
    constexpr any_row(const all_of<Es...>& c) : conditions{c} {}
    template<typename... Tags> static constexpr int row_mask = all_of<Es...>::template row_mask<Tags..., typename K::tag> & ~(1 << sizeof...(Tags));
    static constexpr std::array<condition, sizeof...(Es)> described{describe_condition<Es, typename K::tag>()...};
    static constexpr search_key key = key_for(described, 0, ~1);
    template<typename E> constexpr bool eval(const auto& w, const E& e) const
    {
        const auto& t = w.*K::member;
        std::pair<usize, usize> f{0, t.count};
        if constexpr (key.condition_index >= 0)
            f = find_first(t.rows.get(), t.count, eval_key<key>(conditions.e, w, e));
        for (; f.first != f.second; ++f.first)
            if (conditions.template eval<key.condition_index>(w, extended_environment<E, typename K::bound>{e, {&t.rows[f.first]}}))
                return true;
        return false;
    }
};
template<typename K, typename... Es> constexpr auto make_any(const all_of<Es...>& c) { return any_row<K, Es...>{c}; }
template<typename K, is_expression E> constexpr auto any(const K&, const E& e) { return make_any<K>(as_all(e)); }

constexpr int used_as_key = 100;
struct plan { std::array<int, 4> order{-1, -1, -1, -1}; std::array<search_key, 4> keys{}; std::array<int, 12> level{}; };
constexpr plan make_plan(const auto& cs, const auto& range_row_masks, int start)
{
    plan p;
    p.level.fill(-1);
    int n = int(range_row_masks.size()), bound = 0;
    auto is_open = [&](int s) { return !(bound >> s & 1); };
    auto is_table = [&](int s) { return range_row_masks[usize(s)] < 0; };
    for (int k = 0; k < n; k++)
    {
        int best = k ? -1 : start;
        for (int s = 0; s < n && best < 0; s++)
            if (is_open(s) && is_table(s) && key_for(cs, s, bound).condition_index >= 0)
                best = s;
        for (int s = 0; s < n && best < 0; s++)
            if (is_open(s) && !is_table(s) && !(range_row_masks[usize(s)] & ~bound))
                best = s;
        for (int s = 0; s < n && best < 0; s++)
            if (is_open(s) && is_table(s))
                best = s;
        if (best < 0)
            rule_error("function in from() uses its own result");
        p.order[usize(k)] = best;
        search_key key = is_table(best) ? key_for(cs, best, bound) : search_key{};
        p.keys[usize(k)] = key;
        if (key.condition_index >= 0 && p.level[usize(key.condition_index)] < 0)
            p.level[usize(key.condition_index)] = used_as_key;
        bound |= 1 << best;
        for (usize i = 0; i < cs.size(); i++)
            if (p.level[i] < 0 && !(cs[i].row_mask & ~bound))
                p.level[i] = cs[i].row_mask ? k + 1 : 0;
    }
    return p;
}
template<typename V, typename... Tags> consteval int range_row_mask()
{
    if constexpr (requires { typename V::range_type; })
        return V::range_type::template row_mask<Tags...>;
    else
        return -1;
}

template<typename From, typename When, typename... As> struct rule;
template<typename... Vs, typename... Es, typename... As> struct rule<std::tuple<Vs...>, all_of<Es...>, As...>
{
    static constexpr auto target = As...[0]::member;
    using target_row = member_of<target>::table::row;
    static constexpr usize row_count = sizeof...(Vs), width = std::tuple_size_v<decltype(as_tuple(target_row{}))>;
    static_assert(sizeof...(Vs) <= 4, "from() takes four rows");
    static_assert(sizeof...(Es) <= 12, "when() has too many conditions");
    static_assert(sizeof...(As) == width, "set() leaves a column out");
    static_assert((std::is_same_v<decltype(member_of<target>{}), decltype(member_of<As::member>{})> && ...), "set() names two tables");
    static_assert((!(Es::template row_mask<typename Vs::tag...> & unlisted_row) && ...), "rule uses a row that from() doesn't list");
    static_assert((!(decltype(As::e)::template row_mask<typename Vs::tag...> & unlisted_row) && ...), "rule uses a row that from() doesn't list");

    std::tuple<Vs...> from;
    all_of<Es...> when;
    std::tuple<As...> set;

    static constexpr std::array<condition, sizeof...(Es)> conditions{describe_condition<Es, typename Vs::tag...>()...};
    static constexpr std::array<int, row_count> range_row_masks{range_row_mask<Vs, typename Vs::tag...>()...};
    static constexpr std::array<plan, row_count> plans = [] {
        std::array<plan, row_count> p{};
        for (usize s = 0; s < row_count; s++)
            if (range_row_masks[s] < 0)
                p[s] = make_plan(conditions, range_row_masks, int(s));
        return p;
    }();
    using environment_type = environment<typename Vs::bound...>;

    template<usize C> static consteval usize assignment_of()
    {
        constexpr std::array<usize, width> index{As::index...};
        static_assert(std::ranges::count(index, C) == 1, "set() assigns a column twice");
        return usize(std::ranges::find(index, C) - index.begin());
    }

    template<usize L, usize K> constexpr void run_level(auto& w, environment_type& e) const
    {
        static constexpr plan p = plans[L];
        if (![&]<usize... I>(std::index_sequence<I...>) {
                return ([&] { if constexpr (p.level[I] == int(K)) return std::get<I>(when.e).eval(w, e); else return true; }() && ...);
            }(std::index_sequence_for<Es...>{}))
            return;
        if constexpr (K == row_count)
            [&]<usize... C>(std::index_sequence<C...>) {
                (w.*target).add(target_row{std::get<assignment_of<C>()>(set).e.eval(w, e)...});
            }(std::make_index_sequence<width>{});
        else
        {
            static constexpr usize slot = usize(p.order[K]);
            using V = Vs...[slot];
            if constexpr (range_row_masks[slot] >= 0)
                for (auto v : std::get<slot>(from).range.eval(w, e))
                {
                    static_cast<V::bound&>(e).v = v;
                    run_level<L, K + 1>(w, e);
                }
            else
            {
                const auto& t = w.*V::member;
                const auto* b = K == 0 ? t.latest.get() : t.rows.get();
                std::pair<usize, usize> f{0, K == 0 ? t.latest_count : t.count};
                if constexpr (p.keys[K].condition_index >= 0)
                    f = find_first(b, f.second, eval_key<p.keys[K]>(when.e, w, e));
                for (; f.first != f.second; ++f.first)
                {
                    static_cast<V::bound&>(e).p = b + f.first;
                    run_level<L, K + 1>(w, e);
                }
            }
        }
    }
    constexpr void run(auto& w) const
    {
        [&]<usize... L>(std::index_sequence<L...>) {
            ([&] {
                if constexpr (range_row_masks[L] < 0)
                    if ((w.*Vs...[L]::member).latest_count)
                    {
                        environment_type e;
                        run_level<L, 0>(w, e);
                    }
            }(), ...);
        }(std::make_index_sequence<row_count>{});
    }
};

template<typename From, typename When> struct when_clause
{
    From from;
    When when;
    template<typename... As> consteval auto set(const As&... as) const { return rule<From, When, As...>{from, when, std::tuple<As...>{as...}}; }
};
template<typename... Vs> struct from_clause
{
    std::tuple<Vs...> from;
    template<is_expression E> constexpr auto when(const E& e) const
    {
        return when_clause<std::tuple<Vs...>, decltype(as_all(e))>{from, as_all(e)};
    }
};
template<typename... Vs> constexpr auto from(const Vs&... vs) { return from_clause<Vs...>{std::tuple<Vs...>{vs...}}; }

template<const auto& Rules> constexpr void run_rules(auto& w)
{
    [&]<usize... I>(std::index_sequence<I...>) { (std::get<I>(Rules).run(w), ...); }(
        std::make_index_sequence<std::tuple_size_v<std::remove_cvref_t<decltype(Rules)>>>{});
}
