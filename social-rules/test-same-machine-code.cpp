// Compiles a single rule, written in Lisp or in C++, so that check-lisp-rules.sh can compare the machine code.
#include "lisp-and-cpp-rules.hpp"
[[noreturn]] void rule_error(const char*) { std::abort(); }

constexpr auto tell_with(const auto& listener, const auto& teller, const auto& tellers_teller, const auto& when, const auto&... rows)
{
    return from(rows...).when(when)
        .set(other_claim.who = listener, other_claim.event = claim.event, other_claim.suspect = claim.suspect,
             other_claim.teller = teller, other_claim.tellers_teller = tellers_teller);
}
// Returns rule I in C++, with the same conditions and copied columns as in Lisp, in the same order.
template<usize I> constexpr auto cpp_rule_in_lisp_order()
{
    if constexpr (I == 1)
        return tell_with(friends.other, friends.who, claim.teller, friends.other != claim.teller && claim.who == friends.who
                             && claim.teller != nobody && claim.tellers_teller == nobody, friends, claim);
    else if constexpr (I == 2)
        return tell_with(foes.other, foes.who, claim.teller, claim.who == foes.who && claim.tellers_teller == nobody, foes, claim);
    else if constexpr (I == 3)
        return tell_with(friends.other, claim.who, claim.teller, !any(foes, foes.who == claim.who && foes.other == claim.suspect)
                             && friends.who == claim.who
                             && !(friends.other != nobody && !(claim.teller != friends.other && claim.tellers_teller != friends.other))
                             && claim.tellers_teller == nobody, claim, friends);
    else if constexpr (I == 4)
        return from(claim).when(claim.teller != nobody && !(claim.tellers_teller != player))
                .set(doubt.who = claim.who, doubt.event = claim.event, doubt.person = claim.teller);
    else if constexpr (I == 5)
        return from(claim, other_claim).when(claim.teller != nobody && claim.tellers_teller == nobody && other_claim.who == claim.who
                             && other_claim.event == claim.event && other_claim.tellers_teller == claim.teller && other_claim.tellers_teller != nobody)
                .set(echo.who = claim.who, echo.event = claim.event, echo.person = claim.teller);
    else if constexpr (I == 6)
        return from(foes).when(foes.other == foes.who && can_tell(foes.who, player, foes.who))
                .set(doubt.who = foes.who, doubt.event = u32{2}, doubt.person = foes.who);
    else if constexpr (I == 10)
        return from(claim, other_claim, friends).when(other_claim.teller == claim.teller && other_claim.tellers_teller == claim.tellers_teller
                             && friends.who == claim.who && friends.other == other_claim.who)
                .set(echo.who = claim.who, echo.event = u32{3}, echo.person = other_claim.who);
    else if constexpr (I == 12)
        return from(claim, other_claim).when(other_claim.teller != nobody && other_claim.tellers_teller == claim.teller && claim.tellers_teller == nobody)
                .set(echo.who = other_claim.who, echo.event = u32{6}, echo.person = claim.who);
    else if constexpr (I == 15)
        return from(friends, near, near_near).when(lift(true))
                .set(echo.who = smaller_id(smaller_id(friends.who, friends.other), player), echo.event = u32{4}, echo.person = near_near);
    else if constexpr (I == 17)
        return from(feeling, friends).when(feeling.strength == i8{-2} && feeling.feeling == mood::angry && feeling.initial != U'a'
                             && friends.who == feeling.who && feeling.is_drunk == true)
                .set(feeling.who = friends.other, feeling.feeling = feeling.feeling, feeling.is_drunk = feeling.is_drunk,
                     feeling.initial = feeling.initial, feeling.strength = i8{-1});
    else if constexpr (I == 18)
        return from(feeling, other_feeling).when(other_feeling.feeling == feeling.feeling && other_feeling.initial == feeling.initial
                             && other_feeling.strength == feeling.strength && feeling.who != other_feeling.who)
                .set(friends.who = feeling.who, friends.other = other_feeling.who);
    else if constexpr (I == 19)
        return from(claim).when(!any(other_claim, other_claim.event == next_event(claim.event)) && claim.event == u32{1})
                .set(claim.who = claim.who, claim.event = next_event(claim.event), claim.suspect = claim.suspect, claim.teller = nobody, claim.tellers_teller = nobody);
    else
        return cpp_rules[I];
}
// check-lisp-rules.sh compiles this many rules.
static_assert(lisp_rules.size() == 24 && std::size(cpp_rules) == 24);
constexpr auto find_rule()
{
    if constexpr (IS_LISP)
        return lisp_rules[RULE_INDEX];
    else
        return cpp_rule_in_lisp_order<RULE_INDEX>();
}
constexpr rule_list single_rule{assume_termination(find_rule())};
void run_single_rule(social& w) { run_compiled<single_rule, 0>(&w); }
