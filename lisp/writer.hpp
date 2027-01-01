#pragma once
#include "heap-tree.hpp"
#include <cr/Array.h>
#include <cr/String.h>

namespace floormat::lisp {

struct decimal;

// Positions in the text written on one line. Columns count UTF-8 characters, and the other positions count bytes.
struct written_item
{
    u32 first_char = 0, end_char = 0, first_column = 0, end_column = 0;
    u32 end_item = 0; // one past the last item inside this one
    item_kind kind = item_kind::list;
    bool is_plist = false; // true when the list's first item is a keyword
    bool has_list = false; // true when an item of this list is a list
    bool has_plist = false; // true when a plist is inside this list, at any depth
};

// Writes text that read_text() reads as the same items.
class writer
{
    Array<char> _chars;
    Array<written_item> _items;
    Array<u32> _open_lists;
    u32 _column = 0;

    void add_chars(StringView s);
    void add_quoted_chars(char quote, StringView s);
    void add_name(StringView name, bool needs_quotes);
    void add_keyword(StringView name);
    void add_decimal(const decimal& x);
    void begin_item(item_kind kind);
    void end_item();

public:
    static constexpr u32 default_right_margin = 100;

    writer();
    writer(writer&&) noexcept;
    writer& operator=(writer&&) noexcept;
    ~writer();

    void begin_list(char opener = '(');
    void end_list();
    void write_symbol(StringView name);
    void write_keyword(StringView name); // without the ':', and with dashes for underscores
    void write_variable(StringView name); // without the '$'
    void write_string(StringView s);
    void write_integer(i64 x);
    void write_number(fixed_point x);
    void write_float(float x);
    void write_boolean(bool x);
    void write_character(char32_t x);
    void write_tree(const heap_syntax_tree& tree);

    // A list stays on one line when it fits there and holds no plist, so adding a plist to a list moves no others.
    String text(u32 right_margin = default_right_margin) const;
};

} // namespace floormat::lisp
