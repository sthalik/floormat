#include "lisp-helper.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include "compat/scratch-buffer.h"
#include "compat/strerror.hpp"
#include "lisp/decimal.hpp"
#include "loader/loader.hpp"
#include <fmt/format.h>

namespace floormat {

using lisp::item;
using lisp::item_kind;

lisp_file::lisp_file(StringView name, StringView text) noexcept(false) :
    name{name}, tree{lisp::read_text(text, name)}
{
    if (tree.has_error())
        fm_throw("{}", message_of(tree));
}

void lisp_file::verror_at(const item& x, fmt::string_view format, fmt::format_args args) const noexcept(false)
{
    fm_throw("{}:{}:{}: {}", name, x.position.line, x.position.column, fmt::vformat(format, args));
}

const item& lisp_file::only_item() const noexcept(false)
{
    const auto items = tree.items_of(tree.top);
    if (items.size() != 1)
        fm_throw("{}: expected one list in the file, found {} items", name, items.size());
    return items.front();
}

ArrayView<const item> lisp_file::items_of(const item& list) const noexcept(false)
{
    if (list.kind != item_kind::list || list.is_dotted_list())
        error_at(list, "expected a list");
    return tree.items_of(list);
}

StringView lisp_file::symbol_name_of(const item& symbol) const noexcept(false)
{
    if (symbol.kind != item_kind::symbol)
        error_at(symbol, "expected a name");
    return tree.text_of(symbol);
}

StringView lisp_file::string_of(const item& string) const noexcept(false)
{
    if (string.kind != item_kind::string)
        error_at(string, "expected a string");
    return tree.text_of(string);
}

i64 lisp_file::integer_of(const item& number, i64 min, i64 max) const noexcept(false)
{
    const auto value = number.number;
    if (number.kind != item_kind::number || value.fraction || value.whole < min || value.whole > max)
        error_at(number, "expected an integer from {} to {}", min, max);
    return value.whole;
}

float lisp_file::float_of(const item& number) const noexcept(false)
{
    if (number.kind != item_kind::number)
        error_at(number, "expected a number");
    return lisp::float_of(number.number);
}

bool lisp_file::boolean_of(const item& boolean) const noexcept(false)
{
    if (boolean.kind != item_kind::boolean)
        error_at(boolean, "expected #t or #f");
    return boolean.is_true;
}

lisp_file lisp_helper::read_file(StringView pathname) noexcept(false)
{
    fm_assert(!loader_::maybe_init_system());
    ScratchBuffer<char> buffer;
    if (!Path::read(buffer, pathname))
    {
        char errbuf[128];
        fm_throw("can't read file '{}': {}", pathname, get_error_string(errbuf));
    }
    return {pathname, {buffer.data(), buffer.size()}};
}

void lisp_helper::write_file(const lisp::writer& writer, StringView pathname) noexcept(false)
{
    if (!Path::write(pathname, writer.text()))
    {
        char errbuf[128];
        fm_throw("can't write file '{}': {}", pathname, get_error_string(errbuf));
    }
}

} // namespace floormat
