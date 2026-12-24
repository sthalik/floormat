// Runs rules with more tables, conditions, variables, columns and arguments than the other tests use, and compares
// the new rows with an independent computation.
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
    static constexpr u32 first_list_column = 1;
    static constexpr floormat::StringView list_name = "people"_s;
    F<u32, 0> number;
    F<u64, 1> person_1;
    F<u64, 2> person_2;
    F<u64, 3> person_3;
    F<u64, 4> person_4;
    F<u64, 5> person_5;
    F<u64, 6> person_6;
    F<u64, 7> person_7;
    F<u64, 8> person_8;
    F<u64, 9> person_9;
};
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct path_row
{
    F<u64, 0> person_1;
    F<u64, 1> person_2;
    F<u64, 2> person_3;
    F<u64, 3> person_4;
    F<u64, 4> person_5;
    F<u64, 5> person_6;
    F<u64, 6> person_7;
};
struct long_rule_world
{
    table<statement_row> statements, combined;
    table<friend_row> friends, sums;
    table<path_row> paths;
    void commit()
    {
        statements.commit();
        combined.commit();
        friends.commit();
        sums.commit();
        paths.commit();
    }
};
constexpr u64 first_unknown = 100;
constexpr usize num_multiples = 40;
struct number_list
{
    std::array<u64, num_multiples> values;
    constexpr const u64* begin() const { return values.data(); }
    constexpr const u64* end() const { return values.data() + values.size(); }
};
constexpr cpp_function is_unknown = [](const long_rule_world&, u64 person) -> bool { return person >= first_unknown; };
constexpr cpp_function is_sum = [](const long_rule_world&, u64 sum, u64 a, u64 b, u64 c, u64 d, u64 e) -> bool {
    return sum == a + b + c + d + e;
};
constexpr cpp_function first_multiples_of = [](const long_rule_world&, u64 x) {
    number_list ret{};
    for (usize i = 0; i < ret.values.size(); i++)
        ret.values[i] = x * (i + 1);
    return ret;
};
constexpr auto names = lisp::make_names<&long_rule_world::statements, &long_rule_world::combined, &long_rule_world::friends,
                                        &long_rule_world::sums, &long_rule_world::paths, &is_unknown, &is_sum, &first_multiples_of>();

constexpr char rule_text[] = R"(
    (<- (combined 1 $people)
        (statements 1 $people)
        (statements 2 [$a $b $c $d $e $f $g $h $i])
        (statements 3 [$j $k $l $m $n $o $p $q $r])
        (statements 4 $people_4)
        (statements 5 $people_5)
        (statements 6 $people_6)
        (unify $people [$a $b $c $d $e $f $g $h $i])
        (unify $people [$j $k $l $m $n $o $p $q $r])
        (unify $people $people_4)
        (unify $people $people_5)
        (unify $people $people_6))
    (<- (paths $a $b $c $d $e $f $g)
        (friends $a $b) (friends $b $c) (friends $c $d) (friends $d $e) (friends $e $f) (friends $f $g)
        (!= $a $b) (!= $a $c) (!= $a $d) (!= $a $e) (!= $a $f) (!= $a $g)
        (!= $b $c) (!= $b $d) (!= $b $e) (!= $b $f) (!= $b $g)
        (!= $c $d) (!= $c $e) (!= $c $f) (!= $c $g)
        (!= $d $e) (!= $d $f) (!= $d $g)
        (!= $e $f) (!= $e $g)
        (!= $f $g))
    (assume-termination
        (<- (sums $a $sum)
            (statements $_ [$a $b $c $d $e . $_])
            (in $sum (first_multiples_of $a))
            (is_sum $sum $a $b $c $d $e)))
)";
constexpr auto rule_tree = lisp::read_literal(rule_text);
constexpr auto rules = lisp::make_rules<names, rule_tree>();

