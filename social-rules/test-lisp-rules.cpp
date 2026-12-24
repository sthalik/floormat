#include "lisp-world.hpp"
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }

using floormat::StringView;
using floormat::lisp::read_literal, floormat::lisp::make_rules;

constexpr auto tell_two_levels_text = read_literal(R"(
    ; an eyewitness tells a friend, and so does somebody who heard it from an eyewitness
    (<- (claims $l $event $suspect [$t])
        (claims $t $event $suspect [])
        (acquainted $t $l))
    (<- (claims $l $event $suspect [$t $x])
        (claims $t $event $suspect [$x])
        (acquainted $t $l)
        (!= $l $x))
)");
constexpr auto tell_two_levels = make_rules<names, tell_two_levels_text>();

constexpr auto tell_with_rest_text = read_literal(R"(
    (<- (claims $l $event $suspect [$t . $earlier])
        (claims $t $event $suspect $earlier)
        (acquainted $t $l)
        (not (member $l $earlier)))
)");
constexpr auto tell_with_rest = make_rules<names, tell_with_rest_text>();

constexpr auto tell_by_column_name_text = read_literal(R"(
    (<- (claims {who $l event $event suspect $suspect tellers [$t . $earlier]})
        (claims {tellers $earlier who $t event $event suspect $suspect})
        (acquainted $t $l)
        (not (member $l $earlier)))
)");
constexpr auto tell_by_column_name = make_rules<names, tell_by_column_name_text>();

constexpr auto doubt_enemies_text = read_literal(R"(
    (<- (claims $l $event $suspect [$t . $earlier])
        (claims $t $event $suspect $earlier)
        (acquainted $t $l)
        (not (member $l $earlier)))
    (<- (doubted $who $event $eyewitness)
        (claims $who $event $suspect [$_ $eyewitness])
        (enemies $eyewitness $suspect))
)");
constexpr auto doubt_enemies = make_rules<names, doubt_enemies_text>();

constexpr auto notice_same_eyewitness_text = read_literal(R"(
    (<- (claims $l $event $suspect [$t . $earlier])
        (claims $t $event $suspect $earlier)
        (acquainted $t $l)
        (not (member $l $earlier)))
    (<- (heard_twice $who $event $x)
        (claims $who $event $_ [$x])
        (claims $who $event $_ [$_ $x]))
)");
constexpr auto notice_same_eyewitness = make_rules<names, notice_same_eyewitness_text>();

constexpr auto tell_first_time_only_text = read_literal(R"(
    (<- (claims $l $event $suspect [$t])
        (claims $t $event $suspect $_)
        (acquainted $t $l)
        (can_tell $t $l $suspect)
        (not (claims {who $l event $event . $_})))
)");
constexpr auto tell_first_time_only = make_rules<names, tell_first_time_only_text>();

constexpr auto tell_neighbours_text = read_literal(R"(
    (assume-termination
        (<- (claims $l $event $suspect [$t])
            (claims $t $event $suspect [])
            (in $l (neighbours_of $t))
            (!= $l nobody)))
)");
constexpr auto tell_neighbours = make_rules<names, tell_neighbours_text>();

constexpr social run_rules(social w, const auto& rules)
{
    if (run_until_no_new_rows(w, rules) < 0)
        w.claims.count = 0;
    return w;
}
template<const auto& Rules> constexpr social run_rules_compiled(social w)
{
    if (run_until_no_new_rows_compiled<Rules>(w) < 0)
        w.claims.count = 0;
    return w;
}
constexpr bool has_same_claims(const social& a, const social& b)
{
    for (usize i = 0; i < a.claims.count; i++)
        if (as_tuple(a.claims.rows[i]) != as_tuple(b.claims.rows[i]))
            return false;
    return a.claims.count == b.claims.count;
}

constexpr social friends() { return make_mutual_friends(5); }
constexpr social line() { return make_line_of_friends(alice); }
constexpr social line_without_enemy() { return make_line_of_friends(frank); }
constexpr social two_levels() { return run_rules(friends(), tell_two_levels); }

