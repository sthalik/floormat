#pragma once
#include "rule-names.hpp"
#include "../lisp/types.hpp"
#include <functional>
#include <initializer_list>

namespace floormat::lisp {

struct message_part
{
    StringView text;
    u32 number = 0;
    bool is_number = false;

    constexpr message_part(StringView text): text{text} {}
    constexpr message_part(u32 number): number{number}, is_number{true} {}
};

// What a function of rule_builder returns after an error, whether it returns a bool, a node's index or a pointer.
struct failure
{
    constexpr operator bool() const { return false; }
    constexpr operator int() const { return -1; }
    template<typename T> constexpr operator T*() const { return nullptr; }
};

struct table_row
{
    const named_item* table;
    int slot;

    constexpr node column(u32 i) const
    {
        if (i < table->parameters.size())
            return {.kind = op::column, .col = int(i), .slot = slot, .fn = table->parameters[i].fn};
        else
            return {.kind = op::literal};
    }
    constexpr const scalar_type* list_type() const { return table->parameters[table->first_list_column].type; }
};

struct variable_info
{
    StringView name;
    text_position position;
    const scalar_type* type = nullptr;
    table_row row{}; // no table when the value comes from (in …)
    u32 first_column = 0, num_columns = 1, num_uses = 0;
    bool is_list = false;

    constexpr node node_of(u32 i) const
    {
        if (i >= num_columns)
            return {.kind = op::literal};
        else if (row.table)
            return row.column(first_column + i);
        else
            return {.kind = op::value, .slot = row.slot};
    }
    constexpr bool is_from(const table_row& other_row, u32 column) const
    {
        return row.table && row.slot == other_row.slot && first_column == column;
    }
};

using condition_list = growable_array<int>;
// One side of (unify …), which is a value or a list with a node for each column.
struct unification_operand
{
    growable_array<int> nodes{};
    bool is_list = false;
};
// For each of a table's arguments, the index of its value among the items that the row was written with, or -1.
using argument_indices = growable_array<int>;

constexpr const named_item* find_item(ArrayView<const named_item> names, StringView name)
{
    for (const auto& x : names)
        if (is_same_text(x.name, name))
            return &x;
    return nullptr;
}

// The part of the conversion that looks into no list. rule_matcher derives from it, and so does rule_converter,
// which converts the rules read at run time.
struct rule_builder
{
    ArrayView<const named_item> names;
    StringView file_name;
    error_message error{};
    heap_rule r{};
    condition_list conditions{};
    growable_array<variable_info> variables{};
    u32 num_open_calls = 0, num_sources_used = 0;
    // Each pair of values in (unify …) depends on the ones before it, in the other (unify …) conditions too.
    int last_unified_pair = -1;
    const scalar_type* unknown_type = nullptr;

    constexpr bool has_error() const { return error.size(); }
    constexpr void add_message(message_writer& writer, text_position at, std::initializer_list<message_part> parts,
                               const named_item* table) const
    {
        writer.add_location(file_name, at);
        for (const auto& part : parts)
            if (part.is_number)
                writer.add(part.number);
            else
                writer.add(part.text);
        if (table)
        {
            writer.add("; "_s);
            writer.add(table->name);
            writer.add(" has"_s);
            for (u32 i = 0; i < table->num_arguments(); i++)
            {
                writer.add(i ? " "_s : " ("_s);
                writer.add(table->argument_name(i));
            }
            writer.add(')');
        }
    }
    // Keeps the first error. The message ends with the columns of table, if there is one.
    constexpr failure fail(text_position at, std::initializer_list<message_part> parts, const named_item* table = nullptr)
    {
        if (!has_error())
            error = make_message([&](message_writer& writer) { add_message(writer, at, parts, table); });
        return {};
    }
    constexpr failure fail_unbound(const atom& x, text_position at)
    {
        if (is_any_value(x))
            return fail(at, {"$_ stands for any value, so it can't be used here"_s});
        else
            return fail(at, {"$"_s, x.text, " has no value, because no table outside (not …) names it and no (in …) lists it"_s});
    }
    constexpr failure fail_no_call(text_position at)
    {
        return fail(at, {"expected a value, or a call of a C++ function that returns one"_s});
    }
    constexpr failure fail_no_list(text_position at)
    {
        return fail(at, {"expected a [list] or a variable that stands for one"_s});
    }
    constexpr failure fail_no_rule(text_position at) { return fail(at, {"expected (<- new-row condition …)"_s}); }
    constexpr failure fail_no_new_row(text_position at) { return fail(at, {"expected the new row, (table …)"_s}); }
    constexpr failure fail_no_listed_value(text_position at)
    {
        return fail(at, {"expected (in $variable (function …)) with a C++ function that returns a list"_s});
    }
    // For a condition that starts with name, or with no name, and has none of the known forms.
    constexpr failure fail_condition(StringView name, text_position at)
    {
        if (name.isEmpty())
            return fail(at, {"expected a condition, (name …)"_s});
        else if (is_same_text(name, "not"_s))
            return fail(at, {"(not …) takes one condition, which can't be another (not …)"_s});
        else if (is_same_text(name, "="_s) || is_same_text(name, "!="_s))
            return fail(at, {"a comparison takes two values"_s});
        else if (is_same_text(name, "member"_s))
            return fail(at, {"expected (member value $list)"_s});
        else if (is_same_text(name, "in"_s))
            return fail(at, {"(in …) can't be negated"_s});
        else if (is_same_text(name, "unify"_s))
            return fail(at, {"(unify …) takes two values or two lists"_s});
        else
            return fail(at, {"there is no table or condition "_s, name});
    }

