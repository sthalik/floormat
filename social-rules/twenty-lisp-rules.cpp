// The rules of twenty-rules.cpp in Lisp. STAGE is how far they are compiled.
#define HEADERS 0
#define TEXT 1
#define TYPE 2
#define RULES 3
#define COMPILED 4
#include "lisp-rules.hpp"

#if STAGE >= TEXT
enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row
{
    F<u64, 0> who;
    F<u32, 1> event;
    F<u64, 2> suspect;
    F<source, 3> from;
    F<u64, 4> teller;
};
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct social
{
    table<claim_row> claims;
    table<friend_row> acquainted;
    bool can_tell(u64, u64, u64) const;
};
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr source sight = source::sight, gossip = source::gossip;
constexpr auto names = floormat::lisp::make_names<&social::claims, &social::acquainted, &can_tell, &sight, &gossip>();

#define RULE(N) R"(
    (<- (claims $l $event $suspect gossip $t)
        (claims $t $event $suspect sight $_)
        (acquainted $t $friend)
        (acquainted $friend $l)
        (not (claims {who $l event $event . $_}))
        (can_tell $t $l )" #N "))\n"
#define TEN(N) RULE(N##0) RULE(N##1) RULE(N##2) RULE(N##3) RULE(N##4) RULE(N##5) RULE(N##6) RULE(N##7) RULE(N##8) RULE(N##9)
#ifndef TEXT_OF_RULES
#define TEXT_OF_RULES TEN() TEN(1)
#endif
constexpr auto text = floormat::lisp::read_literal(TEXT_OF_RULES);
#endif
#if STAGE == TYPE
floormat::lisp::type_of<text>* type;
#elif STAGE >= RULES
constexpr auto rules = floormat::lisp::make_rules<names, text>();
#endif
#if STAGE == COMPILED
template<usize... I> void run_each(social& w, std::index_sequence<I...>) { (run_compiled<rules, I>(&w), ...); }
void run_all(social& w) { run_each(w, std::make_index_sequence<rules.size()>{}); }
#endif
