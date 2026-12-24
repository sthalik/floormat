#define INTERPRETED 1
#define COMPILED 2
#define TYPED 3
#if FORM == TYPED
#include "typed-expressions.hpp"
#else
#include "operator-tree.hpp"
#endif
#ifndef ENGINE_ONLY
enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct social { table<claim_row, 256> claims; table<friend_row, 256> acquainted; bool can_tell(u64, u64, u64) const; };
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr auto c = row_of<&social::claims>();
constexpr auto k = row_of<&social::claims>();
constexpr auto n = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
constexpr auto b = row_of<&social::acquainted>();
#define RULE(...) from(c, a, b).when(c.from == source::sight && a.who == c.who && b.who == a.other && !any(k, k.who == b.other && k.event == c.event) && can_tell(c.who, b.other, __VA_ARGS__)) \
    .set(n.who = b.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who)
#if HAS_OWN_ROWS
#define NUMBERED(N) [] { constexpr auto c = row_of<&social::claims>(); constexpr auto k = row_of<&social::claims>(); constexpr auto n = row_of<&social::claims>(); \
    constexpr auto a = row_of<&social::acquainted>(); constexpr auto b = row_of<&social::acquainted>(); return RULE(u64{N}); }()
#elif FORM == TYPED && !HAS_ONE_TYPE
#define NUMBERED(N) RULE(constant<u64{N}>)
#else
#define NUMBERED(N) RULE(u64{N})
#endif
#define TWENTY NUMBERED(0), NUMBERED(1), NUMBERED(2), NUMBERED(3), NUMBERED(4), NUMBERED(5), NUMBERED(6), NUMBERED(7), NUMBERED(8), NUMBERED(9), \
    NUMBERED(10), NUMBERED(11), NUMBERED(12), NUMBERED(13), NUMBERED(14), NUMBERED(15), NUMBERED(16), NUMBERED(17), NUMBERED(18), NUMBERED(19)
#if FORM == TYPED
constexpr auto rules = std::tuple{TWENTY};
void run_all(social& w) { run_rules<rules>(w); }
#else
constexpr rule rules[] = {TWENTY};
#if FORM == INTERPRETED
void run_all(social& w) { for (auto& r : rules) run(&w, r); }
#else
template<usize... I> void run_each(social& w, std::index_sequence<I...>) { (run_compiled<rules, I>(&w), ...); }
void run_all(social& w) { run_each(w, std::make_index_sequence<20>{}); }
#endif
#endif
#endif