constexpr auto s = row_of<&long_rule_world::statements>();
constexpr auto f_1 = row_of<&long_rule_world::friends>();
constexpr auto f_2 = row_of<&long_rule_world::friends>();
constexpr auto f_3 = row_of<&long_rule_world::friends>();
constexpr auto f_4 = row_of<&long_rule_world::friends>();
constexpr auto f_5 = row_of<&long_rule_world::friends>();
constexpr auto f_6 = row_of<&long_rule_world::friends>();
constexpr auto new_path = row_of<&long_rule_world::paths>();
constexpr auto new_sum = row_of<&long_rule_world::sums>();
constexpr auto multiple = each(first_multiples_of(s.person_1));
constexpr rule_list cpp_rules{
    from(f_1, f_2, f_3, f_4, f_5, f_6)
        .when(f_2.who == f_1.other && f_3.who == f_2.other && f_4.who == f_3.other && f_5.who == f_4.other && f_6.who == f_5.other
              && f_1.who != f_1.other && f_1.who != f_2.other && f_1.who != f_3.other && f_1.who != f_4.other
              && f_1.who != f_5.other && f_1.who != f_6.other && f_1.other != f_2.other && f_1.other != f_3.other
              && f_1.other != f_4.other && f_1.other != f_5.other && f_1.other != f_6.other && f_2.other != f_3.other
              && f_2.other != f_4.other && f_2.other != f_5.other && f_2.other != f_6.other && f_3.other != f_4.other
              && f_3.other != f_5.other && f_3.other != f_6.other && f_4.other != f_5.other && f_4.other != f_6.other
              && f_5.other != f_6.other)
        .set(new_path.person_1 = f_1.who, new_path.person_2 = f_1.other, new_path.person_3 = f_2.other, new_path.person_4 = f_3.other,
             new_path.person_5 = f_4.other, new_path.person_6 = f_5.other, new_path.person_7 = f_6.other),
    assume_termination(from(s, multiple)
        .when(is_sum(multiple, s.person_1, s.person_2, s.person_3, s.person_4, s.person_5) && s.person_5 != u64{0})
        .set(new_sum.who = s.person_1, new_sum.other = multiple)),
};

using world_function = void(*)(long_rule_world&);
static void run_interpreted(long_rule_world& w, const auto& rule_views)
{
    for (usize i = 0; i < std::size(rule_views); i++)
        run(&w, rule_views[i]);
}
template<const auto& Rules> static void run_all_compiled(long_rule_world& w)
{
    [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<Rules, R>(&w), ...); }(std::make_index_sequence<std::size(Rules)>{});
}
static const auto loaded_rules = lisp::read_rules({rule_text, sizeof(rule_text) - 1}, {}, {names.data(), names.size()});
constexpr std::array<world_function, 5> lisp_and_cpp_runs{
    run_all_compiled<rules>,
    [](long_rule_world& w) { run_interpreted(w, rules); },
    [](long_rule_world& w) { run_interpreted(w, loaded_rules.rules); },
    run_all_compiled<cpp_rules>,
    [](long_rule_world& w) { run_interpreted(w, cpp_rules); },
};
constexpr usize num_lisp_runs = 3;

using statement = std::array<u64, 9>;
constexpr u32 num_statements = 6;
// Statement i names person i, and the first three statements name persons 7 to 9 too.
static statement make_statement(u32 number)
{
    statement ret;
    for (u32 i = 0; i < ret.size(); i++)
        ret[i] = i % num_statements + 1 == number ? i + 1 : first_unknown * number + i;
    return ret;
}
static void add_statement(long_rule_world& w, u32 number, const statement& x)
{
    w.statements.add({number, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], x[8]});
}

