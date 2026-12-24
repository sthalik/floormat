#include "operator-tree.hpp"
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }

template<template<typename, usize> typename F> struct claim_row
{
    F<u64, 0> who;
    F<u32, 1> event;
    F<u64, 2> suspect;
    F<u32, 3> num_tellers;
    F<u32, 4> tellers_claim;
    F<u32, 5> identity;
    F<u32, 6> row_id;
};
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct identified_row
{
    F<u64, 0> who;
    F<u64, 1> unknown;
    F<u64, 2> person;
    F<u32, 3> num_tellers;
    F<u32, 4> first_claim;
    F<u32, 5> second_claim;
    F<u32, 6> row_id;
};
template<template<typename, usize> typename F> struct convinced_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; };

constexpr u64 unknown_bit = u64{1} << 31;
constexpr u64 unknown_person(u64 n) { return unknown_bit | n; }
constexpr bool is_unknown(u64 person) { return person & unknown_bit; }

struct origin { u64 who, suspect; u32 tellers_claim; };
struct statement
{
    std::array<u64, 16> person{};
    usize count = 0;
    constexpr void add(u64 x) { person[count++] = x; }
    friend constexpr bool operator==(const statement&, const statement&) = default;
};
enum class binding : u64 {};
constexpr u64 unknown_of(binding b) { return u64(b) >> 32; }
constexpr u64 person_of(binding b) { return u64(b) & 0xffffffffu; }
struct binding_list
{
    std::array<binding, 16> rows{};
    usize count = 0;
    constexpr const binding* begin() const { return rows.data(); }
    constexpr const binding* end() const { return rows.data() + count; }
    constexpr u64 resolve(u64 person) const
    {
        for (usize j = 0; j < count; j++)
            if (unknown_of(rows[j]) == person)
                return resolve(person_of(rows[j]));
        return person;
    }
};

constexpr binding_list unify(const statement& a, const statement& b)
{
    binding_list bindings;
    if (a.count != b.count)
        return {};
    for (usize j = 0; j < a.count; j++)
    {
        u64 x = bindings.resolve(a.person[j]), y = bindings.resolve(b.person[j]);
        if (x == y)
            continue;
        if (!is_unknown(x))
            std::swap(x, y);
        if (!is_unknown(x))
            return {};
        bindings.rows[bindings.count++] = binding(x << 32 | y);
    }
    return bindings;
}

struct social
{
    table<claim_row> claims;
    table<friend_row> acquainted;
    table<identified_row> identified;
    table<convinced_row> convinced;
    std::array<origin, 512> origins{};
    u32 num_ids = 1;

    template<typename Tb> constexpr void commit_with_ids(Tb& t)
    {
        usize num_new = 0;
        for (usize j = 0; j < t.fresh_count; j++)
        {
            auto r = t.fresh[j];
            bool is_known = false;
            for (usize i = 0; i < t.count && !is_known; i++)
            {
                r.row_id = t.rows[i].row_id;
                is_known = as_tuple(r) == as_tuple(t.rows[i]);
            }
            if (is_known)
                continue;
            r.row_id = num_ids++;
            if constexpr (requires { r.tellers_claim; })
                origins[r.row_id] = {r.who, r.suspect, r.tellers_claim};
            t.fresh[num_new++] = r;
        }
        t.fresh_count = num_new;
        t.commit();
    }
    constexpr void commit()
    {
        commit_with_ids(claims);
        commit_with_ids(identified);
        acquainted.commit();
        convinced.commit();
    }
    constexpr bool has_new_rows() const
    {
        return claims.latest_count || identified.latest_count || acquainted.latest_count || convinced.latest_count;
    }
    constexpr void befriend(u64 a, u64 b) { acquainted.add({a, b}); acquainted.add({b, a}); }
    constexpr statement stack_of(u32 claim) const
    {
        statement s;
        for (u32 id = origins[claim].tellers_claim; id; id = origins[id].tellers_claim)
            s.add(origins[id].who);
        return s;
    }
    constexpr statement statement_of(u32 claim) const
    {
        statement s = stack_of(claim);
        s.add(origins[claim].suspect);
        return s;
    }
    constexpr u32 add_claim(u64 who, u32 event, u64 suspect, u32 num_tellers = 0, u32 tellers_claim = 0)
    {
        claims.add({who, event, suspect, num_tellers, tellers_claim, 0, 0});
        commit_with_ids(claims);
        return num_ids - 1;
    }
    constexpr void show_all_rows_as_new()
    {
        reserve_rows(claims.latest, 0, claims.count);
        std::copy_n(claims.rows.get(), claims.count, claims.latest.get());
        claims.latest_count = claims.count;
    }
};

