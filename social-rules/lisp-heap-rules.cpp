#include "lisp-heap-rules.hpp"
#include "../lisp/heap-tree.hpp"

namespace floormat::lisp {

namespace {

// Converts the rules that rule_matcher would, but loops over the items of the parsed text, because a text read at
// run time has no type.
struct rule_converter : rule_builder
{
    ArrayView<const item> items;
    symbol_names symbols;

    ArrayView<const item> items_of(const item& x) const { return lisp::items_of(x, items); }
    atom atom_of(const item& x) const
    {
        switch (x.kind)
        {
        case item_kind::symbol:
        case item_kind::variable:
        case item_kind::string:
            return {.kind = x.kind, .text = text_of(x, symbols)};
        case item_kind::number:
            return {.kind = x.kind, .number = x.number};
        case item_kind::boolean:
            return {.kind = x.kind, .is_true = x.is_true};
        case item_kind::character:
            return {.kind = x.kind, .character = x.character};
        case item_kind::list:
            return {};
        }
        std::unreachable();
    }
    static bool is_list(const item& x, char opener) { return x.kind == item_kind::list && x.list.opener == opener; }
    // Returns the name that a list in () starts with, and an empty text for anything else.
    StringView first_name_of(const item& x) const
    {
        auto list = items_of(x);
        bool has_name = is_list(x, '(') && !x.list.is_dotted && !list.isEmpty() && list[0].kind == item_kind::symbol;
        return has_name ? text_of(list[0], symbols) : ""_s;
    }
    const named_item* find_named(const item& x, named_item_kind kind) const
    {
        const auto* named = find_item(names, first_name_of(x));
        return named && named->kind == kind ? named : nullptr;
    }

    const scalar_type* find_item_type(const item& x)
    {
        if (x.kind != item_kind::list)
            return find_type(atom_of(x));
        const auto* named = find_item(names, first_name_of(x));
        return named ? named->type : nullptr;
    }
    i8 add_call(const item& x, const named_item& function)
    {
        auto given = items_of(x).exceptPrefix(1);
        if (!start_call(function, u32(given.size()), x.position))
            return -1;
        node call{.kind = op::call, .fn = function.fn};
        for (u32 i = 0; i < given.size() && !has_error(); i++)
            call.arg[i] = add_item(given[i], function.parameters[i]);
        return finish_call(call, function, x.position);
    }
    i8 add_item(const item& x, const parameter& expected)
    {
        const auto* function = find_named(x, named_item_kind::function);
        if (!function)
            return add_value(atom_of(x), x.position, expected);
        else if (!has_type(x.position, function->type, expected))
            return -1;
        else
            return add_call(x, *function);
    }

    static bool has_named_arguments(const item& row, ArrayView<const item> row_items)
    {
        return !row.list.is_dotted && row_items.size() == 2 && is_list(row_items[1], '{');
    }
    bool find_row_arguments(const named_item& table, const item& row, argument_indices& indices)
    {
        auto row_items = items_of(row);
        if (!has_named_arguments(row, row_items))
            return find_arguments(table, u32(row_items.size()) - 1, row.position, indices);
        const auto& list = row_items[1];
        auto given = items_of(list);
        std::array<atom, max_named_items> atoms;
        std::array<text_position, max_named_items> positions;
        for (u32 i = 0; i < std::min(given.size(), atoms.size()); i++)
        {
            atoms[i] = atom_of(given[i]);
            positions[i] = given[i].position;
        }
        return find_named_arguments(table, atoms.data(), positions.data(), u32(given.size()), list.list.is_dotted, list.position,
                                    indices);
    }
    // Returns the items that find_row_arguments() gives indices into.
    ArrayView<const item> arguments_of(const item& row) const
    {
        auto row_items = items_of(row);
        return has_named_arguments(row, row_items) ? items_of(row_items[1]) : row_items;
    }

