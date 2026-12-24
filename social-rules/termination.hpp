#pragma once

struct termination_result
{
    int rule_index = -1, column = -1;

    constexpr bool is_proven() const { return rule_index < 0; }
};

// A run ends when no rule finds a new row, which has to happen if every column has finitely many possible values.
// These are the argument-restricted programs of Lierler and Lifschitz (ICLP 2009), extended with !any().
struct termination_check
{
    // Only the first rule with a target has the flags for that table's columns.
    struct column_flags
    {
        usize num_columns;
        floormat::HeapArray<bool[]> flags;

        constexpr bool& operator[](usize rule_index, usize column) { return flags[rule_index * num_columns + column]; }
        constexpr bool operator[](usize rule_index, usize column) const { return flags[rule_index * num_columns + column]; }
    };

    const rule* rules;
    usize num_rules;
    column_flags is_finite = make_column_flags(false);

    constexpr column_flags make_column_flags(bool value) const
    {
        usize num_columns = 0;
        for (usize i = 0; i < num_rules; i++)
            num_columns = std::max(num_columns, rules[i].set.size());
        column_flags ret{num_columns, floormat::HeapArray<bool[]>{floormat::DefaultInit, num_rules * num_columns}};
        std::fill_n(ret.flags.get(), ret.flags.size(), value);
        return ret;
    }

    constexpr usize index_of_table(const functions* table) const
    {
        usize i = 0;
        while (i < num_rules && rules[i].target != table)
            i++;
        return i;
    }

    constexpr bool has_flag(const column_flags& flags, const functions* table, int column, bool default_flag) const
    {
        usize i = index_of_table(table);
        return i < num_rules ? flags[i, usize(column)] : default_flag;
    }

    static constexpr bool is_new_id(const node& x) { return x.kind == op::literal && x.id; }
    static constexpr bool can_make_new_value(const node& x) { return is_new_id(x) || x.kind == op::call && x.fn->can_make_new_value; }

    static constexpr bool is_same_expression(tree_view t, int i, int j)
    {
        if (i < 0 || j < 0)
            return i == j;
        const node &x = t[i], &y = t[j];
        if (x.kind != y.kind || x.col != y.col || x.slot != y.slot || x.literal != y.literal || x.id != y.id || x.fn != y.fn)
            return false;
        for (usize k = 0; k < x.arg.size(); k++)
            if (!is_same_expression(t, x.arg[k], y.arg[k]))
                return false;
        return true;
    }

    static constexpr bool has_operand(const rule& r, int i, auto&& predicate)
    {
        const node& x = r.t[i];
        // commit() gives out one id for each combination of the row's other columns.
        if (is_new_id(x))
            for (int j : r.set)
                if (!is_new_id(r.t[j]) && predicate(j))
                    return true;
        if (x.kind == op::value && predicate(r.from[usize(x.slot)].range))
            return true;
        for (int a : x.arg)
            if (a >= 0 && predicate(a))
                return true;
        return false;
    }

    static constexpr bool has_equal_expression(const rule& r, int i, auto&& predicate)
    {
        for (int c : r.conj)
        {
            const node& x = r.t[c];
            if (x.kind == op::equal || x.kind == op::columns_equal)
                for (usize k : {0u, 1u})
                    if (is_same_expression(r.t, x.arg[k], i) && predicate(x.arg[1 - k]))
                        return true;
        }
        return false;
    }

    static constexpr bool is_equal_to_literal(const rule& r, const node& column)
    {
        for (int c : r.conj)
            if (const node& x = r.t[c]; x.kind == op::column_is_literal && x.slot == column.slot && x.col == column.col)
                return true;
        return false;
    }

    constexpr bool has_finite_values(const rule& r, int i, const column_flags& assumed, int max_equalities = 1) const
    {
        const node& x = r.t[i];
        bool is_finite_itself = true;
        if (x.kind == op::column)
            is_finite_itself = has_flag(assumed, r.from[usize(x.slot)].fn, x.col, true);
        else if (x.kind == op::value || x.kind == op::literal || x.kind == op::call && !x.fn->is_predicate
                 || x.kind == op::argument || x.kind == op::unify || x.kind == op::apply_substitution)
        {
            // Assuming that the column a new value goes to is finite would prove that adding 1 to it forever ends.
            const auto& allowed = can_make_new_value(x) ? is_finite : assumed;
            is_finite_itself = !has_operand(r, i, [&](int j) { return !has_finite_values(r, j, allowed, max_equalities); });
        }
        if (is_finite_itself)
            return true;
        else if (max_equalities <= 0)
            return false;
        else
            return x.kind == op::column && is_equal_to_literal(r, x)
                || has_equal_expression(r, i, [&](int j) { return has_finite_values(r, j, assumed, max_equalities - 1); });
    }

