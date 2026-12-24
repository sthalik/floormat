#include "operator-tree.hpp"
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }

template<template<typename, usize> typename F> struct claim_row
{
    F<u64, 0> who;
    F<u32, 1> event;
    F<u64, 2> suspect;
    F<u64, 3> teller;
    F<u64, 4> tellers_teller;
};
template<template<typename, usize> typename F> struct pair_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct result_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> person; };

struct any_person {};
constexpr any_person anyone{};
template<typename... Ts> struct stack_pattern { std::tuple<Ts...> people; };
template<typename... Ts> constexpr stack_pattern<Ts...> stack(const Ts&... people) { return {std::tuple<Ts...>{people...}}; }

template<typename... Cs> struct stack_columns
{
    std::tuple<Cs...> columns;

    template<typename... Ts> constexpr std::array<assigned<1>, sizeof...(Cs)> operator=(const stack_pattern<Ts...>& p) const
    {
        static_assert(sizeof...(Ts) <= sizeof...(Cs), "a claim has no room for that many tellers");
        auto assign_column = [&]<usize J>(std::integral_constant<usize, J>) {
            if constexpr (J < sizeof...(Ts))
                return std::get<J>(columns) = std::get<J>(p.people);
            else
                return std::get<J>(columns) = u64{0};
        };
        return [&]<usize... J>(std::index_sequence<J...>) {
            return std::array<assigned<1>, sizeof...(Cs)>{assign_column(std::integral_constant<usize, J>{})...};
        }(std::index_sequence_for<Cs...>{});
    }
};
template<typename... Cs> constexpr stack_columns<Cs...> make_stack_columns(const Cs&... cs) { return {std::tuple<Cs...>{cs...}}; }
constexpr auto tellers_of(const auto& claim) { return make_stack_columns(claim.teller, claim.tellers_teller); }

constexpr auto add_condition_for_end(const auto& e, const auto& column) { return e && column == u64{0}; }
template<bool IsLast> constexpr auto add_condition(const auto& e, const auto& column, const any_person&)
{
    if constexpr (IsLast)
        return e && column != u64{0};
    else
        return e;
}
template<bool IsLast> constexpr auto add_condition(const auto& e, const auto& column, const auto& person)
{
    if constexpr (IsLast)
        return e && column == person && column != u64{0};
    else
        return e && column == person;
}
// Returns e with the conditions for the columns from J on.
template<usize J, typename... Cs, typename... Ts>
constexpr auto add_conditions(const auto& e, const stack_columns<Cs...>& s, const stack_pattern<Ts...>& p)
{
    if constexpr (J == sizeof...(Cs))
        return e;
    else if constexpr (J == sizeof...(Ts))
        return add_condition_for_end(e, std::get<J>(s.columns));
    else
        return add_conditions<J + 1>(add_condition<J + 1 == sizeof...(Ts)>(e, std::get<J>(s.columns), std::get<J>(p.people)), s, p);
}
template<typename... Cs, typename... Ts> constexpr auto operator==(const stack_columns<Cs...>& s, const stack_pattern<Ts...>& p)
{
    static_assert(sizeof...(Ts) <= sizeof...(Cs), "a claim has no room for that many tellers");
    return add_conditions<0>(lift(true), s, p);
}

struct social
{
    table<claim_row> claims;
    table<pair_row> acquainted, enemies;
    table<result_row> doubted, heard_twice;
    constexpr void commit()
    {
        claims.commit();
        acquainted.commit();
        enemies.commit();
        doubted.commit();
        heard_twice.commit();
    }
    constexpr bool has_new_rows() const { return claims.latest_count || acquainted.latest_count || enemies.latest_count; }
    constexpr void befriend(u64 a, u64 b) { acquainted.add({a, b}); acquainted.add({b, a}); }
};

constexpr auto c = row_of<&social::claims>();
constexpr auto d = row_of<&social::claims>();
constexpr auto told = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
constexpr auto h = row_of<&social::enemies>();
constexpr auto doubted_claim = row_of<&social::doubted>();
constexpr auto repeated_claim = row_of<&social::heard_twice>();
constexpr auto x = variable<u64>(), y = variable<u64>();

