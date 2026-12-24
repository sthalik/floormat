#include "operator-tree.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message) { std::puts(message); __builtin_trap(); }
template<template<typename, usize> typename F> struct trust_row { F<u64, 0> who; F<u32, 1> trust; };
template<template<typename, usize> typename F> struct height_row { F<std::int32_t, 0> height; F<u64, 1> who; };
struct state { table<trust_row> trust, copied; table<height_row> heights, wanted, found; };
constexpr auto t = row_of<&state::trust>(), n = row_of<&state::copied>();
constexpr auto h = row_of<&state::heights>(), w = row_of<&state::wanted>(), f = row_of<&state::found>();
constexpr rule_list rules{
    from(t).when(t.who == t.who).set(n.who = t.who, n.trust = t.trust),
    from(w, h).when(h.height == w.height).set(f.height = h.height, f.who = h.who),
};
constexpr bool has_all_rows_after_growing(u64 num_rows, bool is_committed_each_time)
{
    table<height_row> added;
    for (u64 k = 0; k < num_rows; k++)
    {
        u64 who = k * 7 % num_rows;
        added.add({0, who});
        added.add({0, who});
        if (is_committed_each_time)
            added.commit();
    }
    added.commit();
    for (u64 k = 0; k < added.count; k++)
        if (added.rows[k].who != k)
            return false;
    return added.count == num_rows && added.latest_count == (is_committed_each_time ? 0 : num_rows);
}
static_assert(has_all_rows_after_growing(100, false) && has_all_rows_after_growing(100, true));
int main()
{
    static state s;
    s.trust.add({1, 700}); s.trust.add({2, 2500}); s.trust.add({3, 5}); s.trust.add({4, 3});
    s.trust.commit();
    s.heights.add({-5, 10}); s.heights.add({-1, 11}); s.heights.add({0, 12}); s.heights.add({3, 13});
    s.heights.commit(); s.heights.commit();
    s.wanted.add({-5, 0}); s.wanted.add({-1, 0}); s.wanted.add({0, 0}); s.wanted.add({3, 0});
    s.wanted.commit();
    run_compiled<rules, 0>(&s); run_compiled<rules, 1>(&s);
    s.copied.commit(); s.found.commit();
    for (usize i = 0; i < s.copied.count; i++) std::printf("trust %g copied as %g\n", double(s.trust.rows[i].trust), double(s.copied.rows[i].trust));
    std::printf("heights -5 -1 0 3 wanted, found:");
    for (usize i = 0; i < s.found.count; i++) std::printf(" %d", s.found.rows[i].height);
    std::puts("");
}