    // Returns true when the condition is !any() over the rule's own table and compares nothing but columns with
    // what set() puts there. The rule then adds rows in only one run for each combination of those values.
    constexpr bool is_absence_of_own_rows(const rule& r, const node& negation) const
    {
        if (negation.kind != op::negate)
            return false;
        const node& own_row = r.t[negation.arg[0]];
        if (own_row.kind != op::any || own_row.fn != r.target)
            return false;
        auto is_added_value = [&](int column, int i) {
            int added = r.set[usize(column)];
            auto is_added = [&](int j) { return is_same_expression(r.t, j, added); };
            return (is_added(i) || has_equal_expression(r, i, is_added)) && has_finite_values(r, added, is_finite);
        };
        bool ret = own_row.arg[1] < 0 || is_added_value(0, own_row.arg[1]);
        if (own_row.arg[0] >= 0)
            each_conjunct(r.t, own_row.arg[0], [&](int i) {
                const node& x = r.t[i];
                if (is_literal_true(x))
                    return;
                bool is_compared_with_added = false;
                if (x.kind == op::column_is_literal && x.slot == own_row.slot)
                {
                    const node& added = r.t[r.set[usize(x.col)]];
                    is_compared_with_added = added.kind == op::literal && !is_new_id(added) && added.literal == x.literal;
                }
                else if (x.kind == op::equal || x.kind == op::columns_equal)
                    for (usize k : {0u, 1u})
                        if (const node& own = r.t[x.arg[k]]; own.kind == op::column && own.slot == own_row.slot)
                            is_compared_with_added |= is_added_value(own.col, x.arg[1 - k]);
                ret &= is_compared_with_added;
            });
        return ret;
    }

    constexpr bool has_end(const rule& r) const
    {
        if (r.is_termination_assumed)
            return true;
        for (int c : r.conj)
            if (is_absence_of_own_rows(r, r.t[c]))
                return true;
        return false;
    }

    constexpr void find_finite_columns()
    {
        for (bool has_changed = true; has_changed; )
        {
            auto candidates = make_column_flags(true);
            for (bool has_removed = true; has_removed; )
            {
                has_removed = false;
                for (usize i = 0; i < num_rules; i++)
                {
                    const rule& r = rules[i];
                    if (has_end(r))
                        continue;
                    usize table = index_of_table(r.target);
                    for (usize c = 0; c < r.set.size(); c++)
                        if (candidates[table, c] && !has_finite_values(r, r.set[c], candidates))
                        {
                            candidates[table, c] = false;
                            has_removed = true;
                        }
                }
            }
            has_changed = !std::equal(is_finite.flags.get(), is_finite.flags.get() + is_finite.flags.size(), candidates.flags.get());
            is_finite = std::move(candidates);
        }
    }

    constexpr bool has_flagged_column(const rule& r, int i, const column_flags& flags) const
    {
        const node& x = r.t[i];
        return x.kind == op::column && x.slot < int(r.from.size()) && has_flag(flags, r.from[usize(x.slot)].fn, x.col, false)
            || has_operand(r, i, [&](int j) { return has_flagged_column(r, j, flags); });
    }

    static constexpr bool has_new_value(const rule& r, int i)
    {
        return can_make_new_value(r.t[i]) || has_operand(r, i, [&](int j) { return has_new_value(r, j); });
    }

    constexpr bool is_calculated_from_itself(usize i, usize column) const
    {
        int calculated = rules[i].set[column];
        if (!has_new_value(rules[i], calculated))
            return false;
        auto dependent_columns = make_column_flags(false);
        dependent_columns[index_of_table(rules[i].target), column] = true;
        for (bool has_added = true; has_added; )
        {
            has_added = false;
            for (usize j = 0; j < num_rules; j++)
                for (usize c = 0; c < rules[j].set.size(); c++)
                    if (bool& flag = dependent_columns[index_of_table(rules[j].target), c];
                        !flag && !has_end(rules[j]) && has_flagged_column(rules[j], rules[j].set[c], dependent_columns))
                    {
                        flag = true;
                        has_added = true;
                    }
        }
        return has_flagged_column(rules[i], calculated, dependent_columns);
    }

    constexpr termination_result find_unproven_column() const
    {
        termination_result ret;
        for (usize i = 0; i < num_rules; i++)
            for (usize c = 0; c < rules[i].set.size(); c++)
                if (!is_finite[index_of_table(rules[i].target), c] && !has_end(rules[i]))
                {
                    if (is_calculated_from_itself(i, c))
                        return {int(i), int(c)};
                    if (ret.is_proven())
                        ret = {int(i), int(c)};
                }
        return ret;
    }
};

constexpr termination_result check_termination(const auto& rules)
{
    termination_check check{std::data(rules), std::size(rules)};
    check.find_finite_columns();
    return check.find_unproven_column();
}

struct termination_message
{
    floormat::HeapArray<char[]> chars;

    constexpr const char* data() const { return chars.get(); }
    constexpr usize size() const { return chars.size(); }
};

constexpr termination_message message_of(termination_result result, const auto& rules)
{
    using namespace floormat;
    termination_message message;
    usize size = 0;
    auto add_char = [&](char c) {
        if (size < message.chars.size())
            message.chars[size] = c;
        size++;
    };
    auto add_text = [&](floormat::StringView s) {
        for (char c : s)
            add_char(c);
    };
    auto add_number = [&](this const auto& self, u32 n) -> void {
        if (n >= 10)
            self(n / 10);
        add_char(char('0' + n % 10));
    };
    auto add_message = [&] {
        size = 0;
        if (const auto& location = std::data(rules)[result.rule_index].location; location.line)
        {
            add_text(location.file_name);
            add_char(':');
            add_number(location.line);
            add_text(": "_s);
        }
        add_text("rule "_s);
        add_number(u32(result.rule_index));
        add_text(" may never stop, because a row it adds can lead to another one with a new value in column "_s);
        add_number(u32(result.column));
        add_text(". Compare the other columns with !any(), or mark the rule with assume_termination()."_s);
    };
    if (!result.is_proven())
    {
        add_message();
        message.chars = floormat::HeapArray<char[]>{floormat::DefaultInit, size};
        add_message();
    }
    return message;
}

template<const auto& Rules> struct terminating_rules
{
    static constexpr termination_result result = check_termination(Rules);
    static_assert(result.is_proven(), message_of(result, Rules));
};
