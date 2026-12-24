#pragma once
#include "operator-tree.hpp"
#include <limits>
#include <string_view>

namespace lisp {

using std::string_view;

struct message
{
    std::array<char, 300> text{};
    usize length = 0;

    constexpr const char* data() const { return text.data(); }
    constexpr usize size() const { return length; }
    constexpr void add(string_view s)
    {
        for (char ch : s)
            if (length < text.size())
                text[length++] = ch;
    }
    constexpr void add(char ch) { add(string_view{&ch, 1}); }
    constexpr void add(int n)
    {
        if (n >= 10)
            add(n / 10);
        add(char('0' + n % 10));
    }
};

template<auto P> constexpr string_view name_of()
{
    string_view s = __PRETTY_FUNCTION__;
    s = s.substr(s.find("P = ") + 4);
    s = s.substr(0, s.find_first_of("];"));
    return s.substr(s.find_last_of(":.&") + 1);
}
template<typename T> constexpr string_view type_name_of()
{
    string_view s = __PRETTY_FUNCTION__;
    s = s.substr(s.find("T = ") + 4);
    return s.substr(0, s.find_first_of("];"));
}

struct parameter
{
    string_view name, type_name;
    const void* type = nullptr;
    const functions* fn = nullptr;
    u64 max_value = 0;
};
template<typename T> constexpr parameter make_parameter(string_view name, const functions* fn = nullptr)
{
    u64 max_value;
    if constexpr (std::is_enum_v<T>)
        max_value = u64(std::numeric_limits<std::underlying_type_t<T>>::max());
    else
        max_value = u64(std::numeric_limits<T>::max());
    return {name, type_name_of<T>(), &tag_address<T>, fn, max_value};
}

enum class item_kind : i8 { table, condition, value, rows, constant };
struct named_item
{
    string_view name;
    item_kind kind{};
    const functions* fn = nullptr;
    std::array<parameter, 8> params{};
    int num_params = 0, stack_column = -1;
    string_view stack_name;
    parameter result{};
    u64 value = 0;