    static constexpr bool is_any_value(const atom& x) { return x.kind == item_kind::variable && is_same_text(x.text, "_"_s); }
    constexpr const named_item* find_constant(const atom& x) const
    {
        const auto* named = x.kind == item_kind::symbol ? find_item(names, x.text) : nullptr;
        return named && named->kind == named_item_kind::constant ? named : nullptr;
    }
    constexpr variable_info* find_variable(const atom& x)
    {
        for (auto& v : variables)
            if (x.kind == item_kind::variable && is_same_text(v.name, x.text))
                return &v;
        return nullptr;
    }

    constexpr int add_operator(op kind, int a, int b)
    {
        if (a < 0 || b < 0)
            return -1;
        else
            return r.t.add({.kind = kind, .arg = {a, b, -1}});
    }
    constexpr int add_negation(int a)
    {
        if (a < 0)
            return -1;
        else
            return r.t.add({.kind = op::negate, .arg = {a, -1, -1}});
    }
    constexpr void add_condition(condition_list& list, int i)
    {
        if (i >= 0)
            list.add(i);
    }
    constexpr void add_comparison(condition_list& list, op kind, const node& a, int b)
    {
        if (b >= 0)
            add_condition(list, add_operator(kind, r.t.add(a), b));
    }
    constexpr int join_conditions(const condition_list& list)
    {
        int all = list.size() ? list[0] : -1;
        for (u32 i = 1; i < list.size(); i++)
            all = add_operator(op::both, all, list[i]);
        return all;
    }

    // Finds the arguments of (table argument …), whose first item is the table's name.
    constexpr bool find_arguments(const named_item& table, u32 num_given, text_position at, argument_indices& indices)
    {
        if (num_given != table.num_arguments())
            return fail(at, {num_given, " columns given"_s}, &table);
        for (u32 i = 1; i <= num_given; i++)
            indices.add(int(i));
        return true;
    }
    // Finds the arguments of (table {column argument …}).
    constexpr bool find_named_arguments(const named_item& table, const atom* items, const text_position* positions, u32 num_items,
                                        bool is_dotted, text_position at, argument_indices& indices)
    {
        indices.resize(table.num_arguments(), -1);
        u32 num_paired_items = num_items - is_dotted;
        for (u32 i = 0; i < num_paired_items; i += 2)
        {
            const auto& key = items[i];
            u32 column = 0;
            while (column < table.num_arguments() && !is_same_text(key.text, table.argument_name(column)))
                column++;
            if (key.kind != item_kind::symbol)
                return fail(positions[i], {"expected the name of a column"_s}, &table);
            else if (column == table.num_arguments())
                return fail(positions[i], {"there is no column "_s, key.text}, &table);
            else if (indices[column] >= 0)
                return fail(positions[i], {"the column "_s, key.text, " is given twice"_s});
            else if (i + 1 == num_paired_items)
                return fail(positions[i], {"the column "_s, key.text, " has no value"_s});
            indices[column] = int(i) + 1;
        }
        if (is_dotted)
            return is_any_value(items[num_paired_items]) || fail(positions[num_paired_items], {"only $_ can follow the '.' here"_s});
        for (u32 i = 0; i < table.num_arguments(); i++)
            if (indices[i] < 0)
                return fail(at, {"the column "_s, table.argument_name(i), " is left out; end with . $_ if it can hold any value"_s});
        return true;
    }

