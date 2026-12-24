#include "operator-tree.hpp"
#include <cstdio>
#include <string_view>
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }

template<template<typename, usize> typename F> struct friend_row { F<u32, 0> person; F<u32, 1> other; };
template<template<typename, usize> typename F> struct news_row { F<u32, 0> person; F<u32, 1> num_tellers; };
template<template<typename, usize> typename F> struct number_row { F<u32, 0> value; };
template<template<typename, usize> typename F> struct claim_row { F<u32, 0> person; F<u32, 1> tellers_claim; F<u32, 2> row_id; };

struct village
{
    table<friend_row> friends;
    table<news_row> heard, repeated;
    table<number_row> numbers;
    table<claim_row> claims;

    constexpr void commit()
    {
        friends.commit();
        heard.commit();
        repeated.commit();
    }
};
struct number_list { std::array<u32, 2> v; constexpr auto begin() const { return v.begin(); } constexpr auto end() const { return v.end(); } };

constexpr cpp_function one_more = [](const village&, u32 n) -> u32 { return n + 1; };
constexpr cpp_function next_two = [](const village&, u32 n) -> number_list { return {{n + 1, n + 2}}; };
constexpr cpp_function larger_of = without_new_values([](const village&, u32 a, u32 b) -> u32 { return a > b ? a : b; });
constexpr cpp_function is_less = [](const village&, u32 a, u32 b) -> bool { return a < b; };

constexpr auto h = row_of<&village::heard>();
constexpr auto k = row_of<&village::heard>();
constexpr auto told = row_of<&village::heard>();
constexpr auto f = row_of<&village::friends>();
constexpr auto p = row_of<&village::repeated>();
constexpr auto repeated = row_of<&village::repeated>();
constexpr auto n = row_of<&village::numbers>();
constexpr auto c = row_of<&village::claims>();
constexpr auto kc = row_of<&village::claims>();
constexpr auto claimed = row_of<&village::claims>();
constexpr auto listed = each(next_two(h.num_tellers));

constexpr auto tell(const auto& num_tellers, const auto& when)
{
    return from(h, f).when(f.person == h.person && when).set(told.person = f.other, told.num_tellers = num_tellers);
}
constexpr auto tell(const auto& num_tellers) { return tell(num_tellers, f.person == h.person); }
constexpr auto refer_to_claim(const auto& when)
{
    return from(c, f).when(when).set(claimed.person = f.other, claimed.tellers_claim = c.row_id, claimed.row_id = new_id<u32>());
}

constexpr rule_list copy_count{ tell(lift(h.num_tellers)) };
constexpr rule_list add_one{ tell(one_more(h.num_tellers)) };
constexpr rule_list add_one_per_person{ tell(one_more(h.num_tellers), !any(k, k.person == f.other)) };
constexpr rule_list add_one_per_count{
    tell(one_more(h.num_tellers), !any(k, k.person == f.other && k.num_tellers == one_more(h.num_tellers))),
};
constexpr rule_list add_one_unless_teller_knows{ tell(one_more(h.num_tellers), !any(k, k.person == h.person && k.num_tellers == 5u)) };
constexpr rule_list add_one_unless_repeated{ tell(one_more(h.num_tellers), !any(p, p.person == f.other)) };
constexpr rule_list add_one_through_another_table{
    from(h, f).when(f.person == h.person).set(repeated.person = f.other, repeated.num_tellers = h.num_tellers),
    from(p, f).when(f.person == p.person).set(told.person = f.other, told.num_tellers = one_more(p.num_tellers)),
};
constexpr rule_list add_one_with_and_without_any{ add_one_per_person[0], add_one[0] };
constexpr rule_list add_one_to_zero{ tell(one_more(h.num_tellers), h.num_tellers == 0u) };
constexpr rule_list add_one_up_to_listed_numbers{
    from(h, f, n).when(f.person == h.person && n.value == one_more(h.num_tellers))
        .set(told.person = f.other, told.num_tellers = one_more(h.num_tellers)),
};
constexpr rule_list add_one_up_to_repeated_numbers{
    add_one_through_another_table[0],
    from(h, f, p).when(f.person == h.person && p.num_tellers == h.num_tellers)
        .set(told.person = f.other, told.num_tellers = one_more(h.num_tellers)),
};
constexpr rule_list add_one_up_to_five{ tell(one_more(h.num_tellers), is_less(h.num_tellers, 5u)) };
constexpr rule_list add_one_up_to_five_assumed{ assume_termination(add_one_up_to_five[0]) };
constexpr rule_list take_larger{
    from(h, f, n).when(f.person == h.person).set(told.person = f.other, told.num_tellers = larger_of(h.num_tellers, n.value)),
};
constexpr rule_list take_from_list{
    from(h, f, listed).when(f.person == h.person).set(told.person = f.other, told.num_tellers = listed),
};
constexpr rule_list refer_to_claims{ refer_to_claim(f.person == c.person) };
constexpr rule_list refer_to_claim_per_person{ refer_to_claim(f.person == c.person && !any(kc, kc.person == f.other)) };

