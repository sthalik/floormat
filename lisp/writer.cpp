#include "writer.hpp"
#include "decimal.hpp"
#include "compat/any-of.hpp"
#include "compat/array-size.hpp"
#include "compat/assert.hpp"
#include "compat/contains.hpp"
#include <cr/GrowableArray.h>

namespace floormat::lisp {

namespace {

// These names need quotes wherever they stand. What a name can't start with depends on its kind.
bool has_char_for_quotes(StringView name)
{
    return name.isEmpty() || name.back() == '.'
           || any_of(name, [](char ch) { return is_delimiter(ch) || ch == '|' || ch == '\\'; });
}

struct broken_list
{
    u32 index, indent, num_closers_after, num_items = 0;
};

} // namespace

writer::writer()
{
    arrayReserve(_chars, 1024);
    arrayReserve(_items, 64);
    arrayReserve(_open_lists, 16);
}
writer::writer(writer&&) noexcept = default;
writer& writer::operator=(writer&&) noexcept = default;
writer::~writer() = default;

void writer::add_chars(StringView s)
{
    arrayAppend(_chars, ArrayView<const char>{s.data(), s.size()});
    for (char ch : s)
        _column += (ch & 0xc0) != 0x80;
}

void writer::add_quoted_chars(char quote, StringView s)
{
    add_chars({&quote, 1});
    for (char ch : s)
    {
        fm_assert(!is_control(ch));
        if (ch == quote || ch == '\\')
            add_chars("\\"_s);
        // In a name, \n is the letter n.
        if (quote == '"' && (ch == '\n' || ch == '\t'))
            add_chars(ch == '\n' ? "\\n"_s : "\\t"_s);
        else
            add_chars({&ch, 1});
    }
    add_chars({&quote, 1});
}

void writer::add_name(StringView name, bool needs_quotes)
{
    fm_assert(!any_of(name, is_control));
    if (needs_quotes || has_char_for_quotes(name))
        add_quoted_chars('|', name);
    else
        add_chars(name);
}

void writer::add_decimal(const decimal& x)
{
    char chars[24];
    u32 first_char = array_size(chars), whole = x.whole;
    u64 fraction = x.fraction;
    for (u32 i = 0; i < x.num_fraction_digits; i++, fraction /= 10)
        chars[--first_char] = char('0' + fraction % 10);
    if (x.num_fraction_digits)
        chars[--first_char] = '.';
    do
        chars[--first_char] = char('0' + whole % 10);
    while (whole /= 10);
    if (x.is_negative)
        chars[--first_char] = '-';
    add_chars({chars + first_char, array_size(chars) - first_char});
}

void writer::begin_item(item_kind kind)
{
    u32 index = u32(_items.size());
    if (index && (_open_lists.isEmpty() || _open_lists.back() + 1 != index))
        add_chars(" "_s);
    arrayAppend(_items, written_item{.first_char = u32(_chars.size()), .first_column = _column, .end_item = index + 1, .kind = kind});
}

void writer::end_item()
{
    auto& x = _items.back();
    x.end_char = u32(_chars.size());
    x.end_column = _column;
}

void writer::begin_list(char opener)
{
    fm_assert(is_opener(opener));
    begin_item(item_kind::list);
    add_chars({&opener, 1});
    arrayAppend(_open_lists, u32(_items.size() - 1));
}

void writer::end_list()
{
    fm_assert(!_open_lists.isEmpty());
    auto& list = _items[_open_lists.back()];
    arrayRemoveSuffix(_open_lists);
    char closer = closer_of(_chars[list.first_char]);
    add_chars({&closer, 1});
    list.end_char = u32(_chars.size());
    list.end_column = _column;
    list.end_item = u32(_items.size());
    if (!_open_lists.isEmpty())
    {
        auto& outer = _items[_open_lists.back()];
        outer.has_list = true;
        outer.has_plist |= list.is_plist || list.has_plist;
    }
}

void writer::write_symbol(StringView name)
{
    if (name.size() > 1 && name.front() == ':')
        add_keyword(name.exceptPrefix(1));
    else
    {
        begin_item(item_kind::symbol);
        add_name(name, !name.isEmpty() && contains("$#'."_s, name.front()) || is_numeric_token(name.data(), u32(name.size())));
        end_item();
    }
}

void writer::add_keyword(StringView name)
{
    begin_item(item_kind::symbol);
    add_chars(":"_s);
    add_name(name, false);
    end_item();
    u32 index = u32(_items.size()) - 1;
    if (!_open_lists.isEmpty() && _open_lists.back() + 1 == index)
        _items[_open_lists.back()].is_plist = true;
}

void writer::write_keyword(StringView name)
{
    fm_assert(!name.contains('_'));
    add_keyword(name);
}

void writer::write_variable(StringView name)
{
    begin_item(item_kind::variable);
    add_chars("$"_s);
    add_name(name, !name.isEmpty() && contains("'."_s, name.front()));
    end_item();
}

void writer::write_string(StringView s)
{
    begin_item(item_kind::string);
    add_quoted_chars('"', s);
    end_item();
}

void writer::write_integer(i64 x)
{
    fm_assert(x == i32(x));
    write_number({.whole = i32(x)});
}

void writer::write_number(fixed_point x)
{
    begin_item(item_kind::number);
    add_decimal(shortest_decimal(x));
    end_item();
}

void writer::write_float(float x)
{
    begin_item(item_kind::number);
    add_decimal(shortest_decimal(x));
    end_item();
}

void writer::write_boolean(bool x)
{
    begin_item(item_kind::boolean);
    add_chars(x ? "#t"_s : "#f"_s);
    end_item();
}

void writer::write_character(char32_t x)
{
    begin_item(item_kind::character);
    add_chars("#\\"_s);
    StringView name;
    for (auto& named : named_characters)
        if (name.isEmpty() && named.character == x)
            name = named.name;
    if (!name.isEmpty())
        add_chars(name);
    else if (x < 0x20)
    {
        char hex_digits[] = {'x', char('0' + x / 16), "0123456789abcdef"[x % 16]};
        add_chars({hex_digits, 3});
    }
    else
        add_chars(encode_utf8_character(x).view());
    end_item();
}

void writer::write_tree(const heap_syntax_tree& tree)
{
    struct unfinished_list
    {
        ArrayView<const item> items_left;
        bool is_dotted;
    };
    fm_assert(!tree.has_error());
    Array<unfinished_list> lists;
    arrayReserve(lists, 16);
    arrayAppend(lists, unfinished_list{tree.items_of(tree.top), false});
    while (!lists.isEmpty())
    {
        auto& list = lists.back();
        if (list.items_left.isEmpty())
        {
            arrayRemoveSuffix(lists);
            if (!lists.isEmpty())
                end_list();
            continue;
        }
        const auto& x = list.items_left.front();
        if (list.is_dotted && list.items_left.size() == 1)
            add_chars(" ."_s);
        list.items_left = list.items_left.exceptPrefix(1);
        switch (x.kind)
        {
        case item_kind::list:
            begin_list(x.list.opener);
            arrayAppend(lists, unfinished_list{tree.items_of(x), x.is_dotted_list()});
            break;
        case item_kind::symbol: write_symbol(tree.text_of(x)); break;
        case item_kind::variable: write_variable(tree.text_of(x)); break;
        case item_kind::number: write_number(x.number); break;
        case item_kind::string: write_string(tree.text_of(x)); break;
        case item_kind::boolean: write_boolean(x.is_true); break;
        case item_kind::character: write_character(x.character); break;
        }
    }
}

String writer::text(u32 right_margin) const
{
    fm_assert(_open_lists.isEmpty());
    Array<char> out;
    arrayReserve(out, 2 * _chars.size() + 16);
    Array<broken_list> lists;
    arrayReserve(lists, 16);
    StringView chars{_chars.data(), _chars.size()};
    u32 column = 0, end_of_previous = 0;
    auto add = [&](StringView s) { arrayAppend(out, ArrayView<const char>{s.data(), s.size()}); };
    for (u32 i = 0; i < _items.size();)
    {
        const auto& x = _items[i];
        auto separator = chars.slice(end_of_previous, x.first_char); // can hold the '.' of a dotted list
        u32 width = x.end_column - x.first_column, indent = 0, num_closers_after = 0;
        bool is_on_new_line = i > 0;
        if (!lists.isEmpty())
        {
            auto& list = lists.back();
            const auto& outer = _items[list.index];
            bool is_second_after_symbol = list.num_items == 1 && _items[list.index + 1].kind == item_kind::symbol;
            num_closers_after = x.end_item == outer.end_item ? list.num_closers_after + 1 : 0;
            if (!list.num_items)
                is_on_new_line = false;
            else if (outer.is_plist)
                is_on_new_line = list.num_items % 2 == 0;
            else if (outer.has_list)
                is_on_new_line = !is_second_after_symbol;
            else
                is_on_new_line = column + separator.size() + width + num_closers_after > right_margin;
            if (outer.has_list && !outer.is_plist && is_second_after_symbol)
                list.indent = column + u32(separator.size());
            indent = list.indent;
            list.num_items++;
        }
        if (is_on_new_line)
        {
            add("\n"_s);
            for (char& ch : arrayAppend(out, NoInit, indent))
                ch = ' ';
            column = indent;
            separator = separator.exceptPrefix(1);
        }
        add(separator);
        column += u32(separator.size());
        bool is_empty_or_no_list = x.end_item == i + 1;
        if (is_empty_or_no_list || !x.has_plist && column + width + num_closers_after <= right_margin)
        {
            add(chars.slice(x.first_char, x.end_char));
            column += width;
            end_of_previous = x.end_char;
            i = x.end_item;
        }
        else
        {
            add(chars.slice(x.first_char, x.first_char + 1));
            column++;
            end_of_previous = x.first_char + 1;
            arrayAppend(lists, broken_list{.index = i, .indent = column, .num_closers_after = num_closers_after});
            i++;
        }
        for (; !lists.isEmpty() && _items[lists.back().index].end_item == i; arrayRemoveSuffix(lists))
        {
            end_of_previous = _items[lists.back().index].end_char;
            add(chars.slice(end_of_previous - 1, end_of_previous));
            column++;
        }
    }
    if (!out.isEmpty())
        add("\n"_s);
    return String{out.data(), out.size()};
}

} // namespace floormat::lisp
