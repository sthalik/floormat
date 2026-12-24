#pragma once
#include "rule-builder.hpp"

namespace floormat::lisp {

// Converts a rule given its type. Overload resolution matches each item with the forms that a rule can hold there,
// and an item of any other form converts to an atom. P holds the positions of a list's items.
template<const auto& Names> struct rule_matcher : rule_builder
{
    template<fixed_string Name>
    static constexpr const named_item* item_named = find_item({Names.data(), Names.size()}, view_of<Name>);
    template<fixed_string Name, named_item_kind Kind>
    static constexpr bool has_kind = [] {
        const auto* x = item_named<Name>;
        return x && x->kind == Kind;
    }();

    using rule_builder::find_type;
    template<auto P, fixed_string Name, typename... Args>
    constexpr const scalar_type* find_type(list_type<'(', P, symbol_type<Name>, Args...>)
    {
        return item_named<Name> ? item_named<Name>->type : nullptr;
    }
    template<auto P, fixed_string Name, typename... Args>
    constexpr i8 add_call(list_type<'(', P, symbol_type<Name>, Args...>, text_position at)
    {
        constexpr const named_item& function = *item_named<Name>;
        if (!start_call(function, sizeof...(Args), at))
            return -1;
        node call{.kind = op::call, .fn = function.fn};
        u32 i = 0;
        ((i++, has_error() ? void() : void(call.arg[i - 1] = add_value(Args{}, P.of_item[i], function.parameters[i - 1]))), ...);
        return finish_call(call, function, at);
    }
    using rule_builder::add_value;
    template<auto P, fixed_string Name, typename... Args>
    constexpr i8 add_value(list_type<'(', P, symbol_type<Name>, Args...> call, text_position at, const parameter& expected)
    {
        if constexpr (!has_kind<Name, named_item_kind::function>)
            return fail_no_call(at);
        else if (!has_type(at, item_named<Name>->type, expected))
            return -1;
        else
            return add_call(call, at);
    }

    using rule_builder::find_arguments;
    template<auto P, typename... Items>
    constexpr bool find_arguments(const named_item& table, list_type<'(', P, Items...>, text_position at, argument_indices& indices)
    {
        return find_arguments(table, sizeof...(Items) - 1, at, indices);
    }
    template<auto P, typename Name, auto Q, typename... Items>
    constexpr bool find_arguments(const named_item& table, list_type<'(', P, Name, list_type<'{', Q, Items...>>, text_position,
                                  argument_indices& indices)
    {
        const atom items[]{Items{}..., {}};
        return find_named_arguments(table, items, Q.of_item, sizeof...(Items), false, P.of_item[1], indices);
    }
    template<auto P, typename Name, auto Q, typename Rest, typename... Items>
    constexpr bool find_arguments(const named_item& table, list_type<'(', P, Name, dotted_list_type<'{', Q, Rest, Items...>>,
                                  text_position, argument_indices& indices)
    {
        const atom items[]{Items{}..., Rest{}};
        return find_named_arguments(table, items, Q.of_item, sizeof...(Items) + 1, true, P.of_item[1], indices);
    }
    // Returns the list that find_arguments() gives indices into.
    template<auto P, typename... Items>
    static constexpr auto arguments_of(list_type<'(', P, Items...> row) { return row; }
    template<auto P, typename Name, auto Q, typename... Items>
    static constexpr auto arguments_of(list_type<'(', P, Name, list_type<'{', Q, Items...>>) { return list_type<'{', Q, Items...>{}; }
    template<auto P, typename Name, auto Q, typename Rest, typename... Items>
    static constexpr auto arguments_of(list_type<'(', P, Name, dotted_list_type<'{', Q, Rest, Items...>>)
    {
        return list_type<'{', Q, Items...>{};
    }

    using rule_builder::bind_argument;
    template<auto P, typename... Items>
    constexpr void bind_argument(const table_row& row, u32 column, list_type<'[', P, Items...>, text_position)
    {
        u32 i = 0;
        if (column == row.table->first_list_column)
            ((bind_column(row, column + i, Items{}, P.of_item[i]), i++), ...);
    }
    template<auto P, typename Rest, typename... Items>
    constexpr void bind_argument(const table_row& row, u32 column, dotted_list_type<'[', P, Rest, Items...>, text_position at)
    {
        bind_argument(row, column, list_type<'[', P, Items...>{}, at);
        if (column == row.table->first_list_column)
            bind_rest(row, column + sizeof...(Items), Rest{}, P.of_item[sizeof...(Items)]);
    }
    template<char Opener, auto P, typename... Items>
    constexpr void bind_row(const table_row& row, const argument_indices& indices, list_type<Opener, P, Items...>)
    {
        for (u32 column = 0; column < row.table->num_arguments(); column++)
        {
            int i = 0;
            ((i++ == indices[column] ? bind_argument(row, column, Items{}, P.of_item[i - 1]) : void()), ...);
        }
    }

    template<auto P, typename... Items>
    constexpr bool can_be_list(list_type<'[', P, Items...>, u32 num_values, const named_item& table, text_position at)
    {
        u32 i = 0;
        return has_room_for(num_values, table, at) && (can_be_in_list(Items{}, P.of_item[i++]) && ...);
    }
    using rule_builder::match_value;
    template<auto P, fixed_string Name, typename... Args>
    constexpr void match_value(condition_list& list, const table_row& row, u32 column,
                               list_type<'(', P, symbol_type<Name>, Args...> call, text_position at)
    {
        match_node(list, row, column, add_value(call, at, row.table->parameters[column]), at);
    }
    template<auto P, typename... Items>
    constexpr void match_values(condition_list& list, const table_row& row, u32 column, list_type<'[', P, Items...>, text_position at)
    {
        u32 i = 0;
        ((match_value(list, row, column + i, Items{}, P.of_item[i]), i++), ...);
        if constexpr (constexpr usize count = sizeof...(Items); count > 0)
            match_last_value(list, row, column + count - 1, Items...[count - 1]{}, at);
    }
    using rule_builder::match_argument;
    template<auto P, fixed_string Name, typename... Args>
    constexpr void match_argument(condition_list& list, const table_row& row, u32 column,
                                  list_type<'(', P, symbol_type<Name>, Args...> call, text_position at)
    {
        if (column == row.table->first_list_column)
            fail_no_list(at);
        else
            match_value(list, row, column, call, at);
    }
    template<auto P, typename... Items>
    constexpr void match_argument(condition_list& list, const table_row& row, u32 column, list_type<'[', P, Items...> values,
                                  text_position at)
    {
        if (column != row.table->first_list_column)
            fail_no_call(at);
        else if (can_be_list(values, sizeof...(Items), *row.table, at))
        {
            match_values(list, row, column, values, at);
            match_end(list, row, column + sizeof...(Items), at);
        }
    }
    template<auto P, typename Rest, typename... Items>
    constexpr void match_argument(condition_list& list, const table_row& row, u32 column,
                                  dotted_list_type<'[', P, Rest, Items...>, text_position at)
    {
        if (column != row.table->first_list_column)
            fail_no_call(at);
        else if (can_be_list(list_type<'[', P, Items..., Rest>{}, sizeof...(Items), *row.table, at))
        {
            match_values(list, row, column, list_type<'[', P, Items...>{}, at);
            match_rest(list, row, column + sizeof...(Items), Rest{}, P.of_item[sizeof...(Items)]);
        }
    }
    template<char Opener, auto P, typename... Items>
    constexpr void match_row(condition_list& list, const table_row& row, const argument_indices& indices,
                             list_type<Opener, P, Items...>)
    {
        for (u32 column = 0; column < row.table->num_arguments() && !has_error(); column++)
        {
            int i = 0;
            ((i++ == indices[column] ? match_argument(list, row, column, Items{}, P.of_item[i - 1]) : void()), ...);
        }
    }

    // Returns the node of the first column's value and takes it out of indices.
    template<char Opener, auto P, typename... Items>
    constexpr i8 add_key(const named_item& table, argument_indices& indices, list_type<Opener, P, Items...>)
    {
        int i = 0, first = indices[0];
        i8 key = -1;
        ((i++ == first && has_key(table, Items{})
              ? void((indices[0] = -1, key = add_value(Items{}, P.of_item[i - 1], table.parameters[0]))) : void()), ...);
        return key;
    }
    using rule_builder::add_absence;
    template<typename Row> constexpr void add_absence(const named_item& table, Row x, text_position at)
    {
        argument_indices indices;
        if (!find_arguments(table, x, at, indices) || !can_add_absence(at))
            return;
        auto row = add_absent_row(table);
        i8 key = add_key(table, indices, arguments_of(x));
        condition_list matches;
        match_row(matches, row, indices, arguments_of(x));
        add_absence(row, key, matches, at);
    }
    template<typename A, typename B>
    constexpr void add_equality(A a, text_position a_at, B b, text_position b_at, bool is_equal, text_position at)
    {
        const auto* type = find_common_type(find_type(a), a, a_at, find_type(b), b, b_at, at);
        if (!type)
            return;
        i8 a_node = add_value(a, a_at, {.type = type}), b_node = add_value(b, b_at, {.type = type});
        add_condition(conditions, add_operator(is_equal ? op::equal : op::not_equal, a_node, b_node, at), at);
    }

    using rule_builder::add_operand;
    template<auto P, fixed_string Name, typename... Args>
    constexpr unification_operand add_operand(list_type<'(', P, symbol_type<Name>, Args...> call, text_position at,
                                              const parameter& expected)
    {
        unification_operand operand;
        add_operand_value(operand, add_value(call, at, expected), at);
        return operand;
    }
    template<auto P, typename... Items>
    constexpr unification_operand add_operand(list_type<'[', P, Items...>, text_position, const parameter& expected)
    {
        unification_operand operand{.is_list = true};
        u32 i = 0;
        ((can_be_in_list(Items{}, P.of_item[i])
              ? add_operand_value(operand, add_value(Items{}, P.of_item[i], expected), P.of_item[i]) : void(), i++), ...);
        return operand;
    }
    template<auto P, typename Rest, typename... Items>
    constexpr unification_operand add_operand(dotted_list_type<'[', P, Rest, Items...>, text_position at, const parameter& expected)
    {
        auto operand = add_operand(list_type<'[', P, Items...>{}, at, expected);
        add_operand_rest(operand, Rest{}, P.of_item[sizeof...(Items)], expected);
        return operand;
    }

    constexpr void bind_condition(const atom&, text_position) {}
    template<auto P, typename Value, auto Q, fixed_string Name, typename... Args>
    constexpr void bind_condition(list_type<'(', P, symbol_type<"in">, Value, list_type<'(', Q, symbol_type<Name>, Args...>>,
                                  text_position at)
    {
        const auto* source = add_source(at);
        if constexpr (!has_kind<Name, named_item_kind::list_function>)
            fail_no_listed_value(at);
        else if (source)
            bind_variable(Value{}, P.of_item[1], {.type = item_named<Name>->type, .row = {nullptr, source->id}});
    }
    template<auto P, fixed_string Name, typename... Args>
    constexpr void bind_condition(list_type<'(', P, symbol_type<Name>, Args...> x, text_position at)
    {
        if constexpr (has_kind<Name, named_item_kind::table>)
        {
            constexpr const named_item& table = *item_named<Name>;
            auto* source = add_source(at);
            argument_indices indices;
            if (source && find_arguments(table, x, at, indices))
            {
                source->fn = table.fn;
                bind_row({&table, source->id}, indices, arguments_of(x));
            }
        }
        else if (is_same_text(view_of<Name>, "in"_s) && add_source(at))
            fail_no_listed_value(at);
    }

    template<bool IsNegated> constexpr void convert_condition(const atom&, text_position at) { fail_condition({}, at); }
    template<bool IsNegated, auto P, typename Condition>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"not">, Condition>, text_position at)
    {
        if constexpr (IsNegated)
            fail_condition("not"_s, at);
        else
            convert_condition<true>(Condition{}, P.of_item[1]);
    }
    template<bool IsNegated, auto P, typename A, typename B>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"=">, A, B>, text_position at)
    {
        add_equality(A{}, P.of_item[1], B{}, P.of_item[2], !IsNegated, at);
    }
    template<bool IsNegated, auto P, typename A, typename B>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"!=">, A, B>, text_position at)
    {
        add_equality(A{}, P.of_item[1], B{}, P.of_item[2], IsNegated, at);
    }
    template<bool IsNegated, auto P, typename Value, typename List>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"member">, Value, List>, text_position at)
    {
        const auto* list = find_list(List{}, P.of_item[2]);
        if (!list || !can_be_in_list(Value{}, P.of_item[1]))
            return;
        condition_list differences;
        for (u32 i = 0; i < list->num_columns && !has_error(); i++)
            add_comparison(differences, op::not_equal, list->node_of(i), add_value(Value{}, P.of_item[1], {.type = list->type}), at);
        add_membership(differences, add_value(Value{}, P.of_item[1], {.type = list->type}), !IsNegated, at);
    }
    template<bool IsNegated, auto P, typename A, typename B>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"unify">, A, B>, text_position at)
    {
        if (const auto* is_unknown = find_is_unknown_function(at))
        {
            auto a = add_operand(A{}, P.of_item[1], is_unknown->parameters[0]);
            auto b = add_operand(B{}, P.of_item[2], is_unknown->parameters[0]);
            add_unification(a, b, *is_unknown, IsNegated, at);
        }
    }
    template<bool IsNegated, auto P, typename Value, auto Q, fixed_string Name, typename... Args>
    constexpr void convert_condition(list_type<'(', P, symbol_type<"in">, Value, list_type<'(', Q, symbol_type<Name>, Args...>>,
                                     text_position at)
    {
        if constexpr (IsNegated || !has_kind<Name, named_item_kind::list_function>)
            fail_condition("in"_s, at);
        else
        {
            auto& source = r.from[num_sources_used++];
            source.range = add_call(list_type<'(', Q, symbol_type<Name>, Args...>{}, P.of_item[2]);
            if (auto* v = find_variable(Value{}); v && v->row.id == source.id)
                v->num_uses++;
            else if (!is_any_value(Value{}))
                add_comparison(conditions, op::equal, {.kind = op::value, .id = source.id},
                               add_value(Value{}, P.of_item[1], {.type = item_named<Name>->type}), at);
        }
    }
    template<bool IsNegated, auto P, fixed_string Name, typename... Args>
    constexpr void convert_condition(list_type<'(', P, symbol_type<Name>, Args...> x, text_position at)
    {
        constexpr const named_item* named = item_named<Name>;
        if constexpr (IsNegated && has_kind<Name, named_item_kind::table>)
            add_absence(*named, x, at);
        else if constexpr (has_kind<Name, named_item_kind::table>)
        {
            argument_indices indices;
            if (find_arguments(*named, x, at, indices))
                match_row(conditions, {named, r.from[num_sources_used++].id}, indices, arguments_of(x));
        }
        else if constexpr (has_kind<Name, named_item_kind::function>)
        {
            if (named->type != &scalar_type_of<bool>)
                return void(fail_condition(view_of<Name>, at));
            i8 call = add_call(x, at);
            add_condition(conditions, IsNegated ? add_negation(call, at) : call, at);
        }
        else
            fail_condition(view_of<Name>, at);
    }

    using rule_builder::set_argument;
    template<auto P>
    constexpr void set_argument(const named_item& table, u32 column, list_type<'(', P, symbol_type<"new-id">>, text_position at)
    {
        set_new_id(table, column, at);
    }
    template<auto P, fixed_string Name, typename... Args>
    constexpr void set_argument(const named_item& table, u32 column, list_type<'(', P, symbol_type<Name>, Args...> call,
                                text_position at)
    {
        if (column == table.first_list_column)
            fail_no_list(at);
        else
            set_column(column, add_value(call, at, table.parameters[column]));
    }
    template<auto P, typename... Items>
    constexpr void set_values(const named_item& table, u32 column, list_type<'[', P, Items...>)
    {
        u32 i = 0;
        ((set_column(column + i, add_value(Items{}, P.of_item[i], table.parameters[column + i])), i++), ...);
    }
    template<auto P, typename... Items>
    constexpr void set_argument(const named_item& table, u32 column, list_type<'[', P, Items...> values, text_position at)
    {
        if (column != table.first_list_column)
            fail_no_call(at);
        else if (can_be_list(values, sizeof...(Items), table, at))
        {
            set_values(table, column, values);
            set_rest(table, column + sizeof...(Items), nullptr, at, at);
        }
    }
    template<auto P, typename Rest, typename... Items>
    constexpr void set_argument(const named_item& table, u32 column, dotted_list_type<'[', P, Rest, Items...>, text_position at)
    {
        if (column != table.first_list_column)
            fail_no_call(at);
        else if (can_be_list(list_type<'[', P, Items..., Rest>{}, sizeof...(Items), table, at))
        {
            const atom rest = Rest{};
            set_values(table, column, list_type<'[', P, Items...>{});
            set_rest(table, column + sizeof...(Items), &rest, P.of_item[sizeof...(Items)], at);
        }
    }
    template<char Opener, auto P, typename... Items>
    constexpr void set_row(const named_item& table, const argument_indices& indices, list_type<Opener, P, Items...>)
    {
        for (u32 column = 0; column < table.num_arguments() && !has_error(); column++)
        {
            int i = 0;
            ((i++ == indices[column] ? set_argument(table, column, Items{}, P.of_item[i - 1]) : void()), ...);
        }
    }
    constexpr void set_new_row(const atom&, text_position at) { fail_no_new_row(at); }
    template<auto P, fixed_string Name, typename... Args>
    constexpr void set_new_row(list_type<'(', P, symbol_type<Name>, Args...> x, text_position at)
    {
        if constexpr (!has_kind<Name, named_item_kind::table>)
            fail_no_new_row(at);
        else if (argument_indices indices; find_arguments(*item_named<Name>, x, at, indices))
        {
            start_new_row(*item_named<Name>, indices, at);
            set_row(*item_named<Name>, indices, arguments_of(x));
        }
    }

    constexpr void convert_rule(const atom&, text_position at) { fail_no_rule(at); }
    template<auto P, typename NewRow, typename Condition, typename... Conditions>
    constexpr void convert_rule(list_type<'(', P, symbol_type<"<-">, NewRow, Condition, Conditions...>, text_position at)
    {
        u32 i = 2;
        bind_condition(Condition{}, P.of_item[i]);
        (bind_condition(Conditions{}, P.of_item[++i]), ...);
        i = 2;
        if (!has_error())
            convert_condition<false>(Condition{}, P.of_item[i]);
        ((i++, has_error() ? void() : convert_condition<false>(Conditions{}, P.of_item[i])), ...);
        check_has_table(at);
        if (!has_error())
            set_new_row(NewRow{}, P.of_item[1]);
        finish_rule(at);
    }
    template<typename Rule> constexpr void convert(Rule x, text_position at) { convert_rule(x, at); }
    template<auto P, typename Rule>
    constexpr void convert(list_type<'(', P, symbol_type<"assume-termination">, Rule>, text_position)
    {
        convert_rule(Rule{}, P.of_item[1]);
        r.is_termination_assumed = true;
    }
};