constexpr cpp_function one_more = [](const social&, u32 n) -> u32 { return n + 1; };
constexpr cpp_function larger_of = without_new_values([](const social&, u32 a, u32 b) -> u32 { return a > b ? a : b; });
constexpr cpp_function is_less = [](const social&, u32 a, u32 b) -> bool { return a < b; };
constexpr cpp_function teller_of = [](const social& w, u32 claim) -> u64 { return w.origins[w.origins[claim].tellers_claim].who; };
constexpr cpp_function has_passed_through = [](const social& w, u32 claim, u64 person) -> bool {
    for (u32 id = claim; id; id = w.origins[id].tellers_claim)
        if (w.origins[id].who == person)
            return true;
    return false;
};
constexpr cpp_function eyewitness_behind = [](const social& w, u32 claim) -> u64 {
    u32 id = claim;
    while (w.origins[id].tellers_claim)
        id = w.origins[id].tellers_claim;
    return w.origins[id].who;
};
constexpr cpp_function bindings_between = [](const social& w, u32 a, u32 b) -> binding_list { return unify(w.statement_of(a), w.statement_of(b)); };
constexpr cpp_function unknown_in = [](const social&, binding b) -> u64 { return unknown_of(b); };
constexpr cpp_function person_in = [](const social&, binding b) -> u64 { return person_of(b); };

constexpr auto c = row_of<&social::claims>();
constexpr auto d = row_of<&social::claims>();
constexpr auto k = row_of<&social::claims>();
constexpr auto told = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
constexpr auto i = row_of<&social::identified>();
constexpr auto j = row_of<&social::identified>();
constexpr auto learned = row_of<&social::identified>();
constexpr auto sure = row_of<&social::convinced>();
constexpr auto b = each(bindings_between(c.row_id, d.row_id));

consteval rule tell(const typed<bool>& when)
{
    return from(c, a).when(a.who == c.who && when)
        .set(told.who = a.other, told.event = c.event, told.suspect = c.suspect, told.num_tellers = one_more(c.num_tellers),
             told.tellers_claim = c.row_id, told.identity = 0u, told.row_id = new_id<u32>());
}
constexpr auto is_told_already = any(k, k.who == a.other && k.event == c.event && k.suspect == c.suspect);
constexpr auto is_told_already_by_teller = any(k, k.who == a.other && k.event == c.event && k.suspect == c.suspect && teller_of(k.row_id) == c.who);

constexpr rule tell_first[] = { tell(!is_told_already) };
constexpr rule tell_first_twice_removed[] = { tell(!is_told_already && is_less(c.num_tellers, 2u)) };
// These stop because has_passed_through() keeps every chain of tellers shorter than the number of people.
constexpr rule tell_once_per_teller[] = { assume_termination(tell(!has_passed_through(c.row_id, a.other) && !is_told_already_by_teller)) };
constexpr rule tell_along_every_path[] = { assume_termination(tell(!has_passed_through(c.row_id, a.other))) };

constexpr rule need_two_eyewitnesses[] = {
    tell_once_per_teller[0],
    from(c, d).when(d.who == c.who && d.event == c.event && d.suspect == c.suspect && eyewitness_behind(c.row_id) != eyewitness_behind(d.row_id))
        .set(sure.who = c.who, sure.event = c.event, sure.suspect = c.suspect),
};

