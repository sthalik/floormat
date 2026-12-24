#include "lisp-world.hpp"
#include "lisp-heap-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

using floormat::StringView;
namespace lisp = floormat::lisp;

struct test_case { StringView text, message; };
#define TELL(...) "(<- (claims $l $event $suspect [$t . $earlier]) (claims $t $event $suspect $earlier) (acquainted $t $l) " __VA_ARGS__ ")"
constexpr test_case cases[]{
    {"([foo)]"_s, "1:6: expected ']' but found ')'; the '[' is at 1:2"_s},
    {"{(foo})"_s, "1:6: expected ')' but found '}'; the '(' is at 1:2"_s},
    {"(<- (claims $a"_s, "1:5: this '(' is never closed"_s},
    {"(<- a))"_s, "1:7: this ')' closes nothing"_s},

    {"foo"_s, "1:1: expected (<- new-row condition …)"_s},
    {"()"_s, "1:1: expected (<- new-row condition …)"_s},
    {"[<- (acquainted $a $b) (acquainted $b $a)]"_s, "1:1: expected (<- new-row condition …)"_s},
    {"(<- (acquainted $a $b))"_s, "1:1: expected (<- new-row condition …)"_s},
    {"(assume-termination)"_s, "1:1: expected (<- new-row condition …)"_s},
    {"(assume-termination\n (acquainted $a $b))"_s, "2:2: expected (<- new-row condition …)"_s},
    {"(<- (foo $a) (acquainted $a $_))"_s, "1:5: expected the new row, (table …)"_s},
    {"(<- (can_tell $a $a $a) (acquainted $a $_))"_s, "1:5: expected the new row, (table …)"_s},
    {"(<- [acquainted $a $b] (acquainted $b $a))"_s, "1:5: expected the new row, (table …)"_s},

    {"(<- (acquainted $a $b)\n    (aquainted $b $a))"_s, "2:5: there is no table or condition aquainted"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) nobody)"_s, "1:43: expected a condition, (name …)"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (next_event 1))"_s, "1:43: there is no table or condition next_event"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (neighbours_of $a))"_s, "1:43: there is no table or condition neighbours_of"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (player))"_s, "1:43: there is no table or condition player"_s},
    {"(<- (acquainted $a $b) (acquainted $b . $a))"_s, "1:24: expected a condition, (name …)"_s},
    {"(<- (acquainted $a $b) (= $a player) (= $b player))"_s,
     "1:27: $a has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted 1 2) (not (acquainted 1 2)))"_s,
     "1:1: a rule needs a table among its conditions, because a new row there makes it run"_s},
    {"(<- (acquainted $a player) (in $a (neighbours_of player)))"_s,
     "1:1: a rule needs a table among its conditions, because a new row there makes it run"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (not (not (acquainted $a $b))))"_s,
     "1:48: (not …) takes one condition, which can't be another (not …)"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (not))"_s,
     "1:43: (not …) takes one condition, which can't be another (not …)"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a) (not (in $a (neighbours_of $b))))"_s, "1:48: (in …) can't be negated"_s},

    {"(<- (claims $l 1 $s [$t]) (claims $t 1 $s))"_s, "1:27: 3 columns given; claims has (who event suspect tellers)"_s},
    {"(<- (acquainted $a $b $b) (acquainted $b $a))"_s, "1:5: 3 columns given; acquainted has (who other)"_s},
    {"(<- (claims {who $l evnt 1}) (acquainted $_ $l))"_s, "1:21: there is no column evnt; claims has (who event suspect tellers)"_s},
    {"(<- (acquainted {who $a $b 1}) (acquainted $a $b))"_s, "1:25: expected the name of a column; acquainted has (who other)"_s},
    {"(<- (acquainted {who $a who $b}) (acquainted $a $b))"_s, "1:25: the column who is given twice"_s},
    {"(<- (acquainted {who $a other}) (acquainted $a $_))"_s, "1:25: the column other has no value"_s},
    {"(<- (acquainted {who $a}) (acquainted $a $_))"_s,
     "1:17: the column other is left out; end with . $_ if it can hold any value"_s},
    {"(<- (acquainted {who $a . $_}) (acquainted $a $_))"_s, "1:5: the new row needs a value for the column other"_s},
    {"(<- (acquainted $a $b) (acquainted {who $a . $b}))"_s, "1:46: only $_ can follow the '.' here"_s},

    {"(<- (acquainted $a $b)\n    (acquainted $b $_c))"_s,
     "1:17: $a has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (not (enemies $a $c)))"_s,
     "1:60: $c has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (= $c $a))"_s,
     "1:46: $c has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (= $c $d))"_s,
     "1:46: $c has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (member $a $c))"_s,
     "1:54: $c has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $_) (acquainted $a $_b))"_s, "1:20: $_ stands for any value, so it can't be used here"_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (!= $a $_))"_s, "1:50: $_ stands for any value, so it can't be used here"_s},
    {"(<- (acquainted $a $a) (acquainted $a $b))"_s, "1:39: $b is used only once; call it $_b if that is intended"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (in $x (neighbours_of $a)))"_s,
     "1:47: $x is used only once; call it $_x if that is intended"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ $x))"_s, "1:41: $x is used only once; call it $_x if that is intended"_s},

    {"(<- (doubted $w $w $w) (acquainted $w $_))"_s, "1:17: expected u32 for event, found u64"_s},
    {"(<- (acquainted $a $e) (claims $a $e $_ $_))"_s, "1:20: expected u64 for other, found u32"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (claims $_ $a $_ $_))"_s, "1:54: expected u32 for event, found u64"_s},
    {"(<- (acquainted $a $a) (claims $a $e $_ $_) (can_tell $a $e $a))"_s, "1:58: expected u64, found u32"_s},
    {"(<- (acquainted $a $a) (claims $a $e $_ $_) (= $a $e))"_s, "1:51: expected u64, found u32"_s},
    {"(<- (acquainted $a $a) (claims $a $e $_ $x) (member $e $x))"_s, "1:53: expected u64, found u32"_s},
    {"(<- (acquainted $a $a) (feelings $a 1 $_ $_ $_))"_s, "1:37: expected mood, found a number"_s},
    {"(<- (acquainted $a $a) (feelings $a player $_ $_ $_))"_s, "1:37: expected mood for feeling, found u64"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ 1 $_ $_))"_s, "1:40: expected bool, found a number"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ calm $_ $_))"_s, "1:40: expected bool for is_drunk, found mood"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ $_ #t $_))"_s, "1:43: expected char32_t for initial, found bool"_s},
    {"(<- (acquainted $a $a) (feelings $a #\\a $_ $_ $_))"_s, "1:37: expected mood for feeling, found char32_t"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ $_ $_ 128))"_s, "1:46: this number doesn't fit i8"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ $_ $_ -129))"_s, "1:46: this number doesn't fit i8"_s},
    {"(<- (acquainted $a $a) (feelings $a $_ $_ $_ 1.5))"_s, "1:46: this number doesn't fit i8"_s},
    {"(<- (acquainted $a -1) (acquainted $a $_))"_s, "1:20: this number doesn't fit u64"_s},
    {"(<- (acquainted $a $a) (acquainted $a \"Bob\"))"_s, "1:39: a rule can't hold a string"_s},
    {"(<- (acquainted $a $a) (acquainted $a Bob))"_s, "1:39: there is no constant Bob"_s},
    {"(<- (acquainted $a $a) (acquainted $a claims))"_s, "1:39: there is no constant claims"_s},
    {"(<- (acquainted $a $a) (acquainted $a (foo $a)))"_s,
     "1:39: expected a value, or a call of a C++ function that returns one"_s},
    {"(<- (acquainted $a $a) (acquainted $a [$a]))"_s,
     "1:39: expected a value, or a call of a C++ function that returns one"_s},
    {"(<- (acquainted $a (neighbours_of $a)) (acquainted $a $_))"_s,
     "1:20: expected a value, or a call of a C++ function that returns one"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (can_tell $a $a))"_s, "1:43: can_tell takes 3 arguments, 2 given"_s},
    {"(<- (acquainted $a (smaller_id $a)) (acquainted $a $_))"_s, "1:20: smaller_id takes 2 arguments, 1 given"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (= $a))"_s, "1:43: a comparison takes two values"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (= 1 1))"_s,
     "1:43: one of the values has to be a variable, a constant's name or a call"_s},
    {"(<- (feelings $a calm (new-id) #\\a 1) (acquainted $a $_))"_s, "1:23: expected bool, found a new id"_s},

    {"(<- (claims $l $e $s [$a $b $t]) (claims $t $e $s [$a $b]) (acquainted $t $l))"_s, "1:22: tellers holds at most 2 values"_s},
    {"(<- (claims $l $e $s $_) (claims $l $e $s [$_ $_ $_]))"_s, "1:43: tellers holds at most 2 values"_s},
    {"(<- (claims $l $e $s $l) (claims $l $e $s $_))"_s, "1:22: $l is one value, expected a list"_s},
    {"(<- (claims $l $e $s 1) (claims $l $e $s $_))"_s, "1:22: expected a [list] or a variable that stands for one"_s},
    {"(<- (claims $l $e $s ($l)) (claims $l $e $s $_))"_s, "1:22: expected a [list] or a variable that stands for one"_s},
    {"(<- (claims $l $e $s [$x]) (claims $l $e $s $x))"_s, "1:23: $x is a list, expected one value"_s},
    {"(<- (acquainted $x $x) (claims $_ $_ $_ $x))"_s, "1:17: $x is a list, expected one value"_s},
    {"(<- (claims $l $e $s [$l 0]) (claims $l $e $s $_))"_s, "1:26: a list can't hold 0, because 0 marks its end"_s},
    {"(<- (claims $l $e $s [nobody]) (claims $l $e $s $_))"_s, "1:23: a list can't hold 0, because 0 marks its end"_s},
    {"(<- (acquainted $a $a) (acquainted $a $b) (member $a $b))"_s, "1:54: $b is one value, expected a list"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (member $a))"_s, "1:43: expected (member value $list)"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (member $a [$a]))"_s, "1:54: expected a variable that stands for a list"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ $list) (member nobody $list))"_s,
     "1:56: a list can't hold 0, because 0 marks its end"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ [player . player]))"_s, "1:51: expected a variable that stands for a list"_s},

    {"(<- (acquainted $a $x) (acquainted $a $_) (in $x))"_s,
     "1:43: expected (in $variable (function …)) with a C++ function that returns a list"_s},
    {"(<- (acquainted $a $x) (acquainted $a $_) (in $x (smaller_id $a $a)))"_s,
     "1:43: expected (in $variable (function …)) with a C++ function that returns a list"_s},
    {"(<- (acquainted $a $x) (acquainted $a $_) (in $x (neighbours_of $x)))"_s,
     "1:1: the arguments of an (in …) condition need a value that it lists itself"_s},
    {"(<- (acquainted $x $y) (acquainted $_ $_) (in $x (neighbours_of $y)) (in $y (neighbours_of $x)))"_s,
     "1:1: the arguments of an (in …) condition need a value that it lists itself"_s},
    {"(<- (acquainted $a $a) (enemies $a $_) (enemies $_ $a) (enemies $_ $a) (enemies $_ $a) (enemies $a $_))"_s,
     ""_s},

    {"(<- (claims $l $event $s []) (claims $l $e $s $_) (= $event (next_event $e)))"_s,
     "1:54: $event has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (claims $l (next_event $e) $s []) (claims $l $e $s $_))"_s,
     "1:1: this rule may never stop, because a row it adds can lead to another one with a new value for event; "
     "check for a row with the same other columns in (not …), or put the rule in (assume-termination …)"_s},
    {"(<- (acquainted $a $b) (acquainted $b $a))\n(<- (enemies $a $b) (enemies $b $a))\n  (<- (claims (new-id) $e $s []) (claims $s $e $_ $_))"_s,
     "3:3: this rule may never stop, because a row it adds can lead to another one with a new value for who; "
     "check for a row with the same other columns in (not …), or put the rule in (assume-termination …)"_s},

    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a))"_s, "1:43: (unify …) takes two values or two lists"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a player $a))"_s, "1:43: (unify …) takes two values or two lists"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a [$a]))"_s, "1:43: (unify …) takes two values or two lists"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ $list) (not (unify $list player)))"_s,
     "1:53: (unify …) takes two values or two lists"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a $b))"_s,
     "1:53: $b has no value, because no table outside (not …) names it and no (in …) lists it"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a $_))"_s, "1:53: $_ stands for any value, so it can't be used here"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify [$a . $_] [$a]))"_s,
     "1:56: $_ stands for any value, so it can't be used here"_s},
    {"(<- (acquainted $a $a) (claims $a $e $_ $_) (unify $a $e))"_s, "1:55: expected u64, found u32"_s},
    {"(<- (acquainted $a $a) (claims $a $e $_ $_) (unify [player $e] [$a $a]))"_s, "1:60: expected u64, found u32"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ $list) (unify [$a . $a] $list))"_s, "1:61: $a is one value, expected a list"_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ $list) (unify [$list] $list))"_s, "1:56: $list is a list, expected one value"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify [$a 0] [$a player]))"_s, "1:54: a list can't hold 0, because 0 marks its end"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify [nobody] [$a]))"_s, "1:51: a list can't hold 0, because 0 marks its end"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify [$a $a $a $a $a $a $a $a $a] []))"_s, ""_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a (neighbours_of $a)))"_s,
     "1:53: expected a value, or a call of a C++ function that returns one"_s},
    {"(<- (acquainted $a $a) (acquainted $a $_) (unify $a (smaller_id $a)))"_s, "1:53: smaller_id takes 2 arguments, 1 given"_s},
    {"(<- (acquainted (new-id) $a) (acquainted $a $_b) (acquainted $_ $c) (unify $a $c))"_s,
     "1:1: this rule may never stop, because a row it adds can lead to another one with a new value for who; "
     "check for a row with the same other columns in (not …), or put the rule in (assume-termination …)"_s},
    {"(<- (acquainted (new-id) $b) (acquainted $a $b) (unify $b $a))"_s,
     "1:1: this rule may never stop, because a row it adds can lead to another one with a new value for who; "
     "check for a row with the same other columns in (not …), or put the rule in (assume-termination …)"_s},

    {"(<- (acquainted (new-id) $b) (acquainted $_ $b))"_s, ""_s},
    {"(<- (acquainted $a $b) (acquainted $a $b) (unify [$a . $list] [$b]) (claims $a $_ $_ $list) (unify [] []))"_s, ""_s},
    {"(<- (acquainted $a 0) (acquainted $a $b) (not (unify [] [])) (unify (smaller_id $a $b) player) (is_unknown $b))"_s, ""_s},
    {"(<- (acquainted . ($a $b)) . ((acquainted {who $a . {other $b . ()}}) . ((!= . ($a $b)))))"_s, ""_s},
    {"(<- (acquainted $a $a) (claims $a $_ $_ [$_ . ($_ $_)]))"_s, "1:47: expected a variable that stands for a list"_s},
    {TELL(), ""_s},
    {TELL("(not (member $l $earlier))"), ""_s},
    {TELL("(member $l $earlier)"), ""_s},
    {"(assume-termination (<- (claims $l (next_event $e) $s []) (claims $l $e $s $_)))"_s, ""_s},
    {"(<- (feelings $a angry #f #\\( -128) (feelings $a calm #t #\\x41 127) (= $a player) (!= nobody $a))"_s, ""_s},
    {""_s, ""_s},
    {"; nothing"_s, ""_s},
};