static_assert(two_levels().claims.count == 17);
static_assert(has_same_claims(two_levels(), run_rules_compiled<tell_two_levels>(friends())));
static_assert(has_same_claims(two_levels(), run_rules(friends(), tell_with_rest)));
static_assert(has_same_claims(two_levels(), run_rules_compiled<tell_with_rest>(friends())));
static_assert(has_same_claims(two_levels(), run_rules(friends(), tell_by_column_name)));
static_assert(run_rules(friends(), tell_first_time_only).claims.count == 5);
static_assert(run_rules_compiled<tell_first_time_only>(friends()).claims.count == 5);
static_assert(run_rules(friends(), tell_neighbours).claims.count == 2);

constexpr bool is_bob_the_last_to_hear(const social& w)
{
    auto& r = w.claims.rows[0];
    return w.claims.count == 3 && r.who == bob && r.teller == carol && r.tellers_teller == dave;
}
static_assert(is_bob_the_last_to_hear(run_rules(line(), tell_two_levels)));
static_assert(is_bob_the_last_to_hear(run_rules(line(), tell_with_rest)));

constexpr bool is_dave_doubted_only_by_bob(const social& w)
{
    auto& r = w.doubted.rows[0];
    return w.doubted.count == 1 && r.who == bob && r.person == dave;
}
static_assert(is_dave_doubted_only_by_bob(run_rules(line(), doubt_enemies)));
static_assert(run_rules_compiled<doubt_enemies>(line()).doubted.count == 1);
static_assert(run_rules(line_without_enemy(), doubt_enemies).doubted.count == 0);
static_assert(run_rules(friends(), notice_same_eyewitness).heard_twice.count == 4);
static_assert(run_rules_compiled<notice_same_eyewitness>(friends()).heard_twice.count == 4);
static_assert(run_rules(line(), notice_same_eyewitness).heard_twice.count == 0);

template<template<typename, usize> typename F> struct rumor_row
{
    static constexpr u32 first_list_column = 2;
    static constexpr StringView list_name = "tellers"_s;
    F<u64, 0> who;
    F<u32, 1> event;
    F<u64, 2> teller;
    F<u64, 3> second_teller;
    F<u64, 4> third_teller;
    F<u64, 5> fourth_teller;
};
struct rumor_world
{
    table<rumor_row> rumors;
    table<pair_row> acquainted;
    constexpr void commit()
    {
        rumors.commit();
        acquainted.commit();
    }
};
constexpr auto rumor_names = floormat::lisp::make_names<&rumor_world::rumors, &rumor_world::acquainted>();
constexpr auto tell_hearsay_text = read_literal(R"(
    (<- (rumors $l $event [$t $x . $earlier])
        (rumors $t $event [$x . $earlier])
        (acquainted $t $l)
        (!= $l $x)
        (not (member $l $earlier)))
)");
constexpr auto tell_hearsay = make_rules<rumor_names, tell_hearsay_text>();
constexpr auto tell_hearsay_with_nested_dots_text = read_literal(R"(
    (<- . ((rumors . ($l $event [$t . [$x . $earlier]]))
           (rumors $t . ($event [$x . $earlier]))
           . ((acquainted $t . ($l . ()))
              (!= $l $x)
              (not . ((member $l $earlier))))))
)");
constexpr auto tell_hearsay_with_nested_dots = make_rules<rumor_names, tell_hearsay_with_nested_dots_text>();

// Events 0 to 4 reached alice through that many people. She passes on all but the first and the last, which has no
// column left for her.
template<const auto& Rules> constexpr bool is_hearsay_told(bool is_compiled)
{
    rumor_world w;
    w.acquainted.add({alice, bob});
    for (u32 event = 0; event < 5; event++)
        w.rumors.add({alice, event, event > 0 ? carol : 0, event > 1 ? dave : 0, event > 2 ? erin : 0, event > 3 ? frank : 0});
    w.commit();
    if (is_compiled)
        run_compiled<Rules, 0>(&w);
    else
        run(&w, Rules[0]);
    w.commit();
    u32 num_told = 0;
    for (usize i = 0; i < w.rumors.count; i++)
    {
        const auto& r = w.rumors.rows[i];
        if (r.who != bob)
            continue;
        num_told++;
        if (r.event != num_told || r.teller != alice || r.second_teller != carol || r.third_teller != (r.event > 1 ? dave : 0)
            || r.fourth_teller != (r.event > 2 ? erin : 0))
            return false;
    }
    return num_told == 3;
}
static_assert(is_hearsay_told<tell_hearsay>(false) && is_hearsay_told<tell_hearsay>(true));
static_assert(is_hearsay_told<tell_hearsay_with_nested_dots>(false) && is_hearsay_told<tell_hearsay_with_nested_dots>(true));

