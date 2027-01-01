#pragma once
#include "reader.hpp"
#include "compat/heap-array.inl"

namespace floormat::lisp {

struct error_message
{
    HeapArray<char[]> chars;

    // static_assert takes any object with data() and size() as its message.
    constexpr const char* data() const { return chars.get(); }
    constexpr usize size() const { return chars.size(); }
    constexpr operator StringView() const { return {data(), size()}; }
};

struct message_writer
{
    char* chars; // null when only the size is wanted
    usize size = 0;

    constexpr void add(char ch)
    {
        if (chars)
            chars[size] = ch;
        size++;
    }
    constexpr void add(StringView s)
    {
        for (char ch : s)
            add(ch);
    }
    constexpr void add(u32 n)
    {
        if (n >= 10)
            add(n / 10);
        add(char('0' + n % 10));
    }
    constexpr void add(text_position at)
    {
        add(at.line);
        add(':');
        add(at.column);
    }
    constexpr void add_location(StringView file_name, text_position at)
    {
        if (!file_name.isEmpty())
        {
            add(file_name);
            add(':');
        }
        add(at);
        add(": "_s);
    }
    constexpr void add_message(const reader_error& error, StringView file_name, const char* tree_chars)
    {
        add_location(file_name, error.position);
        u32 num_chars_added = 0;
        for (const char* ch = error.format.begin(); ch != error.format.end(); ch++)
            if (*ch != '%')
                add(*ch);
            else if (*++ch == 'c')
                add(error.chars[num_chars_added++]);
            else if (*ch == 'u')
                add(error.number);
            else
                add(error.opener_position);
        add(StringView{tree_chars + error.token.first, error.token.size});
    }
};

// Calls add_text(message_writer&) twice, first to count the characters.
constexpr error_message make_message(auto&& add_text)
{
    message_writer counted{};
    add_text(counted);
    error_message message{HeapArray<char[]>{DefaultInit, counted.size}};
    message_writer written{message.chars.get()};
    add_text(written);
    return message;
}
constexpr error_message message_of(const reader_error& error, StringView file_name, const char* tree_chars)
{
    return make_message([&](message_writer& writer) { writer.add_message(error, file_name, tree_chars); });
}
constexpr error_message message_of(const auto& tree) { return message_of(tree.error, tree.file_name, tree.chars.data()); }

} // namespace floormat::lisp