// Tree gives only the file's name.
template<const auto& Names, const auto& Tree, typename Rule, text_position Position> struct matched_rule
{
    struct result
    {
        rule value;
        bool has_error;
    };
    static consteval rule_matcher<Names> convert()
    {
        rule_matcher<Names> matcher{{.names = {Names.data(), Names.size()}, .file_name = Tree.file_name}};
        matcher.convert(Rule{}, Position);
        return matcher;
    }
    static constexpr result converted = [] {
        auto matcher = convert();
        return matcher.has_error() ? result{{}, true} : result{matcher.r, false};
    }();
    static consteval const rule& value()
    {
        // Clang evaluates the message of a static_assert that holds too, which would convert every rule twice.
        if constexpr (converted.has_error)
            static_assert(!converted.has_error, convert().error);
        return converted.value;
    }
};
// Every rule is converted in a constant evaluation of its own, because compilers limit the steps of each one.
template<const auto& Names, const auto& Tree, typename Text, typename Indices> struct matched_rules;
template<const auto& Names, const auto& Tree, auto P, typename... Rules, usize... I>
struct matched_rules<Names, Tree, list_type<0, P, Rules...>, std::index_sequence<I...>>
{
    static constexpr std::array<rule, sizeof...(Rules)> value{matched_rule<Names, Tree, Rules, P.of_item[I]>::value()...};
};
// Converts the text of Tree to its type, and then matches the type of each rule.
template<const auto& Names, const auto& Tree> consteval auto make_rules()
{
    static_assert(!Tree.has_error(), message_of(Tree));
    if constexpr (Tree.has_error())
        return std::array<rule, 0>{};
    else
    {
        constexpr auto rules = matched_rules<Names, Tree, type_of<Tree>, std::make_index_sequence<Tree.top.list.range.size>>::value;
        constexpr auto termination = check_termination(rules);
        static_assert(termination.is_proven(), message_of(termination, {rules.data(), rules.size()}, {Names.data(), Names.size()}));
        return rules;
    }
}

} // namespace floormat::lisp