constexpr auto find_tellers_text = read_literal(R"(
    (<- (acquainted $who 1)
        (acquainted $who $_)
        (rumors $_ $_ $list)
        (member $who $list))
    (<- (acquainted $who 2)
        (acquainted $who $_)
        (rumors $_ $_ $list)
        (not (member $who $list)))
)");
constexpr auto find_tellers = make_rules<rumor_names, find_tellers_text>();

// Returns whether both rules agree with is_expected that who is among the first num_tellers of carol and dave.
constexpr bool is_teller(u64 who, u32 num_tellers, bool is_expected)
{
    for (bool is_compiled : {false, true})
    {
        rumor_world w;
        w.acquainted.add({who, 3});
        w.rumors.add({alice, 1, num_tellers > 0 ? carol : 0, num_tellers > 1 ? dave : 0, 0, 0});
        w.commit();
        if (is_compiled)
        {
            run_compiled<find_tellers, 0>(&w);
            run_compiled<find_tellers, 1>(&w);
        }
        else
            for (const auto& r : find_tellers)
                run(&w, r);
        w.commit();
        if (w.acquainted.count != 2 || w.acquainted.rows[0].other != (is_expected ? 1 : 2))
            return false;
    }
    return true;
}
static_assert(is_teller(carol, 1, true) && is_teller(dave, 2, true));
static_assert(is_teller(dave, 1, false) && is_teller(carol, 0, false));
static_assert(is_teller(nobody, 0, false) && is_teller(nobody, 1, false) && is_teller(nobody, 2, false));

// Returns the known person whom who's guesses about event name, or nobody when they name several or none.
constexpr u64 find_only_suspect(const social& w, u64 who, u32 event)
{
    u64 suspect = nobody;
    for (usize i = 0; i < w.guesses.count; i++)
    {
        const auto& r = w.guesses.rows[i];
        if (r.who != who || r.event != event || r.suspect == nobody || r.suspect & unknown_bit)
            continue;
        if (suspect != nobody && suspect != r.suspect)
            return nobody;
        suspect = r.suspect;
    }
    return suspect;
}
constexpr cpp_function only_suspect = [](const social& w, u64 who, u32 event) -> u64 { return find_only_suspect(w, who, event); };
constexpr auto guess_names = floormat::lisp::make_names<&social::claims, &social::guesses, &social::doubted, &nobody,
                                                        &is_unknown, &only_suspect>();
constexpr auto combine_claims_text = read_literal(R"(
    ; only an example. It combines any two claims about an event that can name the same people, related or not.
    (<- (guesses $who $event $suspect $tellers)
        (claims $who $event $suspect $tellers)
        (claims $who $event $other $others)
        (unify $suspect $other)
        (unify $tellers $others))
    (<- (doubted $who $event $suspect)
        (guesses $who $event $suspect $_)
        (= $suspect (only_suspect $who $event))
        (!= $suspect nobody))
)");
constexpr auto combine_claims = make_rules<guess_names, combine_claims_text>();