consteval rule identify(const typed<u32>& num_tellers)
{
    return from(c, i).when(i.who == c.who && i.unknown == c.suspect)
        .set(told.who = c.who, told.event = c.event, told.suspect = i.person, told.num_tellers = num_tellers,
             told.tellers_claim = c.tellers_claim, told.identity = i.row_id, told.row_id = new_id<u32>());
}
consteval rule conclude(const typed<bool>& when)
{
    return from(c, d, b).when(d.who == c.who && d.event == c.event && is_less(c.row_id, d.row_id) && when)
        .set(learned.who = c.who, learned.unknown = unknown_in(b), learned.person = person_in(b),
             learned.num_tellers = larger_of(c.num_tellers, d.num_tellers),
             learned.first_claim = c.row_id, learned.second_claim = d.row_id, learned.row_id = new_id<u32>());
}
constexpr rule identify_from_identity_alone[] = { identify(lift(i.num_tellers)) };
constexpr rule identify_from_both[] = { identify(larger_of(c.num_tellers, i.num_tellers)) };
constexpr rule compare_statements[] = {
    // This stops because bindings_between() only finds people who are already in a claim.
    assume_termination(conclude(!any(j, j.who == c.who && j.unknown == unknown_in(b) && j.person == person_in(b)))),
    identify(larger_of(c.num_tellers, i.num_tellers)),
};
constexpr rule compare_statements_unchecked[] = {
    conclude(unknown_in(b) == unknown_in(b)),
    identify(larger_of(c.num_tellers, i.num_tellers)),
};

constexpr int max_runs = 12;
template<const auto& Rules> constexpr int run_until_no_new_rows(social& w, bool is_compiled)
{
    for (int num_runs = 0; num_runs < max_runs; num_runs++)
    {
        if (!w.has_new_rows())
            return num_runs;
        [&]<usize... R>(std::index_sequence<R...>) {
            if (!is_compiled)
                (run(&w, Rules[R]), ...);
            else if constexpr (check_termination(Rules).is_proven())
                (run_compiled<Rules, R>(&w), ...);
            else
                rule_error("these rules may never stop");
        }(std::make_index_sequence<std::size(Rules)>{});
        w.commit();
    }
    return -1;
}

constexpr u32 bob_killed = 1;
constexpr u64 alice = 20, bob = 11, carol = 12, dave = 13, erin = 14, frank = 15;

template<const auto& Rules, u64 NumPeople> constexpr usize claims_when_everyone_is_friends(bool is_compiled)
{
    social w;
    for (u64 x = 1; x <= NumPeople; x++)
        for (u64 y = x + 1; y <= NumPeople; y++)
            w.befriend(x, y);
    w.commit();
    w.add_claim(1, bob_killed, alice);
    return run_until_no_new_rows<Rules>(w, is_compiled) < 0 ? 0 : w.claims.count;
}
static_assert(claims_when_everyone_is_friends<tell_first, 5>(false) == 5);
static_assert(claims_when_everyone_is_friends<tell_once_per_teller, 5>(false) == 17);
static_assert(claims_when_everyone_is_friends<tell_along_every_path, 5>(false) == 65);
static_assert(claims_when_everyone_is_friends<tell_first, 5>(true) == 5);
static_assert(claims_when_everyone_is_friends<tell_once_per_teller, 5>(true) == 17);
static_assert(claims_when_everyone_is_friends<tell_along_every_path, 5>(true) == 65);

template<const auto& Rules> constexpr social news_along_a_line(bool is_compiled)
{
    social w;
    w.befriend(dave, carol);
    w.befriend(carol, bob);
    w.befriend(bob, erin);
    w.befriend(erin, frank);
    w.commit();
    w.add_claim(dave, bob_killed, alice);
    run_until_no_new_rows<Rules>(w, is_compiled);
    return w;
}
constexpr bool keeps_stack_of_tellers(bool is_compiled)
{
    social w = news_along_a_line<tell_first>(is_compiled);
    for (usize n = 0; n < w.claims.count; n++)
        if (auto& r = w.claims.rows[n]; r.who == frank)
            return r.num_tellers == 4 && w.stack_of(r.row_id) == statement{{erin, bob, carol, dave}, 4};
    return false;
}
static_assert(keeps_stack_of_tellers(false) && keeps_stack_of_tellers(true));
static_assert(news_along_a_line<tell_first>(true).claims.count == 5);
static_assert(news_along_a_line<tell_first_twice_removed>(true).claims.count == 3);