constexpr usize max_case_size = 200;
template<usize I> struct compiled_case
{
    static constexpr auto tree = lisp::read_text<max_case_size>(cases[I].text);

    template<auto P, typename... Rules>
    static constexpr lisp::error_message message_of_rules(lisp::list_type<0, P, Rules...>)
    {
        std::array<heap_rule, sizeof...(Rules)> owned_rules{};
        std::array<rule, sizeof...(Rules)> rules{};
        lisp::error_message first_message;
        u32 i = 0;
        ([&] {
            lisp::rule_matcher<names> matcher{{.names = {names.data(), names.size()}, .file_name = {}}};
            matcher.convert(Rules{}, P.of_item[i]);
            if (!first_message.size())
                first_message = std::move(matcher.error);
            owned_rules[i] = std::move(matcher.r);
            rules[i] = owned_rules[i].view();
            i++;
        }(), ...);
        if (first_message.size())
            return first_message;
        else
            return lisp::message_of(check_termination(rules), {rules.data(), rules.size()}, {names.data(), names.size()});
    }
    static constexpr lisp::error_message message()
    {
        if constexpr (tree.has_error())
            return message_of(tree);
        else
            return message_of_rules(lisp::type_of<tree>{});
    }
};
template<usize I> constexpr bool has_same_message_at_compile_time = [] {
    static_assert(lisp::is_same_text(compiled_case<I>::message(), cases[I].message), compiled_case<I>::message());
    return true;
}();
template<usize... I> constexpr usize first_other_message(std::index_sequence<I...>)
{
    usize first = 0;
    (void)((has_same_message_at_compile_time<I> && ++first) && ...);
    return first;
}
static_assert(first_other_message(std::make_index_sequence<std::size(cases)>{}) == std::size(cases));