constexpr bool is_proven(const auto& rules) { return check_termination(rules).is_proven(); }
constexpr bool is_reported(const auto& rules, int rule_index, int column)
{
    auto result = check_termination(rules);
    return result.rule_index == rule_index && result.column == column;
}
static_assert(is_proven(copy_count));
static_assert(is_reported(add_one, 0, 1));
static_assert(is_proven(add_one_per_person));
static_assert(is_reported(add_one_per_count, 0, 1));
static_assert(is_reported(add_one_unless_teller_knows, 0, 1));
static_assert(is_reported(add_one_unless_repeated, 0, 1));
static_assert(is_reported(add_one_through_another_table, 1, 1));
static_assert(is_reported(add_one_with_and_without_any, 1, 1));
static_assert(is_proven(add_one_to_zero));
static_assert(is_proven(add_one_up_to_listed_numbers));
static_assert(is_reported(add_one_up_to_repeated_numbers, 1, 1));
static_assert(is_reported(add_one_up_to_five, 0, 1));
static_assert(is_proven(add_one_up_to_five_assumed));
static_assert(is_proven(take_larger));
static_assert(is_reported(take_from_list, 0, 1));
static_assert(is_reported(refer_to_claims, 0, 2));
static_assert(is_proven(refer_to_claim_per_person));

using row_counts = std::array<usize, 6>;
template<u32 NumPeople> constexpr row_counts rows_after_each_run(const auto& rules)
{
    village w;
    for (u32 i = 0; i < NumPeople; i++)
    {
        u32 next = (i + 1) % NumPeople;
        w.friends.add({i, next});
        w.friends.add({next, i});
    }
    w.heard.add({0, 0});
    w.commit();
    row_counts counts{};
    for (usize& count : counts)
    {
        for (const rule& r : rules)
            run(&w, r);
        w.commit();
        count = w.heard.count;
    }
    return counts;
}
static_assert(rows_after_each_run<2>(copy_count) == row_counts{2, 2, 2, 2, 2, 2});
static_assert(rows_after_each_run<2>(add_one) == row_counts{2, 3, 4, 5, 6, 7});
static_assert(rows_after_each_run<2>(add_one_per_person) == row_counts{2, 2, 2, 2, 2, 2});
static_assert(rows_after_each_run<2>(add_one_per_count) == row_counts{2, 3, 4, 5, 6, 7});
static_assert(rows_after_each_run<5>(copy_count) == row_counts{3, 5, 5, 5, 5, 5});
static_assert(rows_after_each_run<5>(add_one) == row_counts{3, 6, 10, 15, 20, 25});

constexpr bool has_message(const rule& r, bool has_location)
{
    rule rules[] = {r};
    auto message = message_of(check_termination(rules), rules);
    std::string_view text{message.data(), message.size()};
    constexpr std::string_view expected = "rule 0 may never stop, because a row it adds can lead to another one with a new value in column 1. "
                                          "Compare the other columns with !any(), or mark the rule with assume_termination().";
    return text.ends_with(expected) && text.contains("test-termination.cpp:") == has_location && (text.size() > expected.size()) == has_location;
}
constexpr rule without_location(rule r)
{
    r.location = {};
    return r;
}
static_assert(has_message(add_one[0], true));
static_assert(has_message(without_location(add_one[0]), false));

#ifdef MISTAKE
constexpr const auto& compiled_rules = add_one;
#else
constexpr const auto& compiled_rules = add_one_per_person;
#endif

int main()
{
    village w;
    run_compiled<compiled_rules, 0>(&w);
    for (u32 i = 0; i < 1'100'000; i++)
        w.numbers.add({i});
    w.numbers.commit();
    std::printf("%zu rows, with a warning each for 10,000, 100,000 and 1,000,000\n", w.numbers.count);
}
