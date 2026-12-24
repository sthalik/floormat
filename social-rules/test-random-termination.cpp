// Built by check-termination.sh, which makes set() callable at run time.
#include "operator-tree.hpp"
#include <cstdio>
#include <cstdlib>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

template<template<typename, usize> typename F> struct pair_row { F<u32, 0> first; F<u32, 1> second; };
template<template<typename, usize> typename F> struct number_row { F<u32, 0> value; };
template<template<typename, usize> typename F> struct claim_row { F<u32, 0> person; F<u32, 1> tellers_claim; F<u32, 2> row_id; };

struct world
{
    table<pair_row> a, b;
    table<number_row> numbers;
    table<claim_row> claims;
    u32 num_ids = 1;

    void give_ids_to_claims()
    {
        usize num_new = 0;
        for (usize i = 0; i < claims.fresh_count; i++)
        {
            auto r = claims.fresh[i];
            auto is_same = [&](const auto& x) { return x.person == r.person && x.tellers_claim == r.tellers_claim; };
            if (std::none_of(claims.rows.get(), claims.rows.get() + claims.count, is_same))
            {
                r.row_id = num_ids++;
                claims.fresh[num_new++] = r;
            }
        }
        claims.fresh_count = num_new;
    }
    void commit()
    {
        give_ids_to_claims();
        a.commit();
        b.commit();
        numbers.commit();
        claims.commit();
    }
    usize num_rows() const { return a.count + b.count + claims.count; }
    bool has_new_rows() const { return a.latest_count || b.latest_count || claims.latest_count; }
};
struct number_list { std::array<u32, 2> v; constexpr auto begin() const { return v.begin(); } constexpr auto end() const { return v.end(); } };

constexpr cpp_function one_more = [](const world&, u32 n) -> u32 { return n + 1; };
constexpr cpp_function sum_of = [](const world&, u32 x, u32 y) -> u32 { return x + y; };
constexpr cpp_function larger_of = without_new_values([](const world&, u32 x, u32 y) -> u32 { return x > y ? x : y; });
constexpr cpp_function is_less = [](const world&, u32 x, u32 y) -> bool { return x < y; };
constexpr cpp_function next_two = [](const world&, u32 n) -> number_list { return {{n + 1, n + 2}}; };

constexpr auto a = row_of<&world::a>();
constexpr auto b = row_of<&world::b>();
constexpr auto n = row_of<&world::numbers>();
constexpr auto c = row_of<&world::claims>();
constexpr auto listed = each(next_two(a.first));
constexpr auto other_a = row_of<&world::a>();
constexpr auto other_b = row_of<&world::b>();
constexpr auto other_c = row_of<&world::claims>();
constexpr auto new_a = row_of<&world::a>();
constexpr auto new_b = row_of<&world::b>();
constexpr auto new_c = row_of<&world::claims>();

struct random_rules
{
    u64 state;
    u32 rows_read = 0, target = 0;

    u32 number_below(u32 limit)
    {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return u32((state >> 33) % limit);
    }
    typed<u32> one_of(const auto&... columns)
    {
        std::array values{lift(columns)...};
        return values[number_below(u32(values.size()))];
    }
    typed<u32> column()
    {
        switch (rows_read)
        {
        case 0: return one_of(a.first, a.second);
        case 1: return one_of(b.first, b.second);
        case 2: return one_of(a.first, a.second, b.first, b.second);
        case 3: return one_of(a.first, a.second, n.value);
        case 4: return one_of(a.first, a.second, listed);
        default: return one_of(c.person, c.tellers_claim, c.row_id);
        }
    }
    typed<u32> expression()
    {
        switch (number_below(9))
        {
        case 0: return one_more(column());
        case 1: return larger_of(column(), column());
        case 2: return sum_of(column(), column());
        case 3: return lift(number_below(3));
        default: return column();
        }
    }
    typed<bool> comparison_with(const auto& other_column, const typed<u32>& added)
    {
        return number_below(8) ? other_column == added : other_column == expression();
    }
    typed<bool> absence_of(const auto& other, const auto& first, const auto& second, const typed<u32>& e, const typed<u32>& g)
    {
        switch (number_below(3))
        {
        case 0: return !any(other, comparison_with(first, e));
        case 1: return !any(other, comparison_with(second, g));
        default: return !any(other, comparison_with(first, e) && comparison_with(second, g));
        }
    }
    rule next_rule()
    {
        rows_read = number_below(6);
        target = number_below(3);
        auto e = expression(), g = expression();
        auto when = is_less(lift(0u), lift(1u));
        for (u32 num_left = number_below(3); num_left; num_left--)
            when = number_below(3) ? when && column() == expression() : when && is_less(column(), expression());
        if (!number_below(3))
            switch (number_below(8) ? target : number_below(3))
            {
            case 0: when = when && absence_of(other_a, other_a.first, other_a.second, e, g); break;
            case 1: when = when && absence_of(other_b, other_b.first, other_b.second, e, g); break;
            default: when = when && absence_of(other_c, other_c.person, other_c.tellers_claim, e, g); break;
            }
        auto finish = [&](const from_clause& rows) {
            switch (target)
            {
            case 0: return rows.when(when).set(new_a.first = e, new_a.second = g);
            case 1: return rows.when(when).set(new_b.first = e, new_b.second = g);
            default: return rows.when(when).set(new_c.person = e, new_c.tellers_claim = g, new_c.row_id = new_id<u32>());
            }
        };
        switch (rows_read)
        {
        case 0: return finish(from(a));
        case 1: return finish(from(b));
        case 2: return finish(from(a, b));
        case 3: return finish(from(a, n));
        case 4: return finish(from(a, listed));
        default: return finish(from(c));
        }
    }
};

constexpr int max_runs = 150;
constexpr usize max_rows = 1500;

bool stops(const auto& rules, random_rules& random)
{
    world w;
    for (u32 i = 0; i < 3; i++)
    {
        w.a.add({i, random.number_below(3)});
        w.b.add({random.number_below(3), i});
        w.numbers.add({i * 2});
        w.claims.add({i, random.number_below(2), 0});
    }
    w.commit();
    for (int num_runs = 0; num_runs < max_runs && w.num_rows() < max_rows; num_runs++)
    {
        for (const rule& r : rules)
            run(&w, r);
        w.commit();
        if (!w.has_new_rows())
            return true;
    }
    return false;
}

int main(int, char** argv)
{
    u64 first_seed = std::strtoull(argv[1], nullptr, 10), num_seeds = std::strtoull(argv[2], nullptr, 10);
    std::array<std::array<unsigned, 2>, 2> counts{};
    for (u64 seed = first_seed; seed < first_seed + num_seeds; seed++)
    {
        random_rules random{seed * 0x9E3779B97F4A7C15u};
        std::array rules{random.next_rule(), random.next_rule(), random.next_rule()};
        if (random.number_below(2))
            rules[1] = rules[0];
        if (random.number_below(2))
            rules[2] = rules[0];
        bool is_proven = check_termination(rules).is_proven(), has_stopped = stops(rules, random);
        if (is_proven && !has_stopped)
            std::printf("seed %llu is proven but didn't stop\n", (unsigned long long)seed);
        counts[is_proven][has_stopped]++;
    }
    std::printf("proven: %u stopped, %u didn't; not proven: %u stopped, %u didn't\n", counts[1][1], counts[1][0], counts[0][1], counts[0][0]);
    return counts[1][0] ? 1 : 0;
}