// Each of these stops, but together they count events up forever.
constexpr auto doubt_text = lisp::read_literal("(<- (doubted $who $event $suspect) (claims $who $event $suspect $_))");
constexpr auto doubt_rules = lisp::make_rules<names, doubt_text>();
constexpr StringView claim_text = "(<- (claims $who (next_event $event) $suspect []) (doubted $who $event $suspect))"_s;

static bool has_message_for_nested_calls(usize depth, StringView message)
{
    constexpr StringView start = "(<- (acquainted $a "_s, call = "(smaller_id "_s, argument = " player)"_s;
    constexpr StringView end = ") (acquainted $a $_))"_s;
    floormat::HeapArray<char[]> text{floormat::DefaultInit, start.size() + depth * (call.size() + argument.size()) + 2 + end.size()};
    char* at = std::copy(start.begin(), start.end(), text.get());
    for (usize i = 0; i < depth; i++)
        at = std::copy(call.begin(), call.end(), at);
    *at++ = '$';
    *at++ = 'a';
    for (usize i = 0; i < depth; i++)
        at = std::copy(argument.begin(), argument.end(), at);
    std::copy(end.begin(), end.end(), at);
    auto result = lisp::read_rules({text.get(), text.size()}, {}, {names.data(), names.size()});
    return lisp::is_same_text(result.error, message);
}
static bool is_loop_through_other_rules_an_error()
{
    StringView file_name = "claims.lisp"_s;
    auto alone = lisp::read_rules(claim_text, file_name, {names.data(), names.size()});
    auto together = lisp::read_rules(claim_text, file_name, {names.data(), names.size()}, {doubt_rules.data(), doubt_rules.size()});
    return !alone.has_error() && alone.rules.size() == 1 && alone.rules[0].location.line == 1 && alone.rules[0].location.file_name.isEmpty()
        && together.has_error() && together.rules.size() == 0
        && StringView{together.error}.hasPrefix("claims.lisp:1:1: this rule may never stop"_s);
}
static bool is_unify_without_is_unknown_an_error()
{
    static_assert(lisp::is_same_text(names[names.size() - 1].name, "is_unknown"_s));
    auto result = lisp::read_rules("(<- (acquainted $a $a) (acquainted $a $b) (unify $a $b))"_s, {}, {names.data(), names.size() - 1});
    return lisp::is_same_text(result.error, "1:43: (unify …) needs a C++ function is_unknown that takes one value and returns a bool"_s);
}

int main()
{
    u32 num_errors = 0;
    if (!is_unify_without_is_unknown_an_error())
        num_errors++, std::puts("wrong message for (unify …) without is_unknown");
    if (!has_message_for_nested_calls(256, {}))
        num_errors++, std::puts("wrong message for 256 nested calls");
    for (usize depth : {257, 200'000})
        if (!has_message_for_nested_calls(depth, "1:3092: calls can be nested 256 deep at most"_s))
            num_errors++, std::puts("wrong message for too many nested calls");
    if (!is_loop_through_other_rules_an_error())
        num_errors++, std::puts("the other rules were ignored");
    for (const auto& x : cases)
    {
        auto result = lisp::read_rules(x.text, {}, {names.data(), names.size()});
        StringView message = result.error;
        if (!lisp::is_same_text(message, x.message))
        {
            std::printf("%.*s\n  expected %.*s\n  found    %.*s\n", int(x.text.size()), x.text.data(),
                        int(x.message.size()), x.message.data(), int(message.size()), message.data());
            num_errors++;
        }
    }
    std::printf("%zu texts, %u wrong messages\n", std::size(cases), num_errors);
    return num_errors != 0;
}
