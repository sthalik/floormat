// Rules that are each written in Lisp and in C++. Most C++ versions state the conditions in another order.
#pragma once
#include "lisp-world.hpp"
#include "lisp-heap-rules.hpp"

namespace lisp = floormat::lisp;

constexpr char lisp_text[] = R"(
    ; an eyewitness tells a friend
    (<- (claims $l $event $suspect [$t])
        (claims $t $event $suspect [])
        (acquainted $t $l))
    ; so does anybody else, with the conditions in another order
    (<- (claims $l $event $suspect [$t $x])
        (!= $l $x)
        (acquainted $t $l)
        (claims $t $event $suspect [$x]))
    ; too long a list adds no row
    (<- (claims $l $event $suspect [$t . $earlier])
        (enemies $t $l)
        (claims $t $event $suspect $earlier))
    (<- (claims $l $event $suspect [$t . $earlier])
        (claims $t $event $suspect $earlier)
        (not (enemies $t $suspect))
        (acquainted $t $l)
        (not (member $l $earlier)))
    (<- (doubted $who $event $first)
        (claims {event $event who $who tellers [$first . $rest] . $_})
        (member player $rest))
    (<- (heard_twice $who $event $x)
        (claims $who $event $_ [$x])
        (claims $who $event $_ [$_ $x]))
    (<- (doubted $a 2 $a)
        (enemies $a $a)
        (can_tell $a player $a))
    ; the table in (not …) is searched by its first column, then without one
    (<- (doubted $a $event $b)
        (claims $a $event $b $_)
        (not (acquainted $a $b)))
    (<- (doubted $a $event $b)
        (claims $b $event $a $_)
        (not (claims {event $event suspect $b . $_})))
    (<- (heard_twice $a $event $a)
        (claims $a $event $_ [player])
        (not (claims $_ $event $a [$_ . $_])))
    ; the tellers of two different claims are the same list
    (<- (heard_twice $a 3 $b)
        (claims $a $_ $_ $list)
        (claims $b $_ $_ $list)
        (acquainted $a $b))
    ; one claim's list is the rest of the other's
    (<- (heard_twice $a 5 $b)
        (claims $a $_ $_ [$_ . $list])
        (claims $b $_ $_ $list))
    (<- (heard_twice $a 6 $b)
        (claims $b $_ $_ $list)
        (claims $a $_ $_ [$_ . $list]))
    (assume-termination
        (<- (acquainted $n $who)
            (acquainted $who $_)
            (in $n (neighbours_of $who))
            (not (can_tell $n player $n))))
    ; $b is known from a table, so the list only confirms it
    (<- (enemies $b $a)
        (enemies $a $b)
        (in $b (neighbours_of $a)))
    (<- (heard_twice (smaller_id (smaller_id $a $b) player) 4 $m)
        (acquainted $a $b)
        (in $n (neighbours_of $b))
        (in $m (neighbours_of $n)))
    (<- (feelings $who angry #t #\b -2)
        (feelings $who calm #f $_ $_)
        (enemies $who $_))
    (<- (feelings $who $m $d $c -1)
        (feelings $x $m $d $c -2)
        (= $m angry)
        (not (= $c #\a))
        (acquainted $x $who)
        (not (!= $d #t)))
    (<- (acquainted $a $b)
        (feelings $a $m $_ $c $s)
        (feelings $b $m $_ $c $s)
        (!= $a $b))
    (assume-termination
        (<- (claims $who (next_event $event) $_s [])
            (claims $who $event $_s $_)
            (not (claims $_ (next_event $event) $_ $_))
            (= $event 1)))
    ; the new row gets an id, which this world's commit() leaves at 0
    (<- (doubted (new-id) 7 $who)
        (enemies $who $_))
    ; a list that names its first two values
    (<- (claims $l $event $suspect [$t $x . $earlier])
        (claims $t $event $suspect [$x . $earlier])
        (enemies $t $l)
        (!= $l $x))
    ; a suspect of 0 is nobody, and so in no list
    (<- (doubted $who 8 $suspect)
        (claims $who $_ $suspect $list)
        (member $suspect $list))
    (<- (doubted $who 9 $suspect)
        (claims $who $_ $suspect $list)
        (not (member $suspect $list)))
)";
constexpr auto lisp_tree = lisp::read_literal(lisp_text);
constexpr auto lisp_rules = lisp::make_rules<names, lisp_tree>();

constexpr auto claim = row_of<&social::claims>();
constexpr auto other_claim = row_of<&social::claims>();
constexpr auto friends = row_of<&social::acquainted>();
constexpr auto foes = row_of<&social::enemies>();
constexpr auto doubt = row_of<&social::doubted>();
constexpr auto echo = row_of<&social::heard_twice>();
constexpr auto feeling = row_of<&social::feelings>();
constexpr auto other_feeling = row_of<&social::feelings>();
constexpr auto friends_neighbour = each(neighbours_of(friends.who));
constexpr auto foes_neighbour = each(neighbours_of(foes.who));
constexpr auto near = each(neighbours_of(friends.other));
constexpr auto near_near = each(neighbours_of(near));

constexpr auto tell(const auto& listener, const auto& tellers_teller, const auto& when, const auto&... rows)
{
    return from(claim, rows...).when(when)
        .set(other_claim.who = listener, other_claim.event = claim.event, other_claim.suspect = claim.suspect,
             other_claim.teller = claim.who, other_claim.tellers_teller = tellers_teller);
}
constexpr auto is_eyewitness = claim.teller == nobody;
constexpr auto is_secondhand = claim.teller != nobody && claim.tellers_teller == nobody;
constexpr auto is_rest_of_list = claim.teller != nobody && other_claim.teller == claim.tellers_teller && other_claim.tellers_teller == nobody;
constexpr rule_list cpp_rules{
    tell(friends.other, nobody, is_eyewitness && friends.who == claim.who, friends),
    tell(friends.other, claim.teller, is_secondhand && friends.who == claim.who && friends.other != claim.teller, friends),
    tell(foes.other, claim.teller, foes.who == claim.who && claim.tellers_teller == nobody, foes),
    tell(friends.other, claim.teller,
         claim.tellers_teller == nobody && friends.who == claim.who && friends.other != claim.teller
             && !any(foes, foes.who == claim.who && foes.other == claim.suspect), friends),
    from(claim).when(claim.tellers_teller == player)
        .set(doubt.who = claim.who, doubt.event = claim.event, doubt.person = claim.teller),
    from(claim, other_claim)
        .when(is_secondhand && other_claim.who == claim.who && other_claim.event == claim.event && other_claim.tellers_teller == claim.teller)
        .set(echo.who = claim.who, echo.event = claim.event, echo.person = claim.teller),
    from(foes).when(foes.who == foes.other && foes.who != player)
        .set(doubt.who = foes.who, doubt.event = u32{2}, doubt.person = foes.who),
    from(claim).when(!any(friends, friends.who == claim.who && friends.other == claim.suspect))
        .set(doubt.who = claim.who, doubt.event = claim.event, doubt.person = claim.suspect),
    from(claim).when(!any(other_claim, other_claim.event == claim.event && other_claim.suspect == claim.who))
        .set(doubt.who = claim.suspect, doubt.event = claim.event, doubt.person = claim.who),
    from(claim)
        .when(claim.teller == player && claim.tellers_teller == nobody
              && !any(other_claim, other_claim.event == claim.event && other_claim.suspect == claim.who && other_claim.teller != nobody))
        .set(echo.who = claim.who, echo.event = claim.event, echo.person = claim.who),
    from(claim, other_claim, friends)
        .when(claim.teller == other_claim.teller && claim.tellers_teller == other_claim.tellers_teller
              && friends.who == claim.who && friends.other == other_claim.who)
        .set(echo.who = claim.who, echo.event = u32{3}, echo.person = other_claim.who),
    from(claim, other_claim).when(is_rest_of_list)
        .set(echo.who = claim.who, echo.event = u32{5}, echo.person = other_claim.who),
    from(claim, other_claim).when(is_rest_of_list)
        .set(echo.who = claim.who, echo.event = u32{6}, echo.person = other_claim.who),
    from(friends, friends_neighbour).when(friends_neighbour == player)
        .set(friends.who = player, friends.other = friends.who),
    from(foes, foes_neighbour).when(foes_neighbour == foes.other)
        .set(foes.who = foes.other, foes.other = foes.who),
    from(friends, near, near_near).when(friends.who != nobody)
        .set(echo.who = smaller_id(player, smaller_id(friends.other, friends.who)), echo.event = u32{4}, echo.person = near_near),
    from(feeling, foes).when(feeling.feeling == mood::calm && !(feeling.is_drunk == true) && foes.who == feeling.who)
        .set(feeling.who = feeling.who, feeling.feeling = mood::angry, feeling.is_drunk = true, feeling.initial = U'b', feeling.strength = i8{-2}),
    from(feeling, friends)
        .when(feeling.strength == i8{-2} && feeling.feeling == mood::angry && feeling.initial != U'a' && feeling.is_drunk == true
              && friends.who == feeling.who)
        .set(feeling.who = friends.other, feeling.feeling = mood::angry, feeling.is_drunk = true, feeling.initial = feeling.initial,
             feeling.strength = i8{-1}),
    from(feeling, other_feeling)
        .when(feeling.feeling == other_feeling.feeling && feeling.initial == other_feeling.initial
              && feeling.strength == other_feeling.strength && feeling.who != other_feeling.who)
        .set(friends.who = feeling.who, friends.other = other_feeling.who),
    from(claim).when(claim.event == u32{1} && !any(other_claim, other_claim.event == u32{2}))
        .set(claim.who = claim.who, claim.event = u32{2}, claim.suspect = claim.suspect, claim.teller = nobody, claim.tellers_teller = nobody),
    from(foes).when(lift(true)).set(doubt.who = new_id<u64>(), doubt.event = u32{7}, doubt.person = foes.who),
    tell(foes.other, claim.teller, claim.teller != nobody && foes.who == claim.who && foes.other != claim.teller && claim.tellers_teller == nobody, foes),
    from(claim).when(claim.suspect != nobody && !(claim.teller != claim.suspect && claim.tellers_teller != claim.suspect))
        .set(doubt.who = claim.who, doubt.event = u32{8}, doubt.person = claim.suspect),
    from(claim).when(!(claim.suspect != nobody && !(claim.teller != claim.suspect && claim.tellers_teller != claim.suspect)))
        .set(doubt.who = claim.who, doubt.event = u32{9}, doubt.person = claim.suspect),
};
