#define INTERPRETED 1
#define COMPILED 2
#define TYPED 3
#define BY_HAND 4
#include <chrono>
#include <cstdio>
#include <cstdlib>
#if FORM == TYPED
#include "typed-expressions.hpp"
#else
#include "operator-tree.hpp"
#endif
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }
enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct social { table<claim_row> claims; table<friend_row> acquainted; bool can_tell(u64, u64, u64) const; };
[[gnu::noinline]] bool social::can_tell(u64 x, u64 y, u64 z) const { asm volatile(""); return y != z && x != y; }
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr auto c = row_of<&social::claims>();
constexpr auto k = row_of<&social::claims>();
constexpr auto n = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
#if HAS_CHECK
#define NOT_YET_HEARD && !any(k, k.who == a.other && k.event == c.event)
#else
#define NOT_YET_HEARD
#endif
#define TELL_FRIENDS from(c, a).when(c.from == source::sight && a.who == c.who NOT_YET_HEARD && can_tell(c.who, a.other, c.suspect)) \
    .set(n.who = a.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who)
#if FORM == TYPED
constexpr auto rules = std::tuple{TELL_FRIENDS};
#elif FORM != BY_HAND
constexpr rule_list rules{TELL_FRIENDS};
#endif
#if FORM == BY_HAND
template<typename Row> std::pair<const Row*, const Row*> rows_with_first(const Row* b, usize count, u64 v)
{
    auto [first, last] = find_first(b, count, v);
    return {b + first, b + last};
}
static void tell_friend(social& w, const auto& c, const auto& a)
{
    if (c.from != source::sight)
        return;
#if HAS_CHECK
    auto [k, last] = rows_with_first(w.claims.rows.get(), w.claims.count, a.other);
    for (; k != last; ++k)
        if (k->event == c.event)
            return;
#endif
    if (w.can_tell(c.who, a.other, c.suspect))
        w.claims.add({a.other, c.event, c.suspect, source::gossip, c.who});
}
#endif
[[gnu::noinline]] void run_once(social& w)
{
#if FORM == INTERPRETED
    run(&w, rules[0]);
#elif FORM == COMPILED
    run_compiled<rules, 0>(&w);
#elif FORM == TYPED
    run_rules<rules>(w);
#else
    for (usize j = 0; j < w.claims.latest_count; j++)
    {
        auto& c = w.claims.latest[j];
        for (auto [a, last] = rows_with_first(w.acquainted.rows.get(), w.acquainted.count, c.who); a != last; ++a)
            tell_friend(w, c, *a);
    }
    for (usize j = 0; j < w.acquainted.latest_count; j++)
    {
        auto& a = w.acquainted.latest[j];
        for (auto [c, last] = rows_with_first(w.claims.rows.get(), w.claims.count, a.who); c != last; ++c)
            tell_friend(w, *c, a);
    }
#endif
}
static social w, start;
static void copy_rows(auto& to, usize& num_copied, const auto& from, usize count)
{
    reserve_rows(to, 0, count);
    std::copy_n(from.get(), count, to.get());
    num_copied = count;
}
static void copy_table(auto& to, const auto& from)
{
    copy_rows(to.rows, to.count, from.rows, from.count);
    copy_rows(to.latest, to.latest_count, from.latest, from.latest_count);
    to.fresh_count = 0;
}
static void copy_world(social& to, const social& from)
{
    copy_table(to.claims, from.claims);
    copy_table(to.acquainted, from.acquainted);
}
static void add_claim(u64 who, u64 event, source from, u64 teller) { w.claims.add({who, u32(event), 999999, from, teller}); }
int main(int argc, char** argv)
{
    char scene = argv[1][0], mode = argv[2][0];
    int times = argc > 3 ? std::atoi(argv[3]) : 0;
    bool is_new_friend = scene != 'a';
    if (scene == 'a')
        for (u64 j = 1; j <= 128; j++)
            add_claim(j, 7, source::sight, j);
    else if (scene == 'b')
        for (u64 j = 1; j <= 4096; j++)
            add_claim(j, 7, source::sight, j);
    else
        for (u64 j = 1; j <= 64; j++)
            for (u64 event = 1; event <= 64; event++)
                add_claim(j, event, source::sight, j);
    for (u64 j = is_new_friend ? 2 : 1; j <= 128; j++)
        w.acquainted.add({j, j % 128 + 1});
    w.claims.commit();
    w.acquainted.commit();
    w.acquainted.commit();
    if (is_new_friend)
    {
        w.claims.commit();
        w.acquainted.add({1, 2});
        w.acquainted.commit();
    }
    run_once(w);
    std::printf("%zu rows ", w.claims.fresh_count);
    w.claims.fresh_count = 0;
    copy_world(start, w);
    auto run_times = [&](int count) {
        auto from = std::chrono::steady_clock::now();
        for (int j = 0; j < count; j++)
        {
            asm volatile("" ::: "memory");
            if (mode != 'r')
                copy_world(w, start);
            if (mode != 'c')
                run_once(w);
            if (mode == 'm')
                w.claims.commit();
            else
                w.claims.fresh_count = 0;
        }
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / count;
    };
    if (times)
        run_times(times);
    else
    {
        int count = 1;
        while (run_times(count) * count < 1e7)
            count *= 2;
        for (int j = 0; j < 20; j++)
            std::printf("%.1f ", run_times(count));
    }
    std::puts("");
}
