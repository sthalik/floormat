// Runs rules with (unify …) on every two rows made of six values, and checks the new rows by an independent method.
#include "lisp-heap-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

namespace lisp = floormat::lisp;
using floormat::operator""_s;

template<template<typename, usize> typename F> struct statement_row
{
    static constexpr u32 first_list_column = 2;
    static constexpr floormat::StringView list_name = "tellers"_s;
    F<u32, 0> number;
    F<u64, 1> suspect;
    F<u64, 2> teller;
    F<u64, 3> tellers_teller;
};
struct statement_world
{
    table<statement_row> statements, added;
    constexpr void commit()
    {
        statements.commit();
        added.commit();
    }
};
constexpr u64 first_unknown = 100;
constexpr cpp_function is_unknown = [](const statement_world&, u64 person) -> bool { return person >= first_unknown; };
constexpr auto names = lisp::make_names<&statement_world::statements, &statement_world::added, &is_unknown>();

constexpr char rule_text[] = R"(
    (<- (added 1 $suspect $tellers)
        (statements 1 $suspect $tellers)
        (statements 2 $other $others)
        (unify $suspect $other)
        (unify $tellers $others))
    (<- (added 2 $other $others)
        (statements 1 $suspect $tellers)
        (statements 2 $other $others)
        (unify $suspect $other)
        (unify $tellers $others))
    (<- (added 3 $suspect $tellers)
        (unify [$other . $others] [$suspect . $tellers])
        (statements 2 $other $others)
        (statements 1 $suspect $tellers))
    (<- (added 4 $suspect $tellers)
        (statements 1 $suspect $tellers)
        (statements 2 $other $others)
        (not (unify [$suspect . $tellers] [$other . $others])))
    ; (not (unify …)) ignores what the other condition replaces
    (<- (added 5 $suspect $tellers)
        (statements 1 $suspect $tellers)
        (statements 2 $other $others)
        (unify $suspect $other)
        (not (unify $tellers $others)))
    (<- (added 6 $suspect $tellers)
        (statements 1 $suspect $tellers)
        (statements 2 $_ [$teller . $_])
        (unify $tellers [$teller]))
    ; the second pair is in one row, and is known before the first when that row is chosen first
    (<- (added 7 $suspect $tellers)
        (statements 1 $suspect $tellers)
        (statements 2 $other [$teller $tellers_teller])
        (unify $suspect $other)
        (unify $teller $tellers_teller))
)";
constexpr auto rule_tree = lisp::read_literal(rule_text);
constexpr auto rules = lisp::make_rules<names, rule_tree>();

using statement = std::array<u64, 3>;
constexpr std::array<u64, 6> values{0, 1, 2, first_unknown, first_unknown + 1, first_unknown + 2};
constexpr usize num_known_values = 3;

// Values that have to be equal have the same label.
struct equal_values
{
    std::array<usize, values.size()> labels{0, 1, 2, 3, 4, 5};

    usize label_of(u64 value) const { return labels[usize(std::find(values.begin(), values.end(), value) - values.begin())]; }
    void add(u64 a, u64 b)
    {
        usize old_label = label_of(a), new_label = label_of(b);
        for (usize& label : labels)
            if (label == old_label)
                label = new_label;
    }
    // 0 is no value, so not even an unknown person can be equal to it.
    bool has_contradiction() const { return std::count(labels.begin(), labels.end(), labels[0]) > 1 || labels[1] == labels[2]; }
    bool is_substituted(const statement& original, const statement& added) const
    {
        for (usize i = 0; i < original.size(); i++)
        {
            usize label = label_of(original[i]);
            if (label_of(added[i]) != label)
                return false;
            for (usize j = 0; j < num_known_values; j++)
                if (labels[j] == label && added[i] != values[j])
                    return false;
            for (usize j = 0; j < original.size(); j++)
                if (label_of(original[j]) == label && added[i] != added[j])
                    return false;
        }
        return true;
    }
};
static equal_values make_equal_values(const statement& a, const statement& b, usize first, usize last)
{
    equal_values ret;
    for (usize i = first; i < last; i++)
        ret.add(a[i], b[i]);
    return ret;
}