static u32 num_errors = 0;
static void check(bool is_expected, const char* text, usize run_index, u32 number)
{
    if (!is_expected)
    {
        num_errors++;
        std::printf("%s: wrong rows in run %zu, case %u\n", text, run_index, number);
    }
}
static void test_combined_statements(usize run_index, u32 last_number, bool has_contradiction)
{
    long_rule_world w;
    for (u32 i = 0; i < num_statements; i++)
    {
        u32 number = (last_number + i) % num_statements + 1;
        auto x = make_statement(number);
        if (has_contradiction && number == last_number)
            x[number % num_statements] = 50;
        add_statement(w, number, x);
        w.commit();
        lisp_and_cpp_runs[run_index](w);
        w.commit();
    }
    bool is_expected = w.combined.count == (has_contradiction ? 0 : 1);
    if (is_expected && !has_contradiction)
        is_expected = as_tuple(w.combined.rows[0]) == std::tuple{1u, u64{1}, u64{2}, u64{3}, u64{4}, u64{5}, u64{6}, u64{7}, u64{8}, u64{9}};
    check(is_expected, has_contradiction ? "contradicting statements" : "statements", run_index, last_number);
}
static void test_sums(usize run_index)
{
    constexpr u64 last_multiple = 2 * num_multiples;
    long_rule_world w;
    add_statement(w, 1, {2, 3, 4, 5, last_multiple - 14, 0, 0, 0, 0});
    add_statement(w, 2, {3, 3, 4, 5, 60, 0, 0, 0, 0});
    add_statement(w, 3, {2, 3, 4, 5, last_multiple - 12, 0, 0, 0, 0});
    add_statement(w, 4, {4, 4, 4, 4, 0, 0, 0, 0, 0});
    w.commit();
    lisp_and_cpp_runs[run_index](w);
    w.commit();
    check(w.sums.count == 2 && as_tuple(w.sums.rows[0]) == std::tuple{u64{2}, last_multiple}
          && as_tuple(w.sums.rows[1]) == std::tuple{u64{3}, u64{75}}, "sums", run_index, 0);
}

constexpr u32 num_people = 8, path_length = 7;
struct friendships
{
    std::array<std::array<bool, num_people>, num_people> flags{};
};
static u32 random_state = 1;
static u32 next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    return random_state ^= random_state << 5;
}
// Compares the rows with all paths that start with the people in path, in the order of their numbers.
static bool has_paths(const long_rule_world& w, const friendships& f, std::array<u64, path_length>& path, usize num_chosen, usize& row_index)
{
    if (num_chosen == path_length)
        return row_index < w.paths.count && as_tuple(w.paths.rows[row_index++]) == std::tuple_cat(path);
    for (u64 next = 1; next <= num_people; next++)
    {
        if (std::find(path.begin(), path.begin() + num_chosen, next) != path.begin() + num_chosen)
            continue;
        if (num_chosen && !f.flags[path[num_chosen - 1] - 1][next - 1])
            continue;
        path[num_chosen] = next;
        if (!has_paths(w, f, path, num_chosen + 1, row_index))
            return false;
    }
    return true;
}
static usize test_paths(usize run_index, u32 number)
{
    friendships f;
    long_rule_world w;
    random_state = number + 1;
    for (u32 i = 0; i < num_people; i++)
        for (u32 j = 0; j < num_people; j++)
            f.flags[i][j] = next_random() % 100 < 45;
    // The friendships arrive in three parts, so that each plan of the rule is needed.
    for (u32 part = 0; part < 3; part++)
    {
        for (u32 i = 0; i < num_people; i++)
            for (u32 j = 0; j < num_people; j++)
                if (f.flags[i][j] && (i * num_people + j) % 3 == part)
                    w.friends.add({i + 1, j + 1});
        w.commit();
        lisp_and_cpp_runs[run_index](w);
        w.commit();
    }
    std::array<u64, path_length> path{};
    usize num_rows = 0;
    check(has_paths(w, f, path, 0, num_rows) && num_rows == w.paths.count, "paths", run_index, number);
    return num_rows;
}

int main()
{
    if (loaded_rules.has_error())
    {
        std::printf("%.*s\n", int(loaded_rules.error.size()), loaded_rules.error.data());
        return 1;
    }
    usize num_paths = 0;
    for (usize i = 0; i < lisp_and_cpp_runs.size(); i++)
    {
        if (i < num_lisp_runs)
            for (u32 last_number = 1; last_number <= num_statements; last_number++)
                for (bool has_contradiction : {false, true})
                    test_combined_statements(i, last_number, has_contradiction);
        test_sums(i);
        for (u32 number = 0; number < 30; number++)
            num_paths += test_paths(i, number);
    }
    const rule& longest = rules[0];
    std::printf("%zu values and operators, %zu tables, %zu conditions; %zu paths, %u errors\n",
                usize(longest.t.nodes.size()), longest.from.size(), longest.conj.size(), num_paths, num_errors);
    return num_errors || !num_paths;
}