    // Returns the slot of the rows of table, or of the values of (in …) when there is no table.
    constexpr int add_source(const named_item* table)
    {
        r.from.add({.fn = table ? table->fn : nullptr});
        return int(r.from.size()) - 1;
    }
    constexpr void bind_variable(const atom& x, text_position at, const variable_info& value)
    {
        if (x.kind != item_kind::variable || is_any_value(x) || find_variable(x))
            return;
        auto& v = variables.add(value);
        v.name = x.text;
        v.position = at;
    }
    constexpr void bind_column(const table_row& row, u32 column, const atom& x, text_position at)
    {
        if (column < row.table->parameters.size())
            bind_variable(x, at, {.type = row.table->parameters[column].type, .row = row, .first_column = column});
    }
    constexpr void bind_rest(const table_row& row, u32 column, const atom& x, text_position at)
    {
        u32 num_parameters = u32(row.table->parameters.size());
        if (column <= num_parameters)
            bind_variable(x, at, {.type = row.list_type(), .row = row, .first_column = column, .num_columns = num_parameters - column,
                                  .is_list = true});
    }
    constexpr void bind_argument(const table_row& row, u32 column, const atom& x, text_position at)
    {
        if (column == row.table->first_list_column)
            bind_rest(row, column, x, at);
        else
            bind_column(row, column, x, at);
    }

    // Returns null for a number, which can have several types, and for anything that is no value.
    constexpr const scalar_type* find_type(const atom& x)
    {
        if (const auto* v = find_variable(x))
            return v->is_list ? nullptr : v->type;
        else if (x.kind == item_kind::boolean)
            return &scalar_type_of<bool>;
        else if (x.kind == item_kind::character)
            return &scalar_type_of<char32_t>;
        else
        {
            const auto* named = x.kind == item_kind::symbol ? find_item(names, x.text) : nullptr;
            return named ? named->type : nullptr;
        }
    }
    constexpr bool has_type(text_position at, const scalar_type* type, const parameter& expected)
    {
        if (type == expected.type)
            return true;
        else if (expected.name.isEmpty())
            return fail(at, {"expected "_s, expected.type->name, ", found "_s, type->name});
        else
            return fail(at, {"expected "_s, expected.type->name, " for "_s, expected.name, ", found "_s, type->name});
    }
    constexpr int add_literal(u64 value, const scalar_type* type, text_position at, const parameter& expected)
    {
        if (has_type(at, type, expected))
            return r.t.add({.kind = op::literal, .literal = value});
        else
            return -1;
    }
    constexpr int add_number(fixed_point number, text_position at, const parameter& expected)
    {
        const auto& type = *expected.type;
        i64 value = number.whole;
        if (type.kind != scalar_kind::number)
            return fail(at, {"expected "_s, type.name, ", found a number"_s});
        else if (number.fraction || value < type.min_value || value > 0 && u64(value) > type.max_value)
            return fail(at, {"this number doesn't fit "_s, type.name});
        else
            return r.t.add({.kind = op::literal, .literal = u64(value)});
    }
    constexpr int add_variable(const atom& x, text_position at, const parameter& expected)
    {
        auto* v = find_variable(x);
        if (!v)
            return fail_unbound(x, at);
        else if (v->is_list)
            return fail(at, {"$"_s, x.text, " is a list, expected one value"_s});
        else if (!has_type(at, v->type, expected))
            return -1;
        else
        {
            v->num_uses++;
            return r.t.add(v->node_of(0));
        }
    }
    // Returns the node of a value in the new row, where what (unify …) found replaces the unknowns.
    constexpr int add_substitution(int value, const scalar_type* type)
    {
        bool is_new_value = r.target && value >= 0;
        if (is_new_value && type == unknown_type && (r.t[value].kind != op::literal || r.t[value].literal))
            return add_operator(op::apply_substitution, value, last_unified_pair);
        else
            return value;
    }
    constexpr int add_value(const atom& x, text_position at, const parameter& expected)
    {
        return add_substitution(add_stored_value(x, at, expected), expected.type);
    }
    constexpr int add_stored_value(const atom& x, text_position at, const parameter& expected)
    {
        switch (x.kind)
        {
        case item_kind::number:
            return add_number(x.number, at, expected);
        case item_kind::variable:
            return add_variable(x, at, expected);
        case item_kind::boolean:
            return add_literal(x.is_true, &scalar_type_of<bool>, at, expected);
        case item_kind::character:
            return add_literal(x.character, &scalar_type_of<char32_t>, at, expected);
        case item_kind::string:
            return fail(at, {"a rule can't hold a string"_s});
        case item_kind::symbol:
            if (const auto* constant = find_constant(x))
                return add_literal(constant->value, constant->type, at, expected);
            else
                return fail(at, {"there is no constant "_s, x.text});
        case item_kind::list:
            return fail_no_call(at);
        }
        std::unreachable();
    }
    // Each level takes stack space here, in the termination check and in the interpreter.
    static constexpr u32 max_nested_calls = 256;
    // Checks a call before its arguments are added. finish_call() has to follow when it returns true.
    constexpr bool start_call(const named_item& function, u32 num_given, text_position at)
    {
        u32 num_parameters = u32(function.parameters.size());
        if (num_given != num_parameters)
            return fail(at, {function.name, " takes "_s, num_parameters, " arguments, "_s, num_given, " given"_s});
        else if (num_open_calls == max_nested_calls)
            return fail(at, {"calls can be nested "_s, max_nested_calls, " deep at most"_s});
        num_open_calls++;
        return true;
    }
    constexpr int finish_call(ArrayView<const int> arguments, const named_item& function)
    {
        num_open_calls--;
        return has_error() ? -1 : add_substitution(append_call(r.t, function.fn, arguments), function.type);
    }

