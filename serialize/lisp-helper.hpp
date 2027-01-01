#pragma once
#include "lisp/writer.hpp"
#include "compat/exception.hpp"
#include <cr/String.h>

namespace floormat {

struct lisp_file
{
    String name;
    lisp::heap_syntax_tree tree;

    // Throws when the text has a syntax error.
    lisp_file(StringView name, StringView text) noexcept(false);

    // Each of these throws when the file or the item holds something else.
    const lisp::item& only_item() const noexcept(false);
    ArrayView<const lisp::item> items_of(const lisp::item& list) const noexcept(false);
    StringView symbol_name_of(const lisp::item& symbol) const noexcept(false);
    StringView string_of(const lisp::item& string) const noexcept(false);
    i64 integer_of(const lisp::item& number, i64 min, i64 max) const noexcept(false);
    float float_of(const lisp::item& number) const noexcept(false);
    bool boolean_of(const lisp::item& boolean) const noexcept(false);

    template<typename... Ts>
    [[noreturn]] void error_at(const lisp::item& x, fmt::format_string<Ts...> format, Ts&&... args) const noexcept(false);

private:
    [[noreturn]] void verror_at(const lisp::item& x, fmt::string_view format, fmt::format_args args) const noexcept(false);
};

struct lisp_helper final
{
    template<typename T> static T from_lisp(const lisp_file& file) noexcept(false);
    template<typename T> static T from_lisp(StringView pathname) noexcept(false);
    template<typename T> static void to_lisp(const T& self, StringView pathname) noexcept(false);
    static lisp_file read_file(StringView pathname) noexcept(false);
    static void write_file(const lisp::writer& writer, StringView pathname) noexcept(false);
};

template<typename... Ts>
void lisp_file::error_at(const lisp::item& x, fmt::format_string<Ts...> format, Ts&&... args) const noexcept(false)
{
    verror_at(x, format.get(), fmt::vargs<Ts...>{{args...}});
}

template<typename T> T lisp_helper::from_lisp(const lisp_file& file) noexcept(false)
{
    T value;
    read_value(file, file.only_item(), value);
    return value;
}

template<typename T> T lisp_helper::from_lisp(StringView pathname) noexcept(false)
{
    return from_lisp<T>(read_file(pathname));
}

template<typename T> void lisp_helper::to_lisp(const T& self, StringView pathname) noexcept(false)
{
    lisp::writer writer;
    write_value(writer, self);
    write_file(writer, pathname);
}

} // namespace floormat