    void bind_item(const table_row& row, u32 column, const item& x)
    {
        if (!is_list(x, '[') || column != row.table->first_list_column)
            return bind_argument(row, column, atom_of(x), x.position);
        auto values = items_of(x);
        u32 num_values = x.num_items_before_dot();
        for (u32 i = 0; i < num_values; i++)
            bind_column(row, column + i, atom_of(values[i]), values[i].position);
        if (x.list.is_dotted)
            bind_rest(row, column + num_values, atom_of(values[num_values]), values[num_values].position);
    }
    bool can_be_list(const item& x, const named_item& table)
    {
        if (!has_room_for(x.num_items_before_dot(), table, x.position))
            return false;
        for (const auto& value : items_of(x))
            if (!can_be_in_list(atom_of(value), value.position))
                return false;
        return true;
    }
    void match_item(condition_list& list, const table_row& row, u32 column, const item& x)
    {
        if (x.kind == item_kind::list)
            match_node(list, row, column, add_item(x, row.table->parameters[column]), x.position);
        else
            match_value(list, row, column, atom_of(x), x.position);
    }
    void match_list(condition_list& list, const table_row& row, u32 column, const item& x)
    {
        if (!can_be_list(x, *row.table))
            return;
        auto values = items_of(x);
        u32 num_values = x.num_items_before_dot();
        for (u32 i = 0; i < num_values; i++)
            match_item(list, row, column + i, values[i]);
        if (num_values)
            match_last_value(list, row, column + num_values - 1, atom_of(values[num_values - 1]), x.position);
        if (x.list.is_dotted)
            match_rest(list, row, column + num_values, atom_of(values[num_values]), values[num_values].position);
        else
            match_end(list, row, column + num_values, x.position);
    }
    void match_row(condition_list& list, const table_row& row, const argument_indices& indices, ArrayView<const item> arguments)
    {
        for (u32 column = 0; column < row.table->num_arguments() && !has_error(); column++)
            if (indices[column] >= 0)
            {
                const auto& x = arguments[usize(indices[column])];
                if (column != row.table->first_list_column)
                    match_item(list, row, column, x);
                else if (is_list(x, '['))
                    match_list(list, row, column, x);
                else
                    match_argument(list, row, column, atom_of(x), x.position);
            }
    }

    void add_absent(const named_item& table, const item& x)
    {
        argument_indices indices;
        if (!find_row_arguments(table, x, indices) || !can_add_absence(x.position))
            return;
        auto row = add_absent_row(table);
        auto arguments = arguments_of(x);
        i8 key = -1;
        if (const item* first = indices[0] >= 0 ? &arguments[usize(indices[0])] : nullptr; first && has_key(table, atom_of(*first)))
        {
            key = add_item(*first, table.parameters[0]);
            indices[0] = -1;
        }
        condition_list matches;
        match_row(matches, row, indices, arguments);
        add_absence(row, key, matches, x.position);
    }
    void add_equality(const item& x, const item& a, const item& b, bool is_equal)
    {
        const auto* type = find_common_type(find_item_type(a), atom_of(a), a.position, find_item_type(b), atom_of(b), b.position,
                                            x.position);
        if (!type)
            return;
        i8 a_node = add_item(a, {.type = type}), b_node = add_item(b, {.type = type});
        add_condition(conditions, add_operator(is_equal ? op::equal : op::not_equal, a_node, b_node, x.position), x.position);
    }
    void add_member(const item& x, const item& value, const item& list_item, bool is_member)
    {
        const auto* list = find_list(atom_of(list_item), list_item.position);
        if (!list || !can_be_in_list(atom_of(value), value.position))
            return;
        condition_list differences;
        for (u32 i = 0; i < list->num_columns && !has_error(); i++)
            add_comparison(differences, op::not_equal, list->node_of(i), add_item(value, {.type = list->type}), x.position);
        add_membership(differences, add_item(value, {.type = list->type}), is_member, x.position);
    }
    unification_operand add_item_operand(const item& x, const parameter& expected)
    {
        if (x.kind != item_kind::list)
            return add_operand(atom_of(x), x.position, expected);
        unification_operand operand{.is_list = is_list(x, '[')};
        if (!operand.is_list)
        {
            add_operand_value(operand, add_item(x, expected), x.position);
            return operand;
        }
        auto values = items_of(x);
        u32 num_values = x.num_items_before_dot();
        for (u32 i = 0; i < num_values && !has_error(); i++)
            if (can_be_in_list(atom_of(values[i]), values[i].position))
                add_operand_value(operand, add_item(values[i], expected), values[i].position);
        if (x.list.is_dotted)
            add_operand_rest(operand, atom_of(values[num_values]), values[num_values].position, expected);
        return operand;
    }
    void add_unify(const item& x, const item& a, const item& b, bool is_negated)
    {
        if (const auto* is_unknown = find_is_unknown_function(x.position))
        {
            auto operand_a = add_item_operand(a, is_unknown->parameters[0]);
            auto operand_b = add_item_operand(b, is_unknown->parameters[0]);
            add_unification(operand_a, operand_b, *is_unknown, is_negated, x.position);
        }
    }