constexpr usize people_convinced(bool has_second_eyewitness, bool is_compiled)
{
    social w;
    w.befriend(dave, bob);
    w.befriend(dave, erin);
    w.befriend(bob, carol);
    w.befriend(erin, carol);
    w.commit();
    w.add_claim(dave, bob_killed, alice);
    if (has_second_eyewitness)
        w.add_claim(erin, bob_killed, alice);
    w.show_all_rows_as_new();
    return run_until_no_new_rows<need_two_eyewitnesses>(w, is_compiled) < 0 ? 99 : w.convinced.count;
}
static_assert(people_convinced(false, false) == 0 && people_convinced(false, true) == 0);
static_assert(people_convinced(true, false) == 4 && people_convinced(true, true) == 4);

template<const auto& Rules> constexpr u32 tellers_behind_identified_killer(bool is_compiled)
{
    social w;
    u32 seen = w.add_claim(dave, bob_killed, unknown_person(1));
    w.add_claim(carol, bob_killed, unknown_person(1), 1, seen);
    w.identified.add({carol, unknown_person(1), alice, 0, 0, 0, 0});
    w.commit();
    w.show_all_rows_as_new();
    run_until_no_new_rows<Rules>(w, is_compiled);
    for (usize n = 0; n < w.claims.count; n++)
        if (auto& r = w.claims.rows[n]; r.who == carol && r.suspect == alice)
            return r.num_tellers;
    return 99;
}
static_assert(tellers_behind_identified_killer<identify_from_identity_alone>(true) == 0);
static_assert(tellers_behind_identified_killer<identify_from_both>(true) == 1);
static_assert(tellers_behind_identified_killer<identify_from_both>(false) == 1);

constexpr u64 somebody = unknown_person(5), killer = unknown_person(1);
static_assert(unify({{bob, somebody, alice}, 3}, {{bob, dave, killer}, 3}).count == 2);
static_assert(unify({{bob, somebody, alice}, 3}, {{erin, dave, killer}, 3}).count == 0);
static_assert(unify({{somebody, somebody}, 2}, {{alice, bob}, 2}).count == 0);
static_assert(unify({{somebody, killer, killer}, 3}, {{killer, somebody, alice}, 3}).resolve(somebody) == alice);

struct finished_run { social w; int num_runs = 0; };
template<const auto& Rules> constexpr finished_run two_statements_from(u64 second_teller, bool is_compiled)
{
    finished_run result;
    social& w = result.w;
    u32 from_somebody = w.add_claim(somebody, bob_killed, alice);
    u32 bobs_first = w.add_claim(bob, bob_killed, alice, 1, from_somebody);
    w.add_claim(carol, bob_killed, alice, 2, bobs_first);
    u32 from_dave = w.add_claim(dave, bob_killed, killer);
    u32 tellers_second = w.add_claim(second_teller, bob_killed, killer, 1, from_dave);
    w.add_claim(carol, bob_killed, killer, 2, tellers_second);
    w.commit();
    w.show_all_rows_as_new();
    result.num_runs = run_until_no_new_rows<Rules>(w, is_compiled);
    return result;
}
constexpr usize identities_known_to(const social& w, u64 who, u64 unknown, u64 person)
{
    usize count = 0;
    for (usize n = 0; n < w.identified.count; n++)
        if (auto& r = w.identified.rows[n]; r.who == who && r.unknown == unknown && r.person == person)
            count++;
    return count;
}
constexpr bool concludes_from_two_statements(bool is_compiled)
{
    auto [w, num_runs] = two_statements_from<compare_statements>(bob, is_compiled);
    return num_runs > 0 && identities_known_to(w, carol, somebody, dave) == 1 && identities_known_to(w, carol, killer, alice) == 1;
}
constexpr bool concludes_nothing_from_other_tellers(bool is_compiled)
{
    auto [w, num_runs] = two_statements_from<compare_statements>(erin, is_compiled);
    return num_runs > 0 && identities_known_to(w, carol, somebody, dave) == 0 && identities_known_to(w, carol, killer, alice) == 0;
}
constexpr bool stops_without_check()
{
    return two_statements_from<compare_statements_unchecked>(bob, false).num_runs > 0;
}
static_assert(concludes_from_two_statements(false) && concludes_from_two_statements(true));
static_assert(concludes_nothing_from_other_tellers(false) && concludes_nothing_from_other_tellers(true));
static_assert(!stops_without_check() && !check_termination(compare_statements_unchecked).is_proven());
