#define INTERPRETED 1
#define COMPILED 2
#define PROGRAM 4
#include "lisp-rules.hpp"
#include "rule-program.hpp"

enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct social
{
    table<claim_row, 256> claims;
    table<friend_row, 256> acquainted;
    bool can_tell(u64, u64, u64) const;
};
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr source sight = source::sight, gossip = source::gossip;
constexpr auto names = lisp::names_from<&social::claims, &social::acquainted, &can_tell, &sight, &gossip>();

#define RULE(N) R"(
    (<- (claims ?l ?event ?suspect gossip ?t)
        (claims ?t ?event ?suspect sight ?)
        (acquainted ?t ?friend)
        (acquainted ?friend ?l)
        (not (claims {who ?l event ?event}))
        (can_tell ?t ?l )" #N "))\n"
constexpr auto rules = lisp::make_rules<names, RULE(0) RULE(1) RULE(2) RULE(3) RULE(4) RULE(5) RULE(6) RULE(7) RULE(8) RULE(9)
    RULE(10) RULE(11) RULE(12) RULE(13) RULE(14) RULE(15) RULE(16) RULE(17) RULE(18) RULE(19)>();
static_assert(rules.size() == 20);

#if FORM == INTERPRETED
void run_all(social& w)
{
    for (auto& r : rules)
        run(&w, r);
}
#else
template<usize... I> void run_each(social& w, std::index_sequence<I...>)
{
#if FORM == COMPILED
    (run_compiled<rules, I>(&w), ...);
#else
    (rule_program::run_rule<rules, I>(&w), ...);
#endif
}
void run_all(social& w) { run_each(w, std::make_index_sequence<20>{}); }
#endif