    constexpr const variable_info* find_list(const atom& x, text_position at)
    {
        auto* v = find_variable(x);
        if (x.kind != item_kind::variable)
            return fail(at, {"expected a variable that stands for a list"_s});
        else if (!v)
            return fail_unbound(x, at);
        else if (!v->is_list)
            return fail(at, {"$"_s, x.text, " is one value, expected a list"_s});
        v->num_uses++;
        return v;
    }
    constexpr bool can_be_in_list(const atom& x, text_position at)
    {
        const auto* constant = find_constant(x);
        if (x.kind == item_kind::number && x.number == fixed_point{} || constant && !constant->value)
            return fail(at, {"a list can't hold 0, because 0 marks its end"_s});
        else
            return true;
    }
    constexpr bool has_room_for(u32 num_values, const named_item& table, text_position at)
    {
        u32 max_values = u32(table.parameters.size()) - table.first_list_column;
        return num_values <= max_values || fail(at, {table.list_name, " holds at most "_s, max_values, " values"_s});
    }

    // Requires the column to hold the value at node value, unless adding that node failed.
    constexpr void match_node(condition_list& list, const table_row& row, u32 column, int value)
    {
        add_comparison(list, op::equal, row.column(column), value);
    }
    constexpr void match_value(condition_list& list, const table_row& row, u32 column, const atom& x, text_position at)
    {
        auto* v = find_variable(x);
        if (v && !v->is_list && v->is_from(row, column))
            v->num_uses++;
        else if (!is_any_value(x))
            match_node(list, row, column, add_value(x, at, row.table->parameters[column]));
    }
    constexpr void match_rest(condition_list& list, const table_row& row, u32 column, const atom& x, text_position at)
    {
        const auto* v = is_any_value(x) ? nullptr : find_list(x, at);
        if (!v || v->is_from(row, column) || !has_type(at, v->type, row.table->parameters[row.table->first_list_column]))
            return;
        for (u32 i = 0; i < std::max(v->num_columns, u32(row.table->parameters.size()) - column); i++)
            add_comparison(list, op::equal, row.column(column + i), r.t.add(v->node_of(i)));
    }
    // Checking the last value is enough, because the columns after a 0 are 0 too.
    constexpr void match_last_value(condition_list& list, const table_row& row, u32 column, const atom& x)
    {
        if (x.kind == item_kind::variable)
            add_comparison(list, op::not_equal, row.column(column), r.t.add({.kind = op::literal}));
    }
    constexpr void match_end(condition_list& list, const table_row& row, u32 column)
    {
        if (column < row.table->parameters.size())
            add_comparison(list, op::equal, row.column(column), r.t.add({.kind = op::literal}));
    }
    constexpr void match_argument(condition_list& list, const table_row& row, u32 column, const atom& x, text_position at)
    {
        if (column != row.table->first_list_column)
            match_value(list, row, column, x, at);
        else if (x.kind == item_kind::variable)
            match_rest(list, row, column, x, at);
        else
            fail_no_list(at);
    }