struct heard_claim { u64 suspect, teller, tellers_teller; };
template<const auto& Rules = combine_claims> constexpr social make_guesses(std::initializer_list<heard_claim> claims, bool is_compiled)
{
    social w;
    for (const auto& x : claims)
        w.claims.add({bob, bob_killed, x.suspect, x.teller, x.tellers_teller});
    w.commit();
    return is_compiled ? run_rules_compiled<Rules>(std::move(w)) : run_rules(std::move(w), Rules);
}
constexpr bool has_guess(const social& w, const heard_claim& x)
{
    for (usize i = 0; i < w.guesses.count; i++)
        if (const auto& r = w.guesses.rows[i];
            r.suspect == x.suspect && r.teller == x.teller && r.tellers_teller == x.tellers_teller)
            return true;
    return false;
}
// Every claim also matches itself, so the guesses are the claims and new_guesses.
constexpr bool has_only_new_guesses(std::initializer_list<heard_claim> claims, std::initializer_list<heard_claim> new_guesses)
{
    for (bool is_compiled : {false, true})
    {
        auto w = make_guesses(claims, is_compiled);
        if (w.guesses.count != claims.size() + new_guesses.size())
            return false;
        for (const auto& list : {claims, new_guesses})
            for (const auto& x : list)
                if (!has_guess(w, x))
                    return false;
    }
    return true;
}
constexpr u64 killer = unknown_person(1), somebody = unknown_person(5), another = unknown_person(6);
static_assert(has_only_new_guesses({{alice, somebody, 0}, {killer, dave, 0}}, {{alice, dave, 0}}));
static_assert(has_only_new_guesses({{alice, somebody, 0}, {frank, dave, 0}}, {}));
static_assert(has_only_new_guesses({{somebody, somebody, 0}, {alice, dave, 0}}, {}));
static_assert(has_only_new_guesses({{somebody, killer, killer}, {killer, somebody, alice}}, {{alice, alice, alice}}));
static_assert(has_only_new_guesses({{alice, dave, 0}, {alice, dave, somebody}}, {}));
static_assert(has_only_new_guesses({{0, dave, erin}, {killer, dave, erin}}, {}));

// The same unknown killer is Alice in one guess and Frank in another.
static_assert(has_only_new_guesses({{killer, dave, somebody}, {alice, another, erin}, {frank, another, erin}},
                                   {{alice, dave, erin}, {frank, dave, erin}}));
constexpr usize num_doubted(std::initializer_list<heard_claim> claims)
{
    auto num_interpreted = make_guesses(claims, false).doubted.count, num_compiled = make_guesses(claims, true).doubted.count;
    return num_interpreted == num_compiled ? num_interpreted : usize(-1);
}
static_assert(num_doubted({{killer, dave, somebody}, {alice, another, erin}}) == 1);
static_assert(num_doubted({{killer, dave, somebody}, {alice, another, erin}, {frank, another, erin}}) == 0);

// The row that doubts Alice stays when a later claim names Frank, and find_only_suspect() changes its answer.
constexpr bool is_doubt_kept_after_later_claim(bool is_compiled)
{
    auto w = make_guesses({{killer, dave, somebody}, {alice, another, erin}}, is_compiled);
    bool is_alice_suspected = find_only_suspect(w, bob, bob_killed) == alice && w.doubted.count == 1;
    w.claims.add({bob, bob_killed, frank, another, erin});
    w.commit();
    w = is_compiled ? run_rules_compiled<combine_claims>(std::move(w)) : run_rules(std::move(w), combine_claims);
    return is_alice_suspected && find_only_suspect(w, bob, bob_killed) == nobody && w.doubted.count == 1
        && w.doubted.rows[0].person == alice;
}
static_assert(is_doubt_kept_after_later_claim(false) && is_doubt_kept_after_later_claim(true));

constexpr auto combine_three_claims_text = read_literal(R"(
    (<- (guesses $who $event $suspect $tellers)
        (claims $who $event $suspect $tellers)
        (claims $who $event $other $others)
        (claims $who $event $third $thirds)
        (unify $suspect $other)
        (unify $tellers $others)
        (unify $suspect $third)
        (unify $tellers $thirds))
)");
constexpr auto combine_three_claims = make_rules<guess_names, combine_three_claims_text>();
constexpr auto combine_four_claims_text = read_literal(R"(
    (<- (guesses $who $event $suspect $tellers)
        (claims $who $event $suspect $tellers)
        (claims $who $event $other $others)
        (claims $who $event $third $thirds)
        (claims $who $event $fourth $fourths)
        (unify $suspect $other)
        (unify $tellers $others)
        (unify $suspect $third)
        (unify $tellers $thirds)
        (unify $suspect $fourth)
        (unify $tellers $fourths))
)");
constexpr auto combine_four_claims = make_rules<guess_names, combine_four_claims_text>();
constexpr auto extend_guesses_text = read_literal(R"(
    (<- (guesses $who $event $suspect $tellers)
        (claims $who $event $suspect $tellers))
    (<- (guesses $who $event $suspect $tellers)
        (guesses $who $event $suspect $tellers)
        (claims $who $event $other $others)
        (unify $suspect $other)
        (unify $tellers $others))
)");
constexpr auto extend_guesses = make_rules<guess_names, extend_guesses_text>();