constexpr auto tell(const auto&... earlier)
{
    return from(c, a).when(((a.who == c.who && tellers_of(c) == stack(earlier...)) && ... && (a.other != earlier)))
        .set(told.who = a.other, told.event = c.event, told.suspect = c.suspect, tellers_of(told) = stack(c.who, earlier...));
}
constexpr rule_list tell_one_level{ tell() };
constexpr rule_list tell_two_levels{ tell(), tell(x) };
constexpr rule_list doubt_enemies{
    tell(), tell(x),
    from(c, h).when(tellers_of(c) == stack(x, y) && h.who == y && h.other == c.suspect)
        .set(doubted_claim.who = c.who, doubted_claim.event = c.event, doubted_claim.person = y),
};
constexpr rule_list notice_same_eyewitness{
    tell(), tell(x),
    from(c, d).when(d.who == c.who && d.event == c.event && tellers_of(c) == stack(x) && tellers_of(d) == stack(anyone, x))
        .set(repeated_claim.who = c.who, repeated_claim.event = c.event, repeated_claim.person = x),
};

constexpr int max_runs = 12;
template<const auto& Rules> constexpr int run_until_no_new_rows(social& w, bool is_compiled)
{
    for (int num_runs = 0; num_runs < max_runs; num_runs++)
    {
        if (!w.has_new_rows())
            return num_runs;
        [&]<usize... R>(std::index_sequence<R...>) {
            ((is_compiled ? run_compiled<Rules, R>(&w) : run(&w, Rules[R])), ...);
        }(std::make_index_sequence<std::size(Rules)>{});
        w.commit();
    }
    return -1;
}

constexpr u32 bob_killed = 1;
constexpr u64 alice = 20, bob = 11, carol = 12, dave = 13, erin = 14, frank = 15;

template<const auto& Rules> constexpr social news_among_friends(u64 num_people, bool is_compiled)
{
    social w;
    for (u64 p = 1; p <= num_people; p++)
        for (u64 q = p + 1; q <= num_people; q++)
            w.befriend(p, q);
    w.claims.add({1, bob_killed, alice, 0, 0});
    w.commit();
    if (run_until_no_new_rows<Rules>(w, is_compiled) < 0)
        w.claims.count = 0;
    return w;
}
template<const auto& Rules> constexpr social news_along_a_line(u64 daves_enemy, bool is_compiled)
{
    social w;
    w.befriend(dave, carol);
    w.befriend(carol, bob);
    w.befriend(bob, erin);
    w.befriend(erin, frank);
    w.enemies.add({dave, daves_enemy});
    w.claims.add({dave, bob_killed, alice, 0, 0});
    w.commit();
    if (run_until_no_new_rows<Rules>(w, is_compiled) < 0)
        w.claims.count = 0;
    return w;
}

static_assert(news_among_friends<tell_one_level>(5, false).claims.count == 5);
static_assert(news_among_friends<tell_two_levels>(5, false).claims.count == 17);
static_assert(news_among_friends<tell_two_levels>(5, true).claims.count == 17);
static_assert(news_among_friends<tell_two_levels>(4, true).claims.count == 10);

constexpr bool is_bob_the_last_to_hear(bool is_compiled)
{
    social w = news_along_a_line<tell_two_levels>(frank, is_compiled);
    auto& r = w.claims.rows[0];
    return w.claims.count == 3 && r.who == bob && r.teller == carol && r.tellers_teller == dave;
}
static_assert(is_bob_the_last_to_hear(false) && is_bob_the_last_to_hear(true));

static_assert(news_along_a_line<doubt_enemies>(alice, false).doubted.count == 1);
static_assert(news_along_a_line<doubt_enemies>(alice, true).doubted.count == 1);
static_assert(news_along_a_line<doubt_enemies>(alice, true).doubted.rows[0].who == bob);
static_assert(news_along_a_line<doubt_enemies>(alice, true).doubted.rows[0].person == dave);
static_assert(news_along_a_line<doubt_enemies>(frank, true).doubted.count == 0);

static_assert(news_among_friends<notice_same_eyewitness>(5, false).heard_twice.count == 4);
static_assert(news_among_friends<notice_same_eyewitness>(5, true).heard_twice.count == 4);
static_assert(news_along_a_line<notice_same_eyewitness>(frank, true).heard_twice.count == 0);

#if MISTAKE == 1
constexpr rule_list too_many_levels{ tell(x, y) };
#elif MISTAKE == 2
constexpr rule_list no_value{
    from(c, a).when(a.who == c.who)
        .set(told.who = a.other, told.event = c.event, told.suspect = c.suspect, tellers_of(told) = stack(c.who, x)),
};
#elif MISTAKE == 3
static_assert(news_among_friends<tell_two_levels>(5, true).claims.count == 18);
#endif