    // Every source has to be added first.
    constexpr table_row absent_row_of(const named_item& table) const { return {&table, int(r.from.size())}; }
    // The engine finds rows by their first column with a binary search, so its value goes into key.
    static constexpr bool has_key(const named_item& table, const atom& first_argument)
    {
        return table.first_list_column && !is_any_value(first_argument);
    }
    constexpr void add_absence(const table_row& row, int key, const condition_list& matches)
    {
        int all = join_conditions(matches);
        if (has_error())
            return;
        int any = r.t.add({.kind = op::any, .slot = row.slot, .arg = {all, key, -1}, .fn = row.table->fn});
        add_condition(conditions, add_negation(any));
    }
    // Returns the type of both sides of a comparison, given each side's own type.
    constexpr const scalar_type* find_common_type(const scalar_type* type_a, const atom& a, text_position a_at,
                                                  const scalar_type* type_b, const atom& b, text_position b_at, text_position at)
    {
        if (type_a || type_b)
            return type_a ? type_a : type_b;
        else if (a.kind == item_kind::variable)
            add_variable(a, a_at, {});
        else if (b.kind == item_kind::variable)
            add_variable(b, b_at, {});
        return fail(at, {"one of the values has to be a variable, a constant's name or a call"_s});
    }
    // The value at node value differs from every column of the list when all of differences are true.
    // Unused columns are 0, so a value that is 0 has to be left out separately.
    constexpr void add_membership(const condition_list& differences, int value, bool is_member)
    {
        int is_absent = differences.size() ? join_conditions(differences) : r.t.add({.kind = op::literal, .literal = 1});
        if (has_error())
            return;
        else if (r.t[value].kind == op::literal && r.t[value].literal)
            add_condition(conditions, is_member ? add_negation(is_absent) : is_absent);
        else
        {
            int is_nonzero = add_operator(op::not_equal, value, r.t.add({.kind = op::literal}));
            int is_present = add_negation(is_absent);
            if (is_member)
            {
                add_condition(conditions, is_nonzero);
                add_condition(conditions, is_present);
            }
            else
                add_condition(conditions, add_negation(add_operator(op::both, is_nonzero, is_present)));
        }
    }

    constexpr const named_item* find_is_unknown_function(text_position at)
    {
        const auto* x = find_item(names, "is_unknown"_s);
        if (x && x->kind == named_item_kind::function && x->type == &scalar_type_of<bool> && x->parameters.size() == 1)
            return x;
        else
            return fail(at, {"(unify …) needs a C++ function is_unknown that takes one value and returns a bool"_s});
    }
    constexpr void add_operand_rest(unification_operand& operand, const atom& x, text_position at, const parameter& expected)
    {
        if (const auto* v = find_list(x, at); v && has_type(at, v->type, expected))
            for (u32 i = 0; i < v->num_columns; i++)
                operand.nodes.add(r.t.add(v->node_of(i)));
    }
    constexpr unification_operand add_operand(const atom& x, text_position at, const parameter& expected)
    {
        const auto* v = find_variable(x);
        unification_operand operand{.is_list = v && v->is_list};
        if (operand.is_list)
            add_operand_rest(operand, x, at, expected);
        else
            operand.nodes.add(add_value(x, at, expected));
        return operand;
    }
    constexpr void add_unification(const unification_operand& a, const unification_operand& b, const named_item& is_unknown,
                                   bool is_negated, text_position at)
    {
        if (a.is_list != b.is_list)
            fail_condition("unify"_s, at);
        int last_pair = is_negated ? -1 : last_unified_pair, is_unified = -1;
        for (u32 i = 0; i < std::max(a.nodes.size(), b.nodes.size()) && !has_error(); i++)
        {
            int a_node = i < a.nodes.size() ? a.nodes[i] : r.t.add({.kind = op::literal});
            int b_node = i < b.nodes.size() ? b.nodes[i] : r.t.add({.kind = op::literal});
            last_pair = r.t.add({.kind = op::unify, .slot = r.num_unified_pairs++, .arg = {a_node, b_node, last_pair}, .fn = is_unknown.fn});
            if (!is_negated)
                add_condition(conditions, last_pair);
            else
                is_unified = is_unified < 0 ? last_pair : add_operator(op::both, is_unified, last_pair);
        }
        if (has_error())
            return;
        else if (is_negated)
        {
            if (is_unified < 0)
                is_unified = r.t.add({.kind = op::literal, .literal = 1});
            add_condition(conditions, add_negation(is_unified));
        }
        else if (last_pair >= 0)
        {
            last_unified_pair = last_pair;
            unknown_type = is_unknown.parameters[0].type;
        }
    }