struct added_rows
{
    std::array<statement, rules.size()> rows{};
    std::array<bool, rules.size()> has_row{};
    bool operator==(const added_rows&) const = default;
};
// Only the statement with the number last_number is new when the rules run.
static added_rows find_added_rows(const statement& a, const statement& b, u32 last_number, auto&& run_rules)
{
    statement_world w;
    for (u32 number : {3 - last_number, last_number})
    {
        const auto& x = number == 1 ? a : b;
        w.statements.add({number, x[0], x[1], x[2]});
        w.commit();
    }
    run_rules(w);
    w.commit();
    added_rows ret;
    for (usize i = 0; i < w.added.count; i++)
    {
        const auto& row = w.added.rows[i];
        ret.rows[row.number - 1] = {row.suspect, row.teller, row.tellers_teller};
        ret.has_row[row.number - 1] = true;
    }
    return ret;
}
static bool is_expected(const statement& a, const statement& b, const added_rows& added)
{
    auto all = make_equal_values(a, b, 0, 3), suspects = make_equal_values(a, b, 0, 1), tellers = make_equal_values(a, b, 1, 3);
    auto single_teller = make_equal_values(a, {b[0], b[1], 0}, 1, 3);
    bool is_match = !all.has_contradiction(), has_row_5 = !suspects.has_contradiction() && tellers.has_contradiction();
    bool has_row_6 = b[1] && !single_teller.has_contradiction();
    auto same_tellers = suspects;
    same_tellers.add(b[1], b[2]);
    bool has_row_7 = b[1] && b[2] && !same_tellers.has_contradiction();
    if (added.has_row != std::array{is_match, is_match, is_match, !is_match, has_row_5, has_row_6, has_row_7})
        return false;
    else if (has_row_7 && !same_tellers.is_substituted(a, added.rows[6]))
        return false;
    else if (has_row_5 && !suspects.is_substituted(a, added.rows[4]) || has_row_6 && !single_teller.is_substituted(a, added.rows[5]))
        return false;
    else if (!is_match)
        return added.rows[3] == a;
    else
        return added.rows[0] == added.rows[1] && all.is_substituted(a, added.rows[0]) && all.is_substituted(b, added.rows[1])
            && all.is_substituted(a, added.rows[2]);
}

int main()
{
    auto heap_rules = lisp::read_rules({rule_text, sizeof(rule_text) - 1}, {}, {names.data(), names.size()});
    if (heap_rules.has_error())
    {
        std::printf("%.*s\n", int(heap_rules.error.size()), heap_rules.error.data());
        return 1;
    }
    std::array<statement, 1000> statements;
    usize num_statements = 0;
    for (u64 suspect : values)
        for (u64 teller : values)
            for (u64 tellers_teller : values)
                if (teller || !tellers_teller)
                    statements[num_statements++] = {suspect, teller, tellers_teller};

    u32 num_pairs = 0, num_matches = 0, num_errors = 0;
    for (usize i = 0; i < num_statements; i++)
        for (usize j = 0; j < num_statements; j++)
        {
            const auto &a = statements[i], &b = statements[j];
            bool has_error = false;
            added_rows interpreted;
            for (u32 last_number : {1u, 2u})
            {
                interpreted = find_added_rows(a, b, last_number, [](statement_world& w) {
                    for (const auto& r : rules)
                        run(&w, r);
                });
                auto compiled = find_added_rows(a, b, last_number, [](statement_world& w) {
                    [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<rules, R>(&w), ...); }(std::make_index_sequence<rules.size()>{});
                });
                has_error |= !is_expected(a, b, interpreted) || interpreted != compiled;
            }
            auto loaded = find_added_rows(a, b, 1, [&](statement_world& w) {
                for (usize k = 0; k < heap_rules.rules.size(); k++)
                    run(&w, heap_rules.rules[k]);
            });
            has_error |= interpreted != loaded;
            num_pairs++;
            num_matches += interpreted.has_row[0];
            if (has_error && num_errors++ < 10)
                std::printf("(%u %u %u) and (%u %u %u)\n", u32(a[0]), u32(a[1]), u32(a[2]), u32(b[0]), u32(b[1]), u32(b[2]));
        }
    std::printf("%u pairs of rows, %u matches, %u errors\n", num_pairs, num_matches, num_errors);
    return num_errors || !num_matches || num_matches == num_pairs;
}