    void bind_condition(const item& x)
    {
        auto name = first_name_of(x);
        auto parts = items_of(x);
        const auto* table = find_named(x, named_item_kind::table);
        auto* source = table || is_same_text(name, "in"_s) ? add_source(x.position) : nullptr;
        if (!source)
            return;
        else if (argument_indices indices; table)
        {
            source->fn = table->fn;
            if (find_row_arguments(*table, x, indices))
                for (u32 column = 0; column < table->num_arguments(); column++)
                    if (indices[column] >= 0)
                        bind_item({table, source->id}, column, arguments_of(x)[usize(indices[column])]);
        }
        else if (const auto* function = parts.size() == 3 ? find_named(parts[2], named_item_kind::list_function) : nullptr)
            bind_variable(atom_of(parts[1]), parts[1].position, {.type = function->type, .row = {nullptr, source->id}});
        else
            fail_no_listed_value(x.position);
    }
    void add_listed_value(const item& x)
    {
        const auto& value = items_of(x)[1];
        const auto& call = items_of(x)[2];
        const auto& function = *find_named(call, named_item_kind::list_function);
        auto& source = r.from[num_sources_used++];
        source.range = add_call(call, function);
        if (auto* v = find_variable(atom_of(value)); v && v->row.id == source.id)
            v->num_uses++;
        else if (!is_any_value(atom_of(value)))
            add_comparison(conditions, op::equal, {.kind = op::value, .id = source.id}, add_item(value, {.type = function.type}),
                           x.position);
    }
    void convert_condition(const item& x, bool is_negated)
    {
        auto name = first_name_of(x);
        auto parts = items_of(x);
        const auto* named = find_item(names, name);
        if (is_same_text(name, "not"_s) && parts.size() == 2 && !is_negated)
            convert_condition(parts[1], true);
        else if ((is_same_text(name, "="_s) || is_same_text(name, "!="_s)) && parts.size() == 3)
            add_equality(x, parts[1], parts[2], is_same_text(name, "="_s) != is_negated);
        else if (is_same_text(name, "member"_s) && parts.size() == 3)
            add_member(x, parts[1], parts[2], !is_negated);
        else if (is_same_text(name, "unify"_s) && parts.size() == 3)
            add_unify(x, parts[1], parts[2], is_negated);
        else if (is_same_text(name, "in"_s) && !is_negated)
            add_listed_value(x);
        else if (named && named->kind == named_item_kind::table)
        {
            if (is_negated)
                add_absent(*named, x);
            else if (argument_indices indices; find_row_arguments(*named, x, indices))
                match_row(conditions, {named, r.from[num_sources_used++].id}, indices, arguments_of(x));
        }
        else if (named && named->kind == named_item_kind::function && named->type == &scalar_type_of<bool>)
        {
            i8 call = add_call(x, *named);
            add_condition(conditions, is_negated ? add_negation(call, x.position) : call, x.position);
        }
        else
            fail_condition(name, x.position);
    }