    constexpr void set_column(u32 column, int value) { r.set[column] = value; }
    // Writes a variable's list into the columns from this one on, or an empty list when there is no variable.
    constexpr void set_rest(const named_item& table, u32 column, const atom* x, text_position at)
    {
        const auto* v = x ? find_list(*x, at) : nullptr;
        u32 num_columns = v ? v->num_columns : 0, num_columns_left = u32(table.parameters.size()) - column;
        // The rule adds no row when the list is longer than the columns that are left for it.
        if (v && has_type(at, v->type, table.parameters[table.first_list_column]) && num_columns > num_columns_left)
            add_comparison(conditions, op::equal, v->node_of(num_columns_left), r.t.add({.kind = op::literal}));
        for (u32 i = 0; i < num_columns_left; i++)
        {
            int value = r.t.add(v ? v->node_of(i) : node{.kind = op::literal});
            set_column(column + i, add_substitution(value, table.parameters[column + i].type));
        }
    }
    constexpr void set_argument(const named_item& table, u32 column, const atom& x, text_position at)
    {
        if (column != table.first_list_column)
            set_column(column, add_value(x, at, table.parameters[column]));
        else if (x.kind == item_kind::variable)
            set_rest(table, column, &x, at);
        else
            fail_no_list(at);
    }
    constexpr void set_new_id(const named_item& table, u32 column, text_position at)
    {
        if (column == table.first_list_column)
            fail_no_list(at);
        else if (const auto* type = table.parameters[column].type; type->kind != scalar_kind::number)
            fail(at, {"expected "_s, type->name, ", found a new id"_s});
        else
            set_column(column, r.t.add(new_id<u64>()[0]));
    }
    constexpr void start_new_row(const named_item& table, const argument_indices& indices, text_position at)
    {
        r.target = table.fn;
        r.set.resize(table.parameters.size(), -1);
        for (u32 i = 0; i < table.num_arguments(); i++)
            if (indices[i] < 0)
                fail(at, {"the new row needs a value for the column "_s, table.argument_name(i)});
    }

    // An (in …) list can be computed once every row and listed value that its arguments use is known.
    constexpr bool can_order_lists() const
    {
        auto known = r.make_known_levels();
        usize num_known = 0;
        for (bool has_added = true; has_added; known.update_nodes(r.t))
        {
            has_added = false;
            for (usize i = 0; i < r.from.size(); i++)
                if (known.sources[i] == known.unknown && (r.from[i].fn || known.is_node_known(r.from[i].range)))
                {
                    known.sources[i] = 1;
                    num_known++;
                    has_added = true;
                }
        }
        return num_known == r.from.size();
    }
    constexpr void check_variable_uses()
    {
        for (const auto& v : variables)
            if (v.num_uses == 1 && v.name[0] != '_')
                fail(v.position, {"$"_s, v.name, " is used only once; call it $_"_s, v.name, " if that is intended"_s});
    }
    constexpr void check_has_table(text_position at)
    {
        if (std::none_of(r.from.begin(), r.from.end(), [](const row_source& source) { return source.fn; }))
            fail(at, {"a rule needs a table among its conditions, because a new row there makes it run"_s});
    }
    constexpr void finish_rule(text_position at)
    {
        if (!has_error())
            check_variable_uses();
        if (has_error())
            return;
        r.location = {file_name, at.line, at.column};
        r.conj = std::move(conditions);
        if (!can_order_lists())
            fail(at, {"the arguments of an (in …) condition need a value that it lists itself"_s});
        else
            r.finish();
    }
};

// Returns an empty message when the rules are proven to stop.
constexpr error_message message_of(termination_result result, ArrayView<const rule> rules, ArrayView<const named_item> names)
{
    if (result.is_proven())
        return {};
    const rule& r = rules[usize(result.rule_index)];
    return make_message([&](message_writer& writer) {
        writer.add_location(r.location.file_name, {r.location.line, r.location.column});
        writer.add("this rule may never stop, because a row it adds can lead to another one with a new value for "_s);
        const named_item* target = nullptr;
        for (const auto& x : names)
            if (x.fn == r.target)
                target = &x;
        if (target)
            writer.add(target->parameters[u32(result.column)].name);
        else
        {
            writer.add("column "_s);
            writer.add(u32(result.column));
        }
        writer.add("; check for a row with the same other columns in (not …), or put the rule in (assume-termination …)"_s);
    });
}

} // namespace floormat::lisp
