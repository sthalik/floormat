#pragma once
#include "operator-tree.hpp"

namespace rule_program {

enum class step_kind : i8 { conditions, compute, each_row, each_value, any, add_row, accept };
struct step
{
    step_kind kind{};
    i8 slot = -1, next = -1;
    bool is_latest = false;
    std::array<i8, 4> arg{-1, -1, -1, -1};
    std::array<bool, 4> is_negated{};
    const functions* fn = nullptr;
};
struct program
{
    tree t;
    std::array<step, 24> steps{};
    std::array<i8, 8> new_row{-1, -1, -1, -1, -1, -1, -1, -1};
    int num_steps = 0, num_values = 5;
    const functions* target = nullptr;
};
struct row_values
{
    std::array<const void*, 5> row{};
    std::array<u64, 16> value{};
};

constexpr bool is_leaf(op kind) { return kind == op::literal || kind == op::column || kind == op::value; }

struct program_builder
{
    program p;
    int last = -1;

    constexpr int add_step(const step& s)
    {
        if (p.num_steps == int(p.steps.size()))
            rule_error("rule has too many steps");
        p.steps[usize(p.num_steps)] = s;
        if (last >= 0)
            p.steps[usize(last)].next = i8(p.num_steps);
        last = p.num_steps++;
        return last;
    }
    constexpr int make_leaf(int i)
    {
        if (i < 0 || is_leaf(p.t[i].kind))
            return i;
        else
        {
            make_args_leaves(i);
            if (p.num_values == 16)
                rule_error("rule has too many nested calls");
            i8 slot = i8(p.num_values++);
            add_step({.kind = step_kind::compute, .slot = slot, .arg = {i8(i), -1, -1, -1}});
            return p.t.add(node{.kind = op::value, .slot = slot});
        }
    }
    constexpr void make_args_leaves(int i)
    {
        for (usize k = 0; k < 3; k++)
        {
            int leaf = make_leaf(p.t[i].arg[k]);
            p.t.n[usize(i)].arg[k] = i8(leaf);
        }
    }
    constexpr void add_condition(int i)
    {
        bool is_negated = false;
        for (; p.t[i].kind == op::negate; i = p.t[i].arg[0])
            is_negated = !is_negated;
        if (p.t[i].kind == op::both && !is_negated)
            return each_conjunct(p.t, i, [&](int k) { add_condition(k); });
        if (p.t[i].kind == op::any)
        {
            node x = p.t[i];
            int key = make_leaf(x.arg[1]), any = add_step({.kind = step_kind::any, .is_negated = {is_negated}});
            last = -1;
            p.steps[usize(any)].arg[0] = i8(add_step({.kind = step_kind::each_row, .slot = x.slot, .arg = {i8(key), -1, -1, -1}, .fn = x.fn}));
            if (x.arg[0] >= 0)
                add_condition(x.arg[0]);
            add_step({.kind = step_kind::accept});
            last = any;
            return;
        }
        make_args_leaves(i);
        if (last < 0 || p.steps[usize(last)].kind != step_kind::conditions || p.steps[usize(last)].arg[3] >= 0)
            add_step({.kind = step_kind::conditions});
        step& s = p.steps[usize(last)];
        for (usize k = 0; k < 4; k++)
            if (s.arg[k] < 0)
            {
                s.arg[k] = i8(i);
                s.is_negated[k] = is_negated;
                break;
            }
    }
};
constexpr program make_program(const rule& r, usize trigger)
{
    program_builder b{{.t = r.t, .target = r.target}};
    const plan& p = r.plans[trigger];
    for (int k = 0; k <= r.from_count; k++)
    {
        for (usize i = 0; i < usize(r.conj_count); i++)
            if (p.level[i] == k)
                b.add_condition(r.conj[i]);
        if (k == r.from_count)
            break;
        auto slot = p.order[usize(k)];
        auto& source = r.from[usize(slot)];
        if (source.range >= 0)
        {
            b.make_args_leaves(source.range);
            b.add_step({.kind = step_kind::each_value, .slot = slot, .arg = {source.range, -1, -1, -1}, .fn = r.t[source.range].fn});
        }
        else
        {
            int key = b.make_leaf(p.key[usize(k)]);
            b.add_step({.kind = step_kind::each_row, .slot = slot, .is_latest = k == 0, .arg = {i8(key), -1, -1, -1}, .fn = source.fn});
        }
    }
    for (usize i = 0; i < usize(r.width); i++)
    {
        int value = r.set[i] - 1;
        b.make_args_leaves(value);
        b.p.new_row[i] = i8(value);
    }
    b.add_step({.kind = step_kind::add_row});
    return b.p;
}

[[gnu::always_inline]] constexpr u64 leaf_value(const node& x, const row_values& e)
{
    switch (x.kind)
    {
    case op::column: return x.fn->load(e.row[usize(x.slot)]);
    case op::value: return e.value[usize(x.slot)];
    default: return x.literal;
    }
}
[[gnu::always_inline]] constexpr u64 value_of(const void* w, const tree& t, int i, const row_values& e)
{
    const node& x = t[i];
    switch (x.kind)
    {
    case op::column_is_literal: return x.fn->load(e.row[usize(x.slot)]) == x.literal;
    case op::columns_equal:
    case op::equal: return leaf_value(t[x.arg[0]], e) == leaf_value(t[x.arg[1]], e);
    case op::not_equal: return leaf_value(t[x.arg[0]], e) != leaf_value(t[x.arg[1]], e);
    case op::both: return leaf_value(t[x.arg[0]], e) && leaf_value(t[x.arg[1]], e);
    case op::negate: return !leaf_value(t[x.arg[0]], e);
    case op::call: {
        u64 a[3]{};
        if (x.arg[0] >= 0)
            a[0] = leaf_value(t[x.arg[0]], e);
        if (x.arg[1] >= 0)
            a[1] = leaf_value(t[x.arg[1]], e);
        if (x.arg[2] >= 0)
            a[2] = leaf_value(t[x.arg[2]], e);
        return x.fn->invoke(w, a);
    }
    default: return leaf_value(x, e);
    }
}
[[gnu::always_inline]] constexpr bool is_condition_true(const void* w, const program& p, const step& s, usize k, const row_values& e)
{
    return s.arg[k] < 0 || bool(value_of(w, p.t, s.arg[k], e)) != s.is_negated[k];
}
[[gnu::always_inline]] constexpr bool are_conditions_true(const void* w, const program& p, const step& s, const row_values& e)
{
    return is_condition_true(w, p, s, 0, e) && is_condition_true(w, p, s, 1, e) && is_condition_true(w, p, s, 2, e) && is_condition_true(w, p, s, 3, e);
}
[[gnu::always_inline]] constexpr std::pair<usize, usize> find_rows(const void* w, const program& p, const step& s, const row_values& e)
{
    if (s.arg[0] >= 0)
        return s.fn->find(w, s.is_latest, leaf_value(p.t[s.arg[0]], e));
    else
        return {0, s.fn->count(w, s.is_latest)};
}
[[gnu::always_inline]] constexpr int list_values(const void* w, const program& p, const step& s, const row_values& e, u64* values)
{
    const node& x = p.t[s.arg[0]];
    u64 a[3]{};
    if (x.arg[0] >= 0)
        a[0] = leaf_value(p.t[x.arg[0]], e);
    if (x.arg[1] >= 0)
        a[1] = leaf_value(p.t[x.arg[1]], e);
    if (x.arg[2] >= 0)
        a[2] = leaf_value(p.t[x.arg[2]], e);
    return s.fn->list(w, a, values);
}
[[gnu::always_inline]] constexpr void compute_column(const void* w, const program& p, usize k, const row_values& e, u64* values)
{
    if (p.new_row[k] >= 0)
        values[k] = value_of(w, p.t, p.new_row[k], e);
}
[[gnu::always_inline]] constexpr void add_new_row(void* w, const program& p, const row_values& e)
{
    u64 values[8]{};
    compute_column(w, p, 0, e, values);
    compute_column(w, p, 1, e, values);
    compute_column(w, p, 2, e, values);
    compute_column(w, p, 3, e, values);
    compute_column(w, p, 4, e, values);
    compute_column(w, p, 5, e, values);
    compute_column(w, p, 6, e, values);
    compute_column(w, p, 7, e, values);
    p.target->add(w, values);
}

template<const program& P, int I> [[gnu::always_inline]] constexpr bool run_from_step(void* w, row_values& e)
{
    constexpr const step& s = P.steps[I];
    if constexpr (s.kind == step_kind::conditions)
        return are_conditions_true(w, P, s, e) && run_from_step<P, s.next>(w, e);
    else if constexpr (s.kind == step_kind::each_row)
    {
        auto [first, last] = find_rows(w, P, s, e);
        for (; first != last; ++first)
        {
            e.row[s.slot] = s.fn->row_at(w, s.is_latest, first);
            if (run_from_step<P, s.next>(w, e))
                return true;
        }
        return false;
    }
    else if constexpr (s.kind == step_kind::any)
        return run_from_step<P, s.arg[0]>(w, e) != s.is_negated[0] && run_from_step<P, s.next>(w, e);
    else if constexpr (s.kind == step_kind::add_row)
    {
        add_new_row(w, P, e);
        return false;
    }
    else if constexpr (s.kind == step_kind::compute)
    {
        e.value[s.slot] = value_of(w, P.t, s.arg[0], e);
        return run_from_step<P, s.next>(w, e);
    }
    else if constexpr (s.kind == step_kind::each_value)
    {
        u64 values[32]{};
        int n = list_values(w, P, s, e, values);
        for (int i = 0; i < n; i++)
        {
            e.value[s.slot] = values[i];
            run_from_step<P, s.next>(w, e);
        }
        return false;
    }
    else
        return true;
}
template<const auto& Rules, usize R, usize Trigger> inline constexpr program program_of = make_program(Rules[R], Trigger);
template<const auto& Rules, usize R, usize Trigger> constexpr void run_trigger(void* w)
{
    if constexpr (Trigger < usize(Rules[R].from_count))
    {
        if constexpr (constexpr auto* fn = Rules[R].from[Trigger].fn; fn != nullptr)
            if (fn->count(w, true))
            {
                row_values e;
                run_from_step<program_of<Rules, R, Trigger>, 0>(w, e);
            }
        run_trigger<Rules, R, Trigger + 1>(w);
    }
}
template<const auto& Rules, usize R> constexpr void run_rule(void* w) { run_trigger<Rules, R, 0>(w); }

} // namespace rule_program