// Returns whether the rules guess that dave heard from erin that alice did it.
template<const auto& Rules> constexpr bool is_alice_guessed(std::initializer_list<heard_claim> claims, bool is_compiled)
{
    return has_guess(make_guesses<Rules>(claims, is_compiled), {alice, dave, erin});
}
constexpr std::initializer_list<heard_claim> one_person_named_in_each =
    {{alice, unknown_person(1), unknown_person(2)}, {unknown_person(3), dave, unknown_person(4)}, {unknown_person(5), unknown_person(6), erin}};
static_assert(!is_alice_guessed<combine_claims>(one_person_named_in_each, false));
static_assert(!is_alice_guessed<combine_claims>(one_person_named_in_each, true));
static_assert(is_alice_guessed<combine_three_claims>(one_person_named_in_each, false));
static_assert(is_alice_guessed<combine_three_claims>(one_person_named_in_each, true));
static_assert(is_alice_guessed<combine_four_claims>(one_person_named_in_each, true));
static_assert(is_alice_guessed<extend_guesses>(one_person_named_in_each, false));
static_assert(is_alice_guessed<extend_guesses>(one_person_named_in_each, true));

// The killer would have to be alice in the first two claims and dave in the last. A stored guess doesn't say
// that the killer was taken for alice, so only extend_guesses combines all three.
constexpr std::initializer_list<heard_claim> killer_is_alice_or_dave =
    {{killer, dave, somebody}, {alice, another, somebody}, {unknown_person(7), killer, erin}};
static_assert(!is_alice_guessed<combine_three_claims>(killer_is_alice_or_dave, false));
static_assert(!is_alice_guessed<combine_three_claims>(killer_is_alice_or_dave, true));
static_assert(!is_alice_guessed<combine_four_claims>(killer_is_alice_or_dave, false));
static_assert(!is_alice_guessed<combine_four_claims>(killer_is_alice_or_dave, true));
static_assert(is_alice_guessed<extend_guesses>(killer_is_alice_or_dave, false));
static_assert(is_alice_guessed<extend_guesses>(killer_is_alice_or_dave, true));

constexpr auto introduce_text = read_literal(R"(
    (<- (acquainted $a $c)
        (acquainted $a $b)
        (enemies $x $c)
        (= $b $x))
    (<- (acquainted $a $c)
        (acquainted $a $b)
        (enemies $b $c))
)");
constexpr auto introduce = make_rules<names, introduce_text>();
// Without (unify …), an unknown person is equal only to the same unknown person, and 0 only to 0.
constexpr bool is_equal_in_rules(u64 a, u64 b, bool is_expected)
{
    for (const auto& r : introduce)
    {
        social w;
        w.acquainted.add({alice, a});
        w.enemies.add({b, frank});
        w.commit();
        run(&w, r);
        w.commit();
        if (w.acquainted.count != (is_expected ? 2 : 1))
            return false;
    }
    return true;
}
static_assert(is_equal_in_rules(killer, killer, true) && is_equal_in_rules(nobody, nobody, true));
static_assert(is_equal_in_rules(killer, somebody, false) && is_equal_in_rules(killer, bob, false) && is_equal_in_rules(killer, nobody, false));

#if MISTAKE == 1
constexpr auto wrong_text = read_literal(R"(
    (<- (acquainted $a $b)
        ([acquainted $b $a)])
)");
constexpr auto wrong = make_rules<names, wrong_text>();
#elif MISTAKE == 2
constexpr auto wrong_text = read_literal(R"(
    (<- (claims $l $event $suspect [$t])
        (claims $t $event $suspect [])
        (aquainted $t $l))
    (<- (claims $l $suspect $event [$t])
        (claims $t $event $suspect [])
        (acquainted $t $l))
)");
constexpr auto wrong = make_rules<names, wrong_text>();
#elif MISTAKE == 3
static_assert(two_levels().claims.count == 18);
#elif MISTAKE == 4
constexpr auto wrong_text = read_literal(R"(
    (<- (acquainted $a $b) (acquainted $b $a))
    (<- (claims $who (next_event $event) $suspect []) (claims $who $event $suspect []))
)");
constexpr auto wrong = make_rules<names, wrong_text>();
#elif MISTAKE == 5
constexpr auto wrong = floormat::lisp::make_names<&social::claims, &nobody, &social::claims>();
#endif