    void set_list(const named_item& table, u32 column, const item& x)
    {
        if (!can_be_list(x, table))
            return;
        auto values = items_of(x);
        u32 num_values = x.num_items_before_dot();
        for (u32 i = 0; i < num_values; i++)
            set_column(column + i, add_item(values[i], table.parameters[column + i]));
        const item* rest = x.list.is_dotted ? &values[num_values] : nullptr;
        const atom rest_atom = rest ? atom_of(*rest) : atom{};
        set_rest(table, column + num_values, rest ? &rest_atom : nullptr, rest ? rest->position : x.position, x.position);
    }
    void set_item(const named_item& table, u32 column, const item& x)
    {
        if (is_same_text(first_name_of(x), "new-id"_s) && items_of(x).size() == 1)
            set_new_id(table, column, x.position);
        else if (column != table.first_list_column)
            set_column(column, add_item(x, table.parameters[column]));
        else if (is_list(x, '['))
            set_list(table, column, x);
        else
            set_argument(table, column, atom_of(x), x.position);
    }
    void set_new_row(const item& x)
    {
        const auto* table = find_named(x, named_item_kind::table);
        argument_indices indices;
        if (!table)
            return void(fail_no_new_row(x.position));
        else if (!find_row_arguments(*table, x, indices))
            return;
        start_new_row(*table, indices, x.position);
        for (u32 column = 0; column < table->num_arguments() && !has_error(); column++)
            set_item(*table, column, arguments_of(x)[usize(indices[column])]);
    }
    void convert_rule(const item& x)
    {
        auto parts = items_of(x);
        if (!is_same_text(first_name_of(x), "<-"_s) || parts.size() < 3)
            return void(fail_no_rule(x.position));
        for (const auto& condition : parts.exceptPrefix(2))
            bind_condition(condition);
        for (const auto& condition : parts.exceptPrefix(2))
            if (!has_error())
                convert_condition(condition, false);
        check_has_table(x.position);
        if (!has_error())
            set_new_row(parts[1]);
        finish_rule(x.position);
    }
    void convert(const item& x)
    {
        bool is_assumed = is_same_text(first_name_of(x), "assume-termination"_s) && items_of(x).size() == 2;
        convert_rule(is_assumed ? items_of(x)[1] : x);
        r.is_termination_assumed = is_assumed;
    }
};

error_message find_endless_rule(ArrayView<const rule> rules, ArrayView<const named_item> names)
{
    termination_check check{rules.data(), rules.size()};
    check.find_finite_columns();
    return message_of(check.find_unproven_column(), rules, names);
}

} // namespace

bool heap_rules::has_error() const { return error.size(); }

heap_rules read_rules(StringView text, StringView file_name, ArrayView<const named_item> names, ArrayView<const rule> other_rules)
{
    heap_rules ret;
    auto tree = read_text(text, file_name);
    if (tree.has_error())
    {
        ret.error.chars = std::move(tree.message_chars);
        return ret;
    }

    auto new_rules = tree.items_of(tree.top);
    HeapArray<rule[]> all_rules{ValueInit, new_rules.size() + other_rules.size()};
    for (usize i = 0; i < new_rules.size(); i++)
    {
        rule_converter converter{{.names = names, .file_name = file_name}, tree.items, tree.symbols()};
        converter.convert(new_rules[i]);
        if (converter.has_error())
        {
            ret.error = std::move(converter.error);
            return ret;
        }
        all_rules[i] = converter.r;
    }
    std::copy(other_rules.begin(), other_rules.end(), all_rules.get() + new_rules.size());
    ret.error = find_endless_rule(all_rules, names);
    if (!ret.has_error())
    {
        ret.rules = HeapArray<rule[]>{DefaultInit, new_rules.size()};
        for (usize i = 0; i < new_rules.size(); i++)
        {
            ret.rules[i] = all_rules[i];
            ret.rules[i].location.file_name = {};
        }
    }
    return ret;
}

} // namespace floormat::lisp
