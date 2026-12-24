#pragma once
#include "lisp-rules.hpp"

template<template<typename, usize> typename F> struct claim_row
{
    static constexpr int first_stack_column = 3;
    static constexpr std::string_view stack_name = "tellers";
    F<u64, 0> who;
    F<u32, 1> event;
    F<u64, 2> suspect;
    F<u64, 3> teller;
    F<u64, 4> tellers_teller;
};
template<template<typename, usize> typename F> struct pair_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct result_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> person; };

struct social
{
    table<claim_row, 256> claims;
    table<pair_row, 64> acquainted, enemies;
    table<result_row, 64> doubted, heard_twice;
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

struct critter_ids
{
    std::array<u64, 4> ids{};
    usize count = 0;
    constexpr const u64* begin() const { return ids.data(); }
    constexpr const u64* end() const { return ids.data() + count; }
};
constexpr cpp_function can_tell = [](const social&, u64 teller, u64 listener, u64 suspect) { return teller != listener && listener != suspect; };
constexpr cpp_function neighbours_of = [](const social&, u64 who) {
    critter_ids list;
    if (who > 1)
        list.ids[list.count++] = who - 1;
    list.ids[list.count++] = who + 1;
    return list;
};
constexpr u64 nobody = 0, player = 7;

constexpr auto names = lisp::names_from<&social::claims, &social::acquainted, &social::enemies, &social::doubted, &social::heard_twice,
                                        &can_tell, &neighbours_of, &nobody, &player>();

constexpr int max_runs = 12;
constexpr int run_until_no_new_rows(social& w, const auto& rules)
{
    for (int num_runs = 0; num_runs < max_runs; num_runs++)
    {
        if (!w.has_new_rows())
            return num_runs;
        for (auto& r : rules)
            run(&w, r);
        w.commit();
    }
    return -1;
}
template<const auto& Rules> constexpr int run_until_no_new_rows_compiled(social& w)
{
    for (int num_runs = 0; num_runs < max_runs; num_runs++)
    {
        if (!w.has_new_rows())
            return num_runs;
        [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<Rules, R>(&w), ...); }(std::make_index_sequence<Rules.size()>{});
        w.commit();
    }
    return -1;
}

constexpr u32 bob_killed = 1;
constexpr u64 alice = 20, bob = 11, carol = 12, dave = 13, erin = 14, frank = 15;

constexpr social make_mutual_friends(u64 num_people)
{
    social w;
    for (u64 p = 1; p <= num_people; p++)
        for (u64 q = p + 1; q <= num_people; q++)
            w.befriend(p, q);
    w.claims.add({1, bob_killed, alice, 0, 0});
    w.commit();
    return w;
}
constexpr social make_line_of_friends(u64 daves_enemy)
{
    social w;
    w.befriend(dave, carol);
    w.befriend(carol, bob);
    w.befriend(bob, erin);
    w.befriend(erin, frank);
    w.enemies.add({dave, daves_enemy});
    w.claims.add({dave, bob_killed, alice, 0, 0});
    w.commit();
    return w;
}
