#include "lisp-plist.hpp"
#include <bit>

namespace floormat {

using lisp::item;

lisp_plist_reader::lisp_plist_reader(const lisp_file& file, const item& list) noexcept(false) :
    _file{file}, _list{list}, _items{file.items_of(list)}
{
    for (u32 i = 0; i < _items.size(); i += 2)
    {
        const item& key = _items[i];
        if (key.kind != lisp::item_kind::symbol || !file.tree.text_of(key).hasPrefix(':'))
            file.error_at(key, "expected a :key");
        if (i + 1 == _items.size())
            file.error_at(key, "{} has no value", file.tree.text_of(key));
    }
    if (_items.size() / 2 > sizeof _keys_read * 8)
        file.error_at(list, "the list has too many keys");
}

const item* lisp_plist_reader::find_value(StringView key) noexcept(false)
{
    const item* value = nullptr;
    for (u32 i = 0; i < _items.size(); i += 2)
        if (_file.tree.text_of(_items[i]).exceptPrefix(1) == key)
        {
            if (value)
                _file.error_at(_items[i], "duplicate key :{}", key);
            value = &_items[i+1];
            _keys_read |= u64{1} << i/2;
        }
    return value;
}

void lisp_plist_reader::check_unknown_keys() const noexcept(false)
{
    if (u32 i = 2 * (u32)std::countr_one(_keys_read); i < _items.size())
        _file.error_at(_items[i], "unexpected key {}", _file.tree.text_of(_items[i]));
}

lisp_plist_writer::lisp_plist_writer(lisp::writer& writer) : _writer{writer} {}

void read_value(const lisp_file& file, const item& x, bool& value) noexcept(false) { value = file.boolean_of(x); }
void read_value(const lisp_file& file, const item& x, float& value) noexcept(false) { value = file.float_of(x); }
void read_value(const lisp_file& file, const item& x, String& value) noexcept(false) { value = file.string_of(x); }

void write_value(lisp::writer& writer, bool value) { writer.write_boolean(value); }
void write_value(lisp::writer& writer, float value) { writer.write_float(value); }
void write_value(lisp::writer& writer, const String& value) { writer.write_string(value); }

} // namespace floormat
