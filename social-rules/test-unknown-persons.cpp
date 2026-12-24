#include "operator-tree.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message) { std::puts(message); __builtin_trap(); }
enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct identified_row { F<u64, 0> who; F<u64, 1> unknown; F<u64, 2> person; F<source, 3> from; F<u64, 4> teller; };
constexpr u64 unknown_bit = u64{1} << 63;
constexpr u64 unknown_culprit(u32 event) { return unknown_bit | event; }
struct social
{
    table<claim_row, 64> claims;
    table<friend_row, 16> acquainted;
    table<identified_row, 64> identified;
    constexpr void learn_identity(u64 who, u64 unknown, u64 person, u64 teller)
    {
        identified.add({who, unknown, person, source::gossip, teller});
        if (person & unknown_bit)
            identified.add({who, person, unknown, source::gossip, teller});
    }
    constexpr void commit() { claims.commit(); acquainted.commit(); identified.commit(); }
    constexpr u64 believed_suspect(u64 who, u32 event) const
    {
        u64 best = 0;
        int best_weight = -1;
        for (usize j = 0; j < claims.count; j++)
            if (auto& r = claims.rows[j]; r.who == who && r.event == event)
                if (int weight = (r.suspect & unknown_bit ? 0 : 100) + (r.from == source::sight ? 20 : 5); weight > best_weight)
                {
                    best = r.suspect;
                    best_weight = weight;
                }
        return best;
    }
};
constexpr auto c = row_of<&social::claims>();
constexpr auto k = row_of<&social::claims>();
constexpr auto n = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
constexpr auto i = row_of<&social::identified>();
constexpr rule identify[] = {
    from(c, i).when(i.who == c.who && i.unknown == c.suspect)
        .set(n.who = c.who, n.event = c.event, n.suspect = i.person, n.from = i.from, n.teller = i.teller),
};
constexpr rule tell_everything[] = {
    from(c, a).when(c.from == source::sight && a.who == c.who)
        .set(n.who = a.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who),
};
constexpr rule tell_the_uninformed[] = {
    from(c, a).when(c.from == source::sight && a.who == c.who && !any(k, k.who == a.other && k.event == c.event))
        .set(n.who = a.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who),
};
template<const auto& Rules> constexpr int run_until_no_new_rows(social& w, bool is_compiled)
{
    for (int runs = 0;; runs++)
    {
        w.commit();
        if (!w.claims.latest_count && !w.identified.latest_count && !w.acquainted.latest_count)
            return runs;
        if (is_compiled)
            run_compiled<Rules, 0>(&w);
        else
            run(&w, Rules[0]);
    }
}
constexpr u32 bob_killed = 1, shop_robbed = 2;
constexpr u64 witness = 10, listener = 11, informant = 12, alice = 20, carol = 21, liar = 9;
constexpr bool links_unknown_culprits(bool is_compiled)
{
    social w;
    u64 killer = unknown_culprit(bob_killed), robber = unknown_culprit(shop_robbed);
    w.claims.add({witness, bob_killed, killer, source::sight, witness});
    w.claims.add({witness, shop_robbed, robber, source::sight, witness});
    w.claims.add({listener, bob_killed, killer, source::gossip, witness});
    run_until_no_new_rows<identify>(w, is_compiled);
    bool is_unknown_at_first = w.believed_suspect(witness, bob_killed) & unknown_bit;
    w.learn_identity(witness, killer, robber, informant);
    run_until_no_new_rows<identify>(w, is_compiled);
    bool is_still_unknown = w.believed_suspect(witness, bob_killed) & unknown_bit;
    w.learn_identity(witness, robber, alice, informant);
    w.learn_identity(listener, killer, carol, liar);
    int runs = run_until_no_new_rows<identify>(w, is_compiled);
    return is_unknown_at_first && is_still_unknown && runs == 2
        && w.believed_suspect(witness, shop_robbed) == alice && w.believed_suspect(witness, bob_killed) == alice
        && w.believed_suspect(listener, bob_killed) == carol;
}
static_assert(links_unknown_culprits(false) && links_unknown_culprits(true));
template<const auto& Rules> constexpr usize claims_heard_after(u64 earlier_suspect)
{
    social w;
    w.claims.add({listener, bob_killed, earlier_suspect, source::gossip, liar});
    w.acquainted.add({witness, listener});
    run_until_no_new_rows<Rules>(w, true);
    w.claims.add({witness, bob_killed, alice, source::sight, witness});
    run_until_no_new_rows<Rules>(w, true);
    usize heard = 0;
    for (usize j = 0; j < w.claims.count; j++)
        heard += w.claims.rows[j].who == listener && w.claims.rows[j].suspect == alice;
    return heard;
}
int main()
{
    std::printf("a lie first, then the truth: with the check %zu, without %zu claims naming the killer\n", claims_heard_after<tell_the_uninformed>(carol), claims_heard_after<tell_everything>(carol));
    std::printf("an unknown culprit first: with the check %zu, without %zu\n", claims_heard_after<tell_the_uninformed>(unknown_culprit(bob_killed)), claims_heard_after<tell_everything>(unknown_culprit(bob_killed)));
}
