#pragma once
#include "lisp-helper.hpp"
#include <concepts>
#include <limits>
#include <type_traits>
#include <cr/Array.h>
#include <mg/Vector.h>

namespace floormat {

// A struct lists its fields once, in visit_fields(x, f), which calls f.required_field() or f.optional_field()
// for each. To read, f is a lisp_plist_reader. To write, it is a lisp_plist_writer and x is const.
template<typename T, typename U> concept maybe_const = std::is_same_v<std::remove_const_t<T>, U>;

class lisp_plist_reader
{
    const lisp_file& _file;
    const lisp::item& _list;
    ArrayView<const lisp::item> _items;
    u64 _keys_read = 0;

    const lisp::item* find_value(StringView key) noexcept(false);

public:
    lisp_plist_reader(const lisp_file& file, const lisp::item& list) noexcept(false);

    // Throws when the key is missing, or its string or array is empty.
    template<typename T> void required_field(StringView key, T& value) noexcept(false);
    // Without the key, value keeps what it holds.
    template<typename T> void optional_field(StringView key, T& value) noexcept(false);
    template<typename T>
    void optional_field(StringView key, T& value, const std::type_identity_t<T>& default_value) noexcept(false);
    // Call this after the last field, or a misspelled key goes unnoticed.
    void check_unknown_keys() const noexcept(false);
};

class lisp_plist_writer
{
    lisp::writer& _writer;

public:
    explicit lisp_plist_writer(lisp::writer& writer);

    template<typename T> void required_field(StringView key, const T& value);
    // Writes nothing for an empty string or array, a zero or the default.
    template<typename T> void optional_field(StringView key, const T& value);
    template<typename T>
    void optional_field(StringView key, const T& value, const std::type_identity_t<T>& default_value);
};

template<typename T> concept has_visit_fields = requires(T& x, lisp_plist_reader& f) { visit_fields(x, f); };

void read_value(const lisp_file& file, const lisp::item& x, bool& value) noexcept(false);
void read_value(const lisp_file& file, const lisp::item& x, float& value) noexcept(false);
void read_value(const lisp_file& file, const lisp::item& x, String& value) noexcept(false);
template<std::integral T> void read_value(const lisp_file& file, const lisp::item& x, T& value) noexcept(false);
template<usize N, typename T>
void read_value(const lisp_file& file, const lisp::item& x, Math::Vector<N, T>& value) noexcept(false);
template<typename T> void read_value(const lisp_file& file, const lisp::item& x, Array<T>& array) noexcept(false);
template<has_visit_fields T> void read_value(const lisp_file& file, const lisp::item& x, T& value) noexcept(false);

void write_value(lisp::writer& writer, bool value);
void write_value(lisp::writer& writer, float value);
void write_value(lisp::writer& writer, const String& value);
template<std::integral T> void write_value(lisp::writer& writer, T value);
template<usize N, typename T> void write_value(lisp::writer& writer, const Math::Vector<N, T>& value);
template<typename T> void write_value(lisp::writer& writer, const ArrayView<const T>& array);
template<typename T> void write_value(lisp::writer& writer, const Array<T>& array);
template<has_visit_fields T> void write_value(lisp::writer& writer, const T& value);

template<std::integral T> void read_value(const lisp_file& file, const lisp::item& x, T& value) noexcept(false)
{
    value = (T)file.integer_of(x, std::numeric_limits<T>::min(), std::numeric_limits<T>::max());
}

template<usize N, typename T>
void read_value(const lisp_file& file, const lisp::item& x, Math::Vector<N, T>& value) noexcept(false)
{
    const auto items = file.items_of(x);
    if (items.size() != N)
        file.error_at(x, "expected a list of {} numbers, found {} items", N, items.size());
    for (u32 i = 0; i < N; i++)
        read_value(file, items[i], value[i]);
}

template<typename T> void read_value(const lisp_file& file, const lisp::item& x, Array<T>& array) noexcept(false)
{
    const auto items = file.items_of(x);
    array = Array<T>{ValueInit, items.size()};
    for (u32 i = 0; i < items.size(); i++)
        read_value(file, items[i], array[i]);
}

template<has_visit_fields T> void read_value(const lisp_file& file, const lisp::item& x, T& value) noexcept(false)
{
    lisp_plist_reader plist{file, x};
    visit_fields(value, plist);
    plist.check_unknown_keys();
}

template<std::integral T> void write_value(lisp::writer& writer, T value) { writer.write_integer(value); }

template<usize N, typename T> void write_value(lisp::writer& writer, const Math::Vector<N, T>& value)
{
    writer.begin_list();
    for (u32 i = 0; i < N; i++)
        write_value(writer, value[i]);
    writer.end_list();
}

template<typename T> void write_value(lisp::writer& writer, const ArrayView<const T>& array)
{
    writer.begin_list();
    for (const T& value : array)
        write_value(writer, value);
    writer.end_list();
}

template<typename T> void write_value(lisp::writer& writer, const Array<T>& array)
{
    write_value(writer, ArrayView<const T>{array});
}

template<has_visit_fields T> void write_value(lisp::writer& writer, const T& value)
{
    writer.begin_list();
    lisp_plist_writer plist{writer};
    visit_fields(value, plist);
    writer.end_list();
}

template<typename T> void lisp_plist_reader::required_field(StringView key, T& value) noexcept(false)
{
    const lisp::item* x = find_value(key);
    if (!x)
        _file.error_at(_list, "missing key :{}", key);
    read_value(_file, *x, value);
    if constexpr (requires { value.isEmpty(); })
        if (value.isEmpty())
            _file.error_at(*x, ":{} can't be empty", key);
}

template<typename T> void lisp_plist_reader::optional_field(StringView key, T& value) noexcept(false)
{
    if (const lisp::item* x = find_value(key))
        read_value(_file, *x, value);
}

template<typename T>
void lisp_plist_reader::optional_field(StringView key, T& value, const std::type_identity_t<T>&) noexcept(false)
{
    optional_field(key, value);
}

template<typename T> void lisp_plist_writer::required_field(StringView key, const T& value)
{
    _writer.write_keyword(key);
    write_value(_writer, value);
}

template<typename T> void lisp_plist_writer::optional_field(StringView key, const T& value)
{
    if constexpr (requires { value.isEmpty(); })
    {
        if (!value.isEmpty())
            required_field(key, value);
    }
    else
        optional_field(key, value, T{});
}

template<typename T>
void lisp_plist_writer::optional_field(StringView key, const T& value, const std::type_identity_t<T>& default_value)
{
    if (value != default_value)
        required_field(key, value);
}

} // namespace floormat
