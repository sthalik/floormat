#pragma once
#include "character.hpp"
#include "fixed-point.hpp"
#include "symbol-table.hpp"
#include <array>
#include <source_location>

namespace floormat::lisp {

enum class item_kind : u8 { list, symbol, variable, number, string, boolean, character };

struct text_position
{
    u32 line = 0, column = 0;
};

struct list_value
{
    index_range range;
    char opener = 0;
    bool is_dotted = false;
};

// How much of its arrays the reader has used.
struct used_storage
{
    u32 first_finished_item = 0, num_chars = 0, num_symbols = 0;
};

struct item
{
    item_kind kind = item_kind::list;
    text_position position{};
    union
    {
        list_value list{};
        index_range char_range; // a string's characters
        u32 symbol_index; // a symbol's or a variable's name
        fixed_point number;
        bool is_true;
        char32_t character;
        used_storage used_before_comment; // Only the reader uses this, for a #; whose item isn't read yet.
    };

    constexpr bool has_name() const { return kind == item_kind::symbol || kind == item_kind::variable; }
    constexpr bool is_dotted_list() const { return kind == item_kind::list && list.is_dotted; }
    constexpr u32 num_items_before_dot() const { return kind == item_kind::list ? list.range.size - list.is_dotted : 0; }
};

// message_of() in error-message.hpp writes the message. A constexpr variable can hold this, but no heap memory.
struct reader_error
{
    text_position position;
    StringView format; // %c stands for the next of chars, %u for number, %p for opener_position.
    std::array<char, 3> chars{};
    u32 number = 0;
    text_position opener_position{};
    index_range token{}; // the tree's characters that end the message
};

constexpr bool is_space(char ch) { return ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r'; }
constexpr bool is_opener(char ch) { return ch == '(' || ch == '[' || ch == '{'; }
constexpr bool is_closer(char ch) { return ch == ')' || ch == ']' || ch == '}'; }
constexpr char closer_of(char opener) { return opener == '(' ? ')' : opener == '[' ? ']' : '}'; }
constexpr bool is_abbreviation(char ch) { return ch == '\'' || ch == '`' || ch == ','; }
constexpr bool is_control(char ch) { return u8(ch) < 0x20 && !is_space(ch) || ch == 0x7f; }
// Unlike in Common Lisp, a ' inside a name belongs to it.
constexpr bool is_delimiter(char ch)
{
    return is_space(ch) || is_opener(ch) || is_closer(ch) || ch == '`' || ch == ',' || ch == '"' || ch == ';';
}
// The characters that a name can hold without an escape, and those that a name or a number can start with.
struct name_char_table
{
    bool is_delimiter[256], is_name_char[256], is_name_or_number_start[256];

    consteval name_char_table()
    {
        for (u32 i = 0; i < 256; i++)
        {
            is_delimiter[i] = lisp::is_delimiter(char(i));
            is_name_char[i] = !is_delimiter[i] && !is_control(char(i)) && i != '|' && i != '\\';
            is_name_or_number_start[i] = is_name_char[i] && i != '#' && i != '$' && i != '\'';
        }
    }
};
constexpr inline name_char_table name_chars;

// The most items, characters and names that a text can need. A ' alone needs a list and the name quote.
constexpr u32 max_items_in(u32 text_size) { return 2 * text_size; }
constexpr u32 max_chars_in(u32 text_size)
{
    // ,@ counts twice because add_name() drops the characters of a repeated name only after storing them.
    return text_size + sizeof("quote" "quasiquote" "unquote" "unquote-splicing" "unquote-splicing")
           - sizeof("'" "`" "," ",@" ",@");
}
constexpr u32 max_names_in(u32 text_size) { return (text_size + 1) / 2 + 3; }

// While a list is open, its range holds the index of the list around it and the number of items before the '.'.
// The reader also opens a list for each ' ` , ,@ and #; whose opener is ' ` , @ or ; until it is finished.
struct reader
{
    static constexpr u32 no_list = ~u32{0};

    const char *next_char, *text_end, *line_start = next_char;
    // Pointers, here and in symbol_table, because clang counts each call of a view's member against its limit.
    item* items; // The items of closed lists fill it from its end, the others from its start.
    char* chars;
    symbol_table symbols;
    u32 max_size;
    reader_error& error;
    u32 line = 1, num_unfinished_items = 0, first_finished_item = max_items_in(max_size), num_chars = 0;
    u32 innermost_open_list = no_list, num_open_lists_without_bracket = 0;

    constexpr bool fail(const reader_error& e)
    {
        error = e;
        return false;
    }
    constexpr text_position position() const { return {line, u32(next_char - line_start) + 1}; }
    constexpr char take_char()
    {
        char ch = *next_char++;
        if (ch == '\n')
        {
            line++;
            line_start = next_char;
        }
        return ch;
    }
    constexpr void skip_space_and_comments()
    {
        while (next_char != text_end && (is_space(*next_char) || *next_char == ';'))
            if (take_char() == ';')
                while (next_char != text_end && *next_char != '\n')
                    next_char++;
    }

    constexpr u32 num_finished_items() const { return max_items_in(max_size) - first_finished_item; }
    constexpr u32 num_items_in_open_list() const { return num_unfinished_items - innermost_open_list - 1; }
    constexpr bool add_item(const item& x)
    {
        if (innermost_open_list != no_list)
            if (auto& list = items[innermost_open_list].list; list.is_dotted && num_items_in_open_list() > list.range.size)
                return fail({.position = x.position, .format = "only one item may follow the '.'"_s});
        items[num_unfinished_items++] = x;
        return true;
    }
    constexpr void move_finished_items(list_value& list, u32 from)
    {
        for (u32 i = num_unfinished_items; i > from; i--)
            items[--first_finished_item] = items[i - 1];
        list.range = {first_finished_item, num_unfinished_items - from};
        num_unfinished_items = from;
    }
    constexpr bool open_list(text_position at, char opener)
    {
        list_value list{.range = {.first = innermost_open_list}, .opener = opener};
        if (!add_item({.kind = item_kind::list, .position = at, .list = list}))
            return false;
        innermost_open_list = num_unfinished_items - 1;
        return true;
    }
    constexpr bool open_abbreviation()
    {
        auto at = position();
        char ch = take_char();
        if (ch == ',' && next_char != text_end && *next_char == '@')
            ch = take_char();
        auto name = ch == '\'' ? "quote"_s : ch == '`' ? "quasiquote"_s : ch == ',' ? "unquote"_s : "unquote-splicing"_s;
        u32 first_char = num_chars;
        for (char name_char : name)
            chars[num_chars++] = name_char;
        num_open_lists_without_bracket++;
        return open_list(at, ch) && add_name(item_kind::symbol, at, first_char);
    }
    // add_item() would count the #; as an item after a '.'.
    constexpr void open_expression_comment()
    {
        item comment{.position = position(), .list = {.range = {.first = innermost_open_list}, .opener = ';'}};
        innermost_open_list = num_unfinished_items;
        items[num_unfinished_items++] = comment;
        items[num_unfinished_items++] = {.used_before_comment = {first_finished_item, num_chars, symbols.num_symbols}};
        num_open_lists_without_bracket++;
        next_char += 2;
    }
    constexpr void drop_expression_comment()
    {
        auto used = items[innermost_open_list + 1].used_before_comment;
        num_unfinished_items = innermost_open_list;
        innermost_open_list = items[innermost_open_list].list.range.first;
        first_finished_item = used.first_finished_item;
        num_chars = used.num_chars;
        symbols.keep_first(used.num_symbols);
    }
    constexpr void finish_innermost_list()
    {
        auto& list = items[innermost_open_list].list;
        u32 enclosing = list.range.first;
        move_finished_items(list, innermost_open_list + 1);
        innermost_open_list = enclosing;
    }
    // Lisp reads (a . (b c)) as (a b c). The rest of (a . [b c]) stays a list of its own, because joining the two
    // would lose its kind of bracket.
    constexpr void finish_dotted_list()
    {
        auto& list = items[innermost_open_list].list;
        auto rest = items[num_unfinished_items - 1];
        bool is_joined = rest.kind == item_kind::list && (rest.list.opener == list.opener || !rest.list.range.size);
        num_unfinished_items -= is_joined;
        finish_innermost_list(); // puts the items before the '.' in front of the rest's, which were finished last
        if (is_joined)
        {
            list.range.size += rest.list.range.size;
            list.is_dotted = rest.list.is_dotted;
        }
    }
    // A list that began without a bracket ends after its second item.
    constexpr void finish_lists_without_bracket()
    {
        while (num_open_lists_without_bracket && !is_opener(items[innermost_open_list].list.opener)
               && num_items_in_open_list() == 2)
        {
            if (auto& list = items[innermost_open_list].list; list.opener == ';')
                drop_expression_comment();
            else
            {
                list.opener = '(';
                finish_innermost_list();
            }
            num_open_lists_without_bracket--;
        }
    }
    constexpr bool fail_unfinished_list()
    {
        auto& unfinished = items[innermost_open_list];
        char opener = unfinished.list.opener;
        auto format = is_opener(opener) ? "this '%c' is never closed"_s
                      : opener == '@' ? "nothing follows the characters ,@"_s
                      : opener == ';' ? "nothing follows the characters #;"_s : "nothing follows the character %c"_s;
        return fail({.position = unfinished.position, .format = format, .chars = {opener}});
    }
    constexpr bool close_list()
    {
        auto at = position();
        char closer = take_char();
        if (innermost_open_list == no_list)
            return fail({.position = at, .format = "this '%c' closes nothing"_s, .chars = {closer}});
        auto& list = items[innermost_open_list].list;
        if (!is_opener(list.opener))
            return fail_unfinished_list();
        if (char expected = closer_of(list.opener); closer != expected)
            return fail({.position = at, .format = "expected '%c' but found '%c'; the '%c' is at %p"_s,
                         .chars = {expected, closer, list.opener}, .opener_position = items[innermost_open_list].position});
        if (!list.is_dotted)
            finish_innermost_list();
        else if (num_items_in_open_list() == list.range.size)
            return fail({.position = at, .format = "nothing follows the '.'"_s});
        else
            finish_dotted_list();
        return true;
    }
    constexpr bool add_dot(text_position at)
    {
        if (innermost_open_list == no_list || !num_items_in_open_list() || items[innermost_open_list].list.is_dotted
            || !is_opener(items[innermost_open_list].list.opener))
            return fail({.position = at, .format = "a '.' goes before the last item of a list of two or more"_s});
        auto& list = items[innermost_open_list].list;
        list.is_dotted = true;
        list.range.size = num_items_in_open_list();
        return true;
    }

    constexpr bool read_char(bool is_in_string)
    {
        auto at = position();
        char ch = take_char();
        if (ch == '\\')
        {
            if (next_char == text_end)
                return fail({.position = at, .format = "nothing follows this '\\'"_s});
            auto backslash_at = at;
            at = position();
            ch = take_char();
            if (is_in_string && ch != '"' && ch != '\\' && !is_control(ch))
            {
                if (ch != 'n' && ch != 't')
                    return fail({.position = backslash_at, .format = "this '\\' has no meaning in a string"_s});
                ch = ch == 'n' ? '\n' : '\t';
            }
        }
        if (is_control(ch))
            return fail({.position = at, .format = "the control character %u has no meaning here"_s, .number = u32(ch)});
        chars[num_chars++] = ch;
        return true;
    }
    constexpr bool read_quoted_chars()
    {
        auto at = position();
        char quote = take_char();
        while (next_char != text_end && *next_char != quote)
            if (*next_char == ' ' || name_chars.is_name_char[u8(*next_char)])
                chars[num_chars++] = *next_char++;
            else if (!read_char(quote == '"'))
                return false;
        if (next_char == text_end)
            return fail({.position = at, .format = "this '%c' is never closed"_s, .chars = {quote}});
        take_char();
        return true;
    }
    constexpr bool read_string()
    {
        auto at = position();
        u32 first_char = num_chars;
        return read_quoted_chars()
               && add_item({.kind = item_kind::string, .position = at, .char_range = {first_char, num_chars - first_char}});
    }
    constexpr bool fail_invalid_dispatch_character()
    {
        auto at = position();
        u32 first_char = num_chars;
        next_char++;
        do
            chars[num_chars++] = *next_char++;
        while (next_char != text_end && u8(*next_char) >> 6 == 0b10); // the rest of a UTF-8 character
        return fail({.position = at, .format = "only t, f, \\, ; and | can follow this '#'; invalid dispatch character: "_s,
                     .token = {first_char, num_chars - first_char}});
    }
    constexpr bool read_boolean()
    {
        auto at = position();
        usize num_chars_left = usize(text_end - next_char);
        bool is_true = num_chars_left > 1 && next_char[1] == 't', is_false = num_chars_left > 1 && next_char[1] == 'f';
        if (!is_true && !is_false && num_chars_left > 1 && !is_space(next_char[1]) && !is_control(next_char[1]))
            return fail_invalid_dispatch_character();
        else if (!is_true && !is_false || num_chars_left > 2 && !name_chars.is_delimiter[u8(next_char[2])])
            return fail({.position = at,
                         .format = "only #t, #f, a character like #\\a, #; and a comment in #| |# can start with '#'"_s});
        next_char += 2;
        return add_item({.kind = item_kind::boolean, .position = at, .is_true = is_true});
    }
    constexpr bool read_character_token()
    {
        auto at = position();
        next_char += 2;
        if (next_char == text_end)
            return fail({.position = at, .format = "a character has to follow this '#\\'"_s});
        u32 first_char = num_chars;
        do
        {
            if (is_control(*next_char))
                return fail({.position = position(), .format = "the control character %u has no meaning here"_s,
                             .number = u32(*next_char)});
            chars[num_chars++] = take_char();
        }
        while (next_char != text_end && !name_chars.is_delimiter[u8(*next_char)]);
        u32 size = num_chars - first_char;
        num_chars = first_char;
        if (char32_t character = parse_character({chars + first_char, size}); character != no_character)
            return add_item({.kind = item_kind::character, .position = at, .character = character});
        else if (is_space(chars[first_char]))
            return fail({.position = at, .format = "the white space after this '#\\' is the character, so a name can't follow it"_s});
        else
            return fail({.position = at, .format = "this is no character: #\\"_s, .token = {first_char, size}});
    }
    constexpr bool skip_block_comment()
    {
        auto at = position();
        next_char += 2;
        for (u32 depth = 1; depth;)
        {
            if (text_end - next_char < 2)
                return fail({.position = at, .format = "this '#|' is never closed"_s});
            char ch = take_char();
            if (ch == '#' && *next_char == '|' || ch == '|' && *next_char == '#')
            {
                depth = ch == '#' ? depth + 1 : depth - 1;
                next_char++;
            }
        }
        return true;
    }
    constexpr bool add_name(item_kind kind, text_position at, u32 first_char)
    {
        u32 num_symbols_before = symbols.num_symbols;
        u32 symbol_index = symbols.find_or_add({first_char, num_chars - first_char});
        if (symbols.num_symbols == num_symbols_before)
            num_chars = first_char;
        return add_item({.kind = kind, .position = at, .symbol_index = symbol_index});
    }
    constexpr bool read_variable()
    {
        auto at = position();
        next_char++;
        if (next_char == text_end || name_chars.is_delimiter[u8(*next_char)] || *next_char == '\'')
            return fail({.position = at, .format = "a variable's name has to follow the '$'"_s});
        else
            return read_name_or_number(at, item_kind::variable);
    }
    constexpr bool read_name_or_number(text_position at, item_kind kind_of_name)
    {
        u32 first_char = num_chars;
        bool is_variable = kind_of_name == item_kind::variable;
        bool is_escaped = false, has_leading_dot = *next_char == '.', has_trailing_dot = false;
        while (next_char != text_end && !name_chars.is_delimiter[u8(*next_char)])
            if (name_chars.is_name_char[u8(*next_char)])
            {
                while (next_char != text_end && name_chars.is_name_char[u8(*next_char)])
                    chars[num_chars++] = *next_char++;
                has_trailing_dot = next_char[-1] == '.';
            }
            else
            {
                is_escaped = true;
                has_trailing_dot = false;
                if (!(*next_char == '|' ? read_quoted_chars() : read_char(false)))
                    return false;
            }
        u32 size = num_chars - first_char;
        bool is_dot = has_leading_dot && size == 1;
        bool is_name = is_escaped || is_variable || !is_dot && !is_numeric_token(chars + first_char, size);
        if (is_name && !has_leading_dot && !has_trailing_dot)
            return add_name(kind_of_name, at, first_char);
        else
        {
            StringView token{chars + first_char, size};
            num_chars = first_char;
            if (is_name)
                return fail({.position = at, .format = "a name can't start or end with '.': "_s, .token = {first_char, size}});
            else if (is_dot)
                return add_dot(at);
            else if (auto number = parse_number(token); !number.error.isEmpty())
                return fail({.position = at, .format = number.error, .token = {first_char, size}});
            else
                return add_item({.kind = item_kind::number, .position = at, .number = number.value});
        }
    }
    constexpr bool read_token()
    {
        if (name_chars.is_name_or_number_start[u8(*next_char)])
            return read_name_or_number(position(), item_kind::symbol);
        else if (*next_char == '$')
            return read_variable();
        else if (is_opener(*next_char))
        {
            auto at = position();
            return open_list(at, take_char());
        }
        else if (is_abbreviation(*next_char))
            return open_abbreviation();
        else if (is_closer(*next_char))
            return close_list();
        else if (*next_char == '"')
            return read_string();
        else if (*next_char == '#')
        {
            char second_char = text_end - next_char > 1 ? next_char[1] : '\0';
            if (second_char == ';')
            {
                open_expression_comment();
                return true;
            }
            else
                return second_char == '|' ? skip_block_comment() : second_char == '\\' ? read_character_token() : read_boolean();
        }
        else
            return read_name_or_number(position(), item_kind::symbol);
    }
    constexpr bool read_all(item& top)
    {
        if (usize(text_end - next_char) > max_size)
            return fail({.position = position(),
                         .format = "there is room for %u characters, and the text is longer"_s, .number = max_size});
        for (skip_space_and_comments(); next_char != text_end; skip_space_and_comments())
        {
            if (!read_token())
                return false;
            if (num_open_lists_without_bracket)
                finish_lists_without_bracket();
        }
        if (innermost_open_list != no_list)
            return fail_unfinished_list();
        move_finished_items(top.list, 0);
        return true;
    }
};

// Returns a symbol's or a variable's name, a string's characters, or nothing for any other kind.
constexpr StringView text_of(const item& x, const symbol_names& names)
{
    if (x.has_name())
        return names.name(x.symbol_index);
    else if (x.kind == item_kind::string)
        return {names.chars.data() + x.char_range.first, x.char_range.size};
    else
        return {};
}
constexpr ArrayView<const item> items_of(const item& x, ArrayView<const item> items)
{
    if (x.kind == item_kind::list)
        return items.sliceSize(x.list.range.first, x.list.range.size);
    else
        return {};
}
// Copies the last num_items of items, and shifts the ranges of their lists and of top to match the copy.
constexpr void copy_used_items(ArrayView<const item> items, u32 num_items, item* copy, item& top)
{
    u32 num_unused_items = u32(items.size()) - num_items;
    top.list.range.first -= num_unused_items;
    for (u32 i = 0; i < num_items; i++)
    {
        copy[i] = items[num_unused_items + i];
        if (copy[i].kind == item_kind::list)
            copy[i].list.range.first -= num_unused_items;
    }
}

template<usize MaxItems, usize MaxChars, usize MaxSymbols> struct syntax_tree
{
    std::array<item, MaxItems> items{}; // The last num_items of them are used.
    std::array<char, MaxChars> chars{};
    std::array<index_range, MaxSymbols> symbol_ranges{};
    std::array<u32, MaxSymbols> sorted_symbols{};
    u32 num_items = 0, num_chars = 0, num_symbols = 0;
    item top;
    StringView file_name;
    reader_error error{};

    constexpr bool has_error() const { return !error.format.isEmpty(); }
    constexpr symbol_names symbols() const
    {
        return {{chars.data(), MaxChars}, {symbol_ranges.data(), num_symbols}, {sorted_symbols.data(), num_symbols}};
    }
    constexpr StringView text_of(const item& x) const { return lisp::text_of(x, symbols()); }
    constexpr ArrayView<const item> items_of(const item& list) const { return lisp::items_of(list, {items.data(), MaxItems}); }
};
// The tree keeps a view of file_name.
template<usize N> constexpr syntax_tree<max_items_in(N), max_chars_in(N), max_names_in(N)>
read_text(StringView text, StringView file_name = {}, u32 first_line = 1)
{
    syntax_tree<max_items_in(N), max_chars_in(N), max_names_in(N)> tree;
    tree.top.position = {first_line, 1};
    tree.file_name = file_name;
    reader r{.next_char = text.data(), .text_end = text.data() + text.size(), .items = tree.items.data(), .chars = tree.chars.data(),
             .symbols = {tree.chars.data(), tree.symbol_ranges.data(), tree.sorted_symbols.data()},
             .max_size = N, .error = tree.error, .line = first_line};
    if (r.read_all(tree.top))
    {
        tree.num_items = r.num_finished_items();
        tree.num_chars = r.num_chars;
        tree.num_symbols = r.symbols.num_symbols;
    }
    return tree;
}
template<usize N> consteval auto read_literal(const char (&text)[N], std::source_location call = std::source_location::current())
{
    if (text[N - 1])
        std::abort(); // the array has no terminating zero
    return read_text<N>({text, N - 1}, {call.file_name(), __builtin_strlen(call.file_name())}, call.line());
}

} // namespace floormat::lisp