    constexpr int num_arguments() const { return stack_column < 0 ? num_params : stack_column + 1; }
    constexpr int stack_capacity() const { return num_params - stack_column; }
    constexpr string_view argument_name(int i) const { return i == stack_column ? stack_name : params[usize(i)].name; }
};

template<typename Row> inline constexpr Row static_row{};
template<typename Row, usize I> constexpr const auto* field_address()
{
    auto& [...f] = static_row<Row>;
    return &f...[I];
}
template<typename> struct signature;
template<typename F, typename R, typename S, typename... Ts> struct signature<R (F::*)(const S&, Ts...) const>
{
    using result = R;
    static constexpr int num_params = int(sizeof...(Ts));
    static constexpr std::array<parameter, 8> params{make_parameter<Ts>("")...};
};
template<typename F> F closure_of(const cpp_function<F>&);

template<auto P> constexpr named_item make_item()
{
    named_item item;
    item.name = name_of<P>();
    if constexpr (std::is_member_object_pointer_v<decltype(P)>)
    {
        using Row = member_of<decltype(P)>::table::row;
        item.kind = item_kind::table;
        item.fn = &table_fn<P>;
        [&]<usize... I>(std::index_sequence<I...>) {
            item.num_params = int(sizeof...(I));
            ((item.params[I] = make_parameter<std::remove_cvref_t<decltype(*field_address<Row, I>())>>(
                  name_of<field_address<Row, I>()>(), &field_fn<Row, I>)), ...);
        }(std::make_index_sequence<std::tuple_size_v<decltype(as_tuple(Row{}))>>{});
        if constexpr (requires { Row::first_stack_column; })
        {
            item.stack_column = Row::first_stack_column;
            item.stack_name = Row::stack_name;
        }
    }
    else if constexpr (requires { closure_of(*P); })
    {
        using F = decltype(closure_of(*P));
        using signature_type = signature<decltype(&F::operator())>;
        using R = signature_type::result;
        item.fn = &call_traits<F, decltype(&F::operator())>::fn;
        item.params = signature_type::params;
        item.num_params = signature_type::num_params;
        if constexpr (std::is_same_v<R, bool>)
            item.kind = item_kind::condition;
        else if constexpr (std::is_integral_v<R>)
        {
            item.kind = item_kind::value;
            item.result = make_parameter<R>("");
        }
        else
        {
            item.kind = item_kind::rows;
            item.result = make_parameter<std::remove_cvref_t<decltype(*std::declval<R>().begin())>>("");
        }
    }
    else
    {
        item.kind = item_kind::constant;
        item.result = make_parameter<std::remove_cvref_t<decltype(*P)>>("");
        item.value = u64(*P);
    }
    return item;
}
template<auto... Ps> constexpr std::array<named_item, sizeof...(Ps)> names_from() { return {make_item<Ps>()...}; }

struct source_location { string_view file; int line = 1; };

constexpr bool is_opener(char ch) { return ch == '(' || ch == '[' || ch == '{'; }
constexpr bool is_closer(char ch) { return ch == ')' || ch == ']' || ch == '}'; }
constexpr char closer_of(char ch) { return ch == '(' ? ')' : ch == '[' ? ']' : '}'; }
constexpr bool is_space(char ch) { return ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r'; }

struct cell
{
    char opener = 0;
    string_view text;
    int pos = 0, first = -1, next = -1, rest = -1;

    constexpr bool is_atom() const { return !opener; }
    constexpr bool is_anonymous() const { return is_atom() && text == "?"; }
    constexpr bool is_variable() const { return is_atom() && text[0] == '?'; }
    constexpr bool is_number() const { return is_atom() && text[0] >= '0' && text[0] <= '9'; }
};

struct reader
{
    string_view source;
    source_location location;
    std::array<cell, 1024> cells{};
    int num_cells = 0;
    usize pos = 0;
    message error;

    constexpr const cell& operator[](int i) const { return cells[usize(i)]; }
    constexpr bool has_error() const { return error.length; }
    constexpr void add_position(int at)
    {
        int line = location.line, column = 1;
        for (char ch : source.substr(0, usize(at)))
            if (ch == '\n')
                line++, column = 1;
            else
                column++;
        if (!location.file.empty())
        {
            error.add(location.file);
            error.add(':');
        }
        error.add(line);
        error.add(':');
        error.add(column);
    }
    constexpr int fail(int at, const auto&... parts)
    {
        if (!has_error())
        {
            add_position(at);
            error.add(": ");
            (error.add(parts), ...);
        }
        return -1;
    }
    constexpr void skip_space()
    {
        for (; pos < source.size() && (is_space(source[pos]) || source[pos] == ';'); pos++)
            if (source[pos] == ';')
                while (pos + 1 < source.size() && source[pos + 1] != '\n')
                    pos++;
    }
    constexpr int add_cell(const cell& c)
    {
        if (num_cells == int(cells.size()))
            return fail(c.pos, "too many symbols in one text");
        cells[usize(num_cells)] = c;
        return num_cells++;
    }
    constexpr int read_atom()
    {
        usize from = pos;
        while (pos < source.size() && !is_space(source[pos]) && !is_opener(source[pos]) && !is_closer(source[pos]) && source[pos] != ';')
            pos++;
        return add_cell({.text = source.substr(from, pos - from), .pos = int(from)});
    }
    constexpr int read_list()
    {
        char opener = source[pos];
        int list = add_cell({.opener = opener, .pos = int(pos)}), last = -1, dot = -1;
        pos++;
        while (list >= 0)
        {
            skip_space();
            if (pos == source.size())
                return fail(cells[usize(list)].pos, "this '", opener, "' is never closed");
            if (is_closer(source[pos]))
            {
                if (source[pos] != closer_of(opener))
                {
                    fail(int(pos), "expected '", closer_of(opener), "' but found '", source[pos], "'; the '", opener, "' is at ");
                    add_position(cells[usize(list)].pos);
                    return -1;
                }
                pos++;
                if (dot >= 0 && cells[usize(list)].rest < 0)
                    return fail(dot, "nothing follows this '.'");
                return list;
            }
            int item_pos = int(pos), item = read_item();
            if (item < 0)
                return -1;
            if (cells[usize(item)].is_atom() && cells[usize(item)].text == ".")
            {
                if (dot >= 0 || last < 0)
                    return fail(item_pos, "a '.' goes between the last item and the rest of the list");
                dot = item_pos;
            }
            else if (dot >= 0)
            {
                if (cells[usize(list)].rest >= 0)
                    return fail(item_pos, "only one item may follow a '.'");
                cells[usize(list)].rest = item;
            }
            else
            {
                (last < 0 ? cells[usize(list)].first : cells[usize(last)].next) = item;
                last = item;
            }
        }
        return -1;
    }
    constexpr int read_item()
    {
        if (is_opener(source[pos]))
            return read_list();
        else if (is_closer(source[pos]))
            return fail(int(pos), "this '", source[pos], "' closes nothing");
        else
            return read_atom();
    }
};

inline constexpr std::array<char, 24> row_ids{};

struct variable_value
{
    string_view name;
    parameter type;
    std::array<node, 4> nodes{};
    int num_nodes = 1;
    bool is_stack = false;
};
struct condition_list
{
    std::array<int, 12> items{};
    int count = 0;
};

template<typename Names> struct rule_compiler
{
    const Names& names;
    reader& in;
    rule r{};
    std::array<variable_value, 16> vars{};
    int num_vars = 0, num_negated = 0;

    constexpr const named_item* find_name(string_view name) const
    {
        for (auto& item : names)
            if (item.name == name)
                return &item;
        return nullptr;
    }
    constexpr const variable_value* find_variable(string_view name) const
    {
        for (int i = 0; i < num_vars; i++)
            if (vars[usize(i)].name == name)
                return &vars[usize(i)];
        return nullptr;
    }
    constexpr int add_node(const node& x, int pos)
    {
        if (r.t.count == int(r.t.n.size()))
            return in.fail(pos, "this rule has too many operators");
        return r.t.add(x);
    }
    constexpr int add_operator(op kind, int a, int b, int pos)
    {
        if (a < 0 || (b < 0 && kind != op::negate))
            return -1;
        return add_node({.kind = kind, .arg = {i8(a), i8(b), -1}}, pos);
    }
    constexpr void add_condition(condition_list& list, int i, int pos)
    {
        if (i < 0)
            return;
        if (list.count == int(list.items.size()))
            in.fail(pos, "this rule has too many conditions");
        else
            list.items[usize(list.count++)] = i;
    }
    static constexpr node column_node(const named_item& table, const void* id, int column)
    {
        return {.kind = op::column, .col = i8(column), .id = id, .fn = table.params[usize(column)].fn};
    }
    static constexpr bool is_same_column(const node& a, const node& b) { return a.id == b.id && a.col == b.col; }

    constexpr bool find_arguments(int goal, const named_item& table, std::array<int, 8>& cells)
    {
        for (int& c : cells)
            c = -1;
        int arg = in[in[goal].first].next, count = 0;
        if (arg >= 0 && in[arg].opener == '{')
        {
            if (in[arg].next >= 0)
                return in.fail(in[in[arg].next].pos, "nothing may follow the {columns}"), false;
            for (int key = in[arg].first; key >= 0; key = in[in[key].next].next)
            {
                int column = -1;
                for (int i = 0; i < table.num_arguments(); i++)
                    if (in[key].is_atom() && table.argument_name(i) == in[key].text)
                        column = i;
                if (column < 0)
                    return fail_with_columns(in[key].pos, table, "no column '", in[key].text, "'"), false;
                if (cells[usize(column)] >= 0)
                    return in.fail(in[key].pos, "column '", in[key].text, "' is given twice"), false;
                if (in[key].next < 0)
                    return in.fail(in[key].pos, "column '", in[key].text, "' has no value"), false;
                cells[usize(column)] = in[key].next;
            }
            return true;
        }
        for (; arg >= 0; arg = in[arg].next, count++)
            if (count < table.num_arguments())
                cells[usize(count)] = arg;
        if (count != table.num_arguments())
            return fail_with_columns(in[goal].pos, table, count, " columns given"), false;
        return true;
    }
    constexpr void fail_with_columns(int pos, const named_item& table, const auto&... parts)
    {
        if (in.has_error())
            return;
        in.fail(pos, parts..., "; ", table.name, " has (");
        for (int i = 0; i < table.num_arguments(); i++)
        {
            if (i)
                in.error.add(' ');
            in.error.add(table.argument_name(i));
        }
        in.error.add(')');
    }

    constexpr void bind_variable(int c, const named_item& table, const void* id, int column, bool is_stack)
    {
        if (c < 0 || !in[c].is_variable() || in[c].is_anonymous() || find_variable(in[c].text))
            return;
        if (num_vars == int(vars.size()))
            return void(in.fail(in[c].pos, "this rule has too many variables"));
        auto& v = vars[usize(num_vars++)];
        v = {.name = in[c].text, .type = table.params[usize(column < table.num_params ? column : column - 1)], .is_stack = is_stack};
        v.num_nodes = is_stack ? table.num_params - column : 1;
        for (int i = 0; i < v.num_nodes; i++)
            v.nodes[usize(i)] = column_node(table, id, column + i);
    }
    constexpr void bind_table_variables(const named_item& table, const void* id, const std::array<int, 8>& cells)
    {
        for (int i = 0; i < table.num_arguments(); i++)
        {
            int c = cells[usize(i)];
            if (i != table.stack_column || c < 0)
                bind_variable(c, table, id, i, false);
            else if (in[c].is_atom())
                bind_variable(c, table, id, i, true);
            else
            {
                int column = i;
                for (int item = in[c].first; item >= 0 && column < table.num_params; item = in[item].next)
                    bind_variable(item, table, id, column++, false);
                bind_variable(in[c].rest, table, id, column, true);
            }
        }
    }

    constexpr const parameter* type_of(int c) const
    {
        if (in[c].is_variable())
        {
            auto* v = find_variable(in[c].text);
            return v ? &v->type : nullptr;
        }
        auto* item = find_name(in[c].is_atom() ? in[c].text : in[c].first >= 0 ? in[in[c].first].text : "");
        return item && item->result.type ? &item->result : nullptr;
    }
    constexpr bool has_type(int c, const parameter& expected)
    {
        auto* type = type_of(c);
        if (type && type->type != expected.type)
            return in.fail(in[c].pos, "expected ", expected.type_name, expected.name.empty() ? "" : " for ", expected.name, ", found ", type->type_name), false;
        return true;
    }
    constexpr int build_value(int c, const parameter& expected)
    {
        auto& x = in[c];
        if (x.is_anonymous())
            return in.fail(x.pos, "'?' stands for any value, so it can't be used here");
        if (x.is_number())
        {
            u64 n = 0;
            for (char ch : x.text)
            {
                if (ch < '0' || ch > '9' || n > (expected.max_value - u64(ch - '0')) / 10)
                    return in.fail(x.pos, "'", x.text, "' is no number that fits ", expected.type_name);
                n = n * 10 + u64(ch - '0');
            }
            return add_node({.kind = op::literal, .literal = n}, x.pos);
        }
        if (x.is_variable())
        {
            auto* v = find_variable(x.text);
            if (!v)
                return in.fail(x.pos, x.text, " has no value, because no table in this rule names it");
            if (v->is_stack)
                return in.fail(x.pos, x.text, " is a list, expected one value");
            return has_type(c, expected) ? add_node(v->nodes[0], x.pos) : -1;
        }
        if (x.is_atom())
        {
            auto* item = find_name(x.text);
            if (!item || item->kind != item_kind::constant)
                return in.fail(x.pos, "no constant '", x.text, "'");
            return has_type(c, expected) ? add_node({.kind = op::literal, .literal = item->value}, x.pos) : -1;
        }
        return has_type(c, expected) ? build_call(c, item_kind::value) : -1;
    }
    constexpr int build_call(int c, item_kind kind)
    {
        auto* item = in[c].opener == '(' && in[c].first >= 0 ? find_name(in[in[c].first].text) : nullptr;
        if (!item || item->kind != kind)
            return in.fail(in[c].pos, "expected a call to a C++ function", kind == item_kind::rows ? " that yields rows" : "");
        node call{.kind = op::call, .fn = item->fn};
        int count = 0;
        for (int arg = in[in[c].first].next; arg >= 0; arg = in[arg].next, count++)
            if (count < item->num_params)
            {
                int value = build_value(arg, item->params[usize(count)]);
                if (value < 0)
                    return -1;
                call.arg[usize(count)] = i8(value);
            }
        if (count != item->num_params)
            return in.fail(in[c].pos, item->name, " takes ", item->num_params, " arguments, ", count, " given");
        return add_node(call, in[c].pos);
    }

    constexpr void compare(condition_list& list, op kind, const node& column, int value, int pos)
    {
        if (value >= 0)
            add_condition(list, add_operator(kind, add_node(column, pos), value, pos), pos);
    }
    constexpr void match_value(condition_list& list, const named_item& table, const void* id, int column, int c)
    {
        auto left = column_node(table, id, column);
        if (in[c].is_anonymous())
            return;
        if (in[c].is_variable())
            if (auto* v = find_variable(in[c].text); v && !v->is_stack && is_same_column(v->nodes[0], left))
                return;
        compare(list, op::equal, left, build_value(c, table.params[usize(column)]), in[c].pos);
    }
    constexpr void match_rest(condition_list& list, const named_item& table, const void* id, int column, int c)
    {
        if (in[c].is_anonymous())
            return;
        auto* v = in[c].is_variable() ? find_variable(in[c].text) : nullptr;
        if (!v || !v->is_stack)
            return void(in.fail(in[c].pos, "expected a [list] or a variable that stands for one"));
        if (v->num_nodes && column < table.num_params && is_same_column(v->nodes[0], column_node(table, id, column)))
            return;
        for (int i = 0; i < v->num_nodes || column + i < table.num_params; i++)
        {
            node empty{.kind = op::literal};
            const node& left = column + i < table.num_params ? column_node(table, id, column + i) : empty;
            add_condition(list, add_operator(op::equal, add_node(left, in[c].pos),
                                             add_node(i < v->num_nodes ? v->nodes[usize(i)] : empty, in[c].pos), in[c].pos), in[c].pos);
        }
    }
    constexpr void match_stack(condition_list& list, const named_item& table, const void* id, int c)
    {
        int column = table.stack_column;
        if (in[c].is_atom())
            return match_rest(list, table, id, column, c);
        for (int item = in[c].first; item >= 0; item = in[item].next, column++)
        {
            if (column == table.num_params)
                return void(in.fail(in[item].pos, table.stack_name, " holds at most ", table.stack_capacity()));
            match_value(list, table, id, column, item);
            if (in[item].next < 0 && in[item].is_variable())
                compare(list, op::not_equal, column_node(table, id, column), add_node({.kind = op::literal}, in[item].pos), in[item].pos);
        }
        if (in[c].rest >= 0)
            match_rest(list, table, id, column, in[c].rest);
        else if (column < table.num_params)
            compare(list, op::equal, column_node(table, id, column), add_node({.kind = op::literal}, in[c].pos), in[c].pos);
    }
    constexpr void match_table(condition_list& list, const named_item& table, const void* id, const std::array<int, 8>& cells)
    {
        for (int i = 0; i < table.num_arguments(); i++)
            if (int c = cells[usize(i)]; c < 0)
                continue;
            else if (i == table.stack_column)
                match_stack(list, table, id, c);
            else
                match_value(list, table, id, i, c);
    }

    constexpr int join_conditions(const condition_list& list, int pos)
    {
        int all = list.count ? list.items[0] : -1;
        for (int i = 1; i < list.count; i++)
            all = add_operator(op::both, all, list.items[usize(i)], pos);
        return all;
    }
    constexpr void build_member(condition_list& list, int goal, bool is_negated)
    {
        int value = in[in[goal].first].next, stack = value < 0 ? -1 : in[value].next;
        auto* v = stack >= 0 && in[stack].is_variable() ? find_variable(in[stack].text) : nullptr;
        if (!v || !v->is_stack)
            return void(in.fail(in[goal].pos, "expected (member value ?list)"));
        condition_list differences;
        for (int i = 0; i < v->num_nodes; i++)
            compare(differences, op::not_equal, v->nodes[usize(i)], build_value(value, v->type), in[goal].pos);
        int none = join_conditions(differences, in[goal].pos);
        add_condition(list, is_negated ? none : add_operator(op::negate, none, -1, in[goal].pos), in[goal].pos);
    }
    constexpr void build_comparison(condition_list& list, int goal, bool is_equal)
    {
        int a = in[in[goal].first].next, b = a < 0 ? -1 : in[a].next;
        if (b < 0 || in[b].next >= 0)
            return void(in.fail(in[goal].pos, "a comparison takes two values"));
        auto* type = type_of(a) ? type_of(a) : type_of(b);
        if (!type)
            return void(in.fail(in[goal].pos, "a comparison needs a variable or a named value"));
        int x = build_value(a, *type), y = x < 0 ? -1 : build_value(b, *type);
        add_condition(list, add_operator(is_equal ? op::equal : op::not_equal, x, y, in[goal].pos), in[goal].pos);
    }
    constexpr void build_absence(condition_list& list, const named_item& table, int goal)
    {
        std::array<int, 8> cells{};
        if (!find_arguments(goal, table, cells))
            return;
        if (num_negated == int(row_ids.size()) - 4)
            return void(in.fail(in[goal].pos, "too many negated tables"));
        node absent{.kind = op::any, .id = &row_ids[usize(4 + num_negated++)], .fn = table.fn};
        if (int c = cells[0]; c >= 0 && !in[c].is_anonymous() && table.stack_column != 0)
        {
            absent.arg[1] = i8(build_value(c, table.params[0]));
            cells[0] = -1;
        }
        condition_list matches;
        match_table(matches, table, absent.id, cells);
        absent.arg[0] = i8(join_conditions(matches, in[goal].pos));
        if (!in.has_error())
            add_condition(list, add_operator(op::negate, add_node(absent, in[goal].pos), -1, in[goal].pos), in[goal].pos);
    }

    constexpr string_view operator_of(int goal) const
    {
        return in[goal].opener == '(' && in[goal].first >= 0 && in[in[goal].first].is_atom() ? in[in[goal].first].text : "";
    }
    constexpr void add_row_source(int goal)
    {
        auto name = operator_of(goal);
        auto* item = find_name(name);
        bool is_table = item && item->kind == item_kind::table;
        if (!is_table && name != "in")
            return;
        if (r.from_count == int(r.from.size()))
            return void(in.fail(in[goal].pos, "a rule matches at most ", int(r.from.size()), " tables"));
        auto& source = r.from[usize(r.from_count)];
        source.id = &row_ids[usize(r.from_count++)];
        if (std::array<int, 8> cells{}; is_table)
        {
            source.fn = item->fn;
            if (find_arguments(goal, *item, cells))
                bind_table_variables(*item, source.id, cells);
        }
        else
        {
            int variable = in[in[goal].first].next, call = variable < 0 ? -1 : in[variable].next;
            auto* type = call < 0 ? nullptr : type_of(call);
            if (!type || !in[variable].is_variable() || in[call].next >= 0)
                return void(in.fail(in[goal].pos, "expected (in ?variable (function …))"));
            if (find_variable(in[variable].text) || num_vars == int(vars.size()))
                return void(in.fail(in[variable].pos, in[variable].text, " already has a value"));
            auto& v = vars[usize(num_vars++)];
            v = {.name = in[variable].text, .type = *type};
            v.nodes[0] = {.kind = op::value, .id = source.id};
        }
    }
    constexpr void build_goal(condition_list& list, int goal, int& source, bool is_negated)
    {
        auto name = operator_of(goal);
        if (name.empty())
            return void(in.fail(in[goal].pos, "expected (name …)"));
        auto* item = find_name(name);
        if (name == "not")
        {
            int inner = in[in[goal].first].next;
            if (inner < 0 || in[inner].next >= 0 || is_negated)
                return void(in.fail(in[goal].pos, "'not' takes one goal"));
            return build_goal(list, inner, source, true);
        }
        else if (name == "=" || name == "!=")
            return build_comparison(list, goal, (name == "=") != is_negated);
        else if (name == "member")
            return build_member(list, goal, is_negated);
        else if (name == "in" && !is_negated)
        {
            r.from[usize(source++)].range = i8(build_call(in[in[in[goal].first].next].next, item_kind::rows));
            return;
        }
        else if (item && item->kind == item_kind::condition)
        {
            int call = build_call(goal, item_kind::condition);
            return add_condition(list, is_negated ? add_operator(op::negate, call, -1, in[goal].pos) : call, in[goal].pos);
        }
        else if (item && item->kind == item_kind::table)
        {
            if (is_negated)
                return build_absence(list, *item, goal);
            std::array<int, 8> cells{};
            const void* id = r.from[usize(source++)].id;
            if (find_arguments(goal, *item, cells))
                match_table(list, *item, id, cells);
            return;
        }
        in.fail(in[goal].pos, "no table or condition '", name, "'");
    }
    constexpr void build_head(condition_list& list, int head)
    {
        auto* table = find_name(operator_of(head));
        std::array<int, 8> cells{};
        if (!table || table->kind != item_kind::table)
            return void(in.fail(in[head].pos, "a rule begins with the row it adds, (table …)"));
        if (!find_arguments(head, *table, cells))
            return;
        r.target = table->fn;
        r.width = i8(table->num_params);
        auto assign = [&](int column, int value) { r.set[usize(column)] = i8(value + 1); };
        for (int i = 0; i < table->num_arguments(); i++)
        {
            int c = cells[usize(i)];
            if (c < 0)
                return void(in.fail(in[head].pos, "the new row has no value for '", table->argument_name(i), "'"));
            if (i != table->stack_column)
            {
                assign(i, build_value(c, table->params[usize(i)]));
                continue;
            }
            int column = i, rest = in[c].is_atom() ? c : in[c].rest;
            for (int item = in[c].first; item >= 0; item = in[item].next, column++)
            {
                if (column == table->num_params)
                    return void(in.fail(in[item].pos, table->stack_name, " holds at most ", table->stack_capacity()));
                assign(column, build_value(item, table->params[usize(column)]));
            }
            auto* v = rest >= 0 ? find_variable(in[rest].text) : nullptr;
            if (rest >= 0 && (!v || !v->is_stack))
                return void(in.fail(in[rest].pos, "expected a [list] or a variable that stands for one"));
            int room = table->num_params - column;
            if (v && v->num_nodes > room)
                compare(list, op::equal, v->nodes[usize(room)], add_node({.kind = op::literal}, in[rest].pos), in[rest].pos);
            for (int k = 0; k < room; k++)
                assign(column + k, add_node(v && k < v->num_nodes ? v->nodes[usize(k)] : node{.kind = op::literal}, in[c].pos));
        }
    }
    constexpr bool can_order_sources() const
    {
        int bound = 0;
        for (int pass = 0; pass < r.from_count; pass++)
            for (int s = 0; s < r.from_count; s++)
                if (auto& source = r.from[usize(s)]; source.fn || !(r.slots(source.range) & ~bound))
                    bound |= 1 << s;
        return bound == (1 << r.from_count) - 1;
    }
    constexpr rule compile_rule(int list)
    {
        int head = operator_of(list) == "<-" ? in[in[list].first].next : -1;
        if (head < 0)
            return in.fail(in[list].pos, "expected (<- new-row goal …)"), r;
        int num_tables = 0, source = 0;
        for (int goal = in[head].next; goal >= 0 && !in.has_error(); goal = in[goal].next)
            add_row_source(goal);
        for (int s = 0; s < r.from_count; s++)
            num_tables += r.from[usize(s)].fn != nullptr;
        if (!num_tables)
            in.fail(in[list].pos, "a rule needs a table that can trigger it");
        condition_list list_of_conditions;
        for (int goal = in[head].next; goal >= 0 && !in.has_error(); goal = in[goal].next)
            build_goal(list_of_conditions, goal, source, false);
        if (!in.has_error())
            build_head(list_of_conditions, head);
        if (in.has_error())
            return r;
        for (int i = 0; i < list_of_conditions.count; i++)
        {
            r.conj[usize(r.conj_count++)] = i8(list_of_conditions.items[usize(i)]);
            r.resolve(list_of_conditions.items[usize(i)]);
        }
        for (int i = 0; i < r.width; i++)
            r.resolve(r.set[usize(i)] - 1);
        for (int s = 0; s < r.from_count; s++)
            r.resolve(r.from[usize(s)].range);
        if (!can_order_sources())
            return in.fail(in[list].pos, "a function in (in …) needs a value that it yields itself"), r;
        for (int s = 0; s < r.from_count; s++)
            if (r.from[usize(s)].fn)
                r.make_plan(s);
        r.fuse();
        return r;
    }
};

template<usize MaxRules> struct parse_result
{
    std::array<rule, MaxRules> rules{};
    usize num_rules = 0;
    message error;
    constexpr bool has_error() const { return error.length; }
};
template<usize MaxRules = 32> constexpr parse_result<MaxRules> parse(const auto& names, string_view text, source_location location = {})
{
    parse_result<MaxRules> result;
    reader in{.source = text, .location = location};
    for (in.skip_space(); in.pos < text.size() && !in.has_error(); in.skip_space())
    {
        int list = in.read_item();
        if (list < 0)
            break;
        if (result.num_rules == MaxRules)
            in.fail(in[list].pos, "too many rules in one text");
        else
            result.rules[result.num_rules++] = rule_compiler{names, in}.compile_rule(list);
    }
    result.error = in.error;
    return result;
}

template<usize N> struct rule_text
{
    char text[N]{};
    int line;
    consteval rule_text(const char (&s)[N], int line = __builtin_LINE()) : line{line} { std::copy_n(s, N, text); }
    constexpr string_view view() const { return {text, N - 1}; }
};
template<const auto& Names, rule_text Text, usize MaxRules = 32> constexpr auto make_rules()
{
    static constexpr auto result = parse<MaxRules>(Names, Text.view(), {"", Text.line});
    static_assert(!result.has_error(), result.error);
    std::array<rule, result.num_rules> rules;
    std::copy_n(result.rules.begin(), result.num_rules, rules.begin());
    return rules;
}

} // namespace lisp
