#include "lisp-world.hpp"
[[noreturn]] void rule_error(const char*) { __builtin_trap(); }

constexpr auto tell_two_levels = lisp::make_rules<names, R"(
    ; an eyewitness tells a friend, and so does somebody who heard it from an eyewitness
    (<- (claims ?l ?event ?suspect [?t])
        (claims ?t ?event ?suspect [])
        (acquainted ?t ?l))
    (<- (claims ?l ?event ?suspect [?t ?x])
        (claims ?t ?event ?suspect [?x])
        (acquainted ?t ?l)
        (!= ?l ?x))
)">();

constexpr auto tell_with_rest = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t . ?earlier])
        (claims ?t ?event ?suspect ?earlier)
        (acquainted ?t ?l)
        (not (member ?l ?earlier)))
)">();

constexpr auto tell_by_column_name = lisp::make_rules<names, R"(
    (<- (claims {who ?l event ?event suspect ?suspect tellers [?t . ?earlier]})
        (claims {tellers ?earlier who ?t event ?event suspect ?suspect})
        (acquainted ?t ?l)
        (not (member ?l ?earlier)))
)">();

constexpr auto doubt_enemies = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t . ?earlier])
        (claims ?t ?event ?suspect ?earlier)
        (acquainted ?t ?l)
        (not (member ?l ?earlier)))
    (<- (doubted ?who ?event ?eyewitness)
        (claims ?who ?event ?suspect [? ?eyewitness])
        (enemies ?eyewitness ?suspect))
)">();

constexpr auto notice_same_eyewitness = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t . ?earlier])
        (claims ?t ?event ?suspect ?earlier)
        (acquainted ?t ?l)
        (not (member ?l ?earlier)))
    (<- (heard_twice ?who ?event ?x)
        (claims ?who ?event ? [?x])
        (claims ?who ?event ? [? ?x]))
)">();

constexpr auto tell_first_time_only = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t])
        (claims ?t ?event ?suspect ?)
        (acquainted ?t ?l)
        (can_tell ?t ?l ?suspect)
        (not (claims {who ?l event ?event})))
)">();

constexpr auto tell_neighbours = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t])
        (claims ?t ?event ?suspect [])
        (in ?l (neighbours_of ?t))
        (!= ?l nobody))
)">();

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

constexpr bool has_message(std::string_view text, std::string_view expected)
{
    auto result = lisp::parse(names, text);
    return std::string_view{result.error} == expected;
}
static_assert(has_message("([foo)]", "1:6: expected ']' but found ')'; the '[' is at 1:2"));
static_assert(has_message("{(foo})", "1:6: expected ')' but found '}'; the '(' is at 1:2"));
static_assert(has_message("(<- (claims ?a", "1:5: this '(' is never closed"));
static_assert(has_message("(<- a))", "1:7: this ')' closes nothing"));
static_assert(has_message("(<- (claims ?l 1 ?s [?t]) (claims ?t 1 ?s))",
                          "1:27: 3 columns given; claims has (who event suspect tellers)"));
static_assert(has_message("(<- (acquainted ?a ?b)\n    (acquainted ?b ?c))", "1:17: ?a has no value, because no table in this rule names it"));
static_assert(has_message("(<- (acquainted ?a ?b) (aquainted ?b ?a))", "1:24: no table or condition 'aquainted'"));
static_assert(has_message("(<- (doubted ?w ?w ?w) (acquainted ?w ?))", "1:17: expected unsigned int for event, found unsigned long long"));
static_assert(has_message("(<- (claims ?l ?e ?s [?a ?b ?t]) (claims ?t ?e ?s [?a ?b]) (acquainted ?t ?l))", "1:29: tellers holds at most 2"));
static_assert(has_message("(<- (claims {who ?l evnt 1}) (acquainted ?t ?l))", "1:21: no column 'evnt'; claims has (who event suspect tellers)"));
static_assert(!lisp::parse(names, "(<- [acquainted ?a ?b] (acquainted ?b ?a))").error.data()[0] == false);

#if MISTAKE == 1
constexpr auto wrong_bracket = lisp::make_rules<names, R"(
    (<- (acquainted ?a ?b)
        ([acquainted ?b ?a)])
)">();
#elif MISTAKE == 2
constexpr auto misspelt = lisp::make_rules<names, R"(
    (<- (claims ?l ?event ?suspect [?t])
        (claims ?t ?event ?suspect [])
        (aquainted ?t ?l))
)">();
#elif MISTAKE == 3
static_assert(two_levels().claims.count == 18);
#elif MISTAKE == 4
constexpr auto wrong_type = lisp::make_rules<names, R"(
    (<- (claims ?l ?suspect ?event [?t])
        (claims ?t ?event ?suspect [])
        (acquainted ?t ?l))
)">();
#endif
