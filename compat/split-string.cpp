#include "split-string.hpp"
#include "assert.hpp"
#include "inplace-array.hpp"
#include <cr/ArrayView.h>

namespace floormat {

namespace {

template<split_mode Mode> StringView find_delimiter(StringView rest, typename detail::split_string::split_delimiter<Mode>::type delims) noexcept;

template<> StringView find_delimiter<split_mode::character>(StringView rest, char delim) noexcept
{
    return rest.find(delim);
}

template<> StringView find_delimiter<split_mode::any_character>(StringView rest, StringView delims) noexcept
{
    return rest.findAny(delims, 1);
}

template<> StringView find_delimiter<split_mode::substring>(StringView rest, StringView delim) noexcept
{
    // stringFindString() reports an empty needle as a match at every position. Treat it as no delimiter at
    // all, like the empty character set, which also keeps a zero-size result unambiguously "not found".
    if (delim.isEmpty())
        return StringView{rest.end(), 0};
    else
        return rest.find(delim);
}

template<> StringView find_delimiter<split_mode::any_substring>(StringView rest, ArrayView<const StringView> delims) noexcept
{
    StringView best{rest.end(), 0};
    for (StringView needle : delims)
    {
        const auto found = find_delimiter<split_mode::substring>(rest, needle);
        if (found.isEmpty())
            continue;
        // Longest on a tie, so a list containing both "\n" and "\r\n" consumes "\r\n" whole.
        if (found.data() < best.data() || (found.data() == best.data() && found.size() > best.size()))
            best = found;
    }
    return best;
}

} // namespace

template<split_mode Mode, bool KeepEmpty>
split_string_view<Mode, KeepEmpty>::iterator::iterator() noexcept = default;

template<split_mode Mode, bool KeepEmpty>
StringView split_string_view<Mode, KeepEmpty>::iterator::operator*() const noexcept { return _cur; }

template<split_mode Mode, bool KeepEmpty>
auto split_string_view<Mode, KeepEmpty>::iterator::operator++() noexcept -> iterator& { scan(); return *this; }

template<split_mode Mode, bool KeepEmpty>
auto split_string_view<Mode, KeepEmpty>::iterator::operator++(int) noexcept -> iterator { auto ret = *this; scan(); return ret; }

template<split_mode Mode, bool KeepEmpty>
bool split_string_view<Mode, KeepEmpty>::iterator::operator==(const iterator& other) const noexcept
{ return _cur.data() == other._cur.data(); }

template<split_mode Mode, bool KeepEmpty>
auto split_string_view<Mode, KeepEmpty>::begin() const noexcept -> iterator { return iterator{*this}; }

template<split_mode Mode, bool KeepEmpty>
auto split_string_view<Mode, KeepEmpty>::end() const noexcept -> iterator { return {}; }

template<split_mode Mode, bool KeepEmpty>
split_string_view<Mode, KeepEmpty>::iterator::iterator(const split_string_view& range) noexcept:
    _rest{range.str}, _delims{range.delims}
{
    // Corrade's split() yields nothing for an empty input rather than one empty token.
    if (!range.str.isEmpty())
        scan();
}

template<split_mode Mode, bool KeepEmpty>
void split_string_view<Mode, KeepEmpty>::iterator::scan() noexcept
{
    do
    {
        if (!_rest.data())
        {
            _cur = {};
            return;
        }
        const auto delim = find_delimiter<Mode>(_rest, _delims);
        _cur = _rest.prefix(delim.data());
        // Null _rest means exhausted, zero-size _rest with non-null data means a trailing
        // empty token is still owed. "a," yields two parts, so emptiness can't end the scan.
        _rest = delim.isEmpty() ? StringView{} : _rest.suffix(delim.end());
    }
    while (!KeepEmpty && _cur.isEmpty());
}

template struct split_string_view<split_mode::character, true>;
template struct split_string_view<split_mode::character, false>;
template struct split_string_view<split_mode::any_character, true>;
template struct split_string_view<split_mode::any_character, false>;
template struct split_string_view<split_mode::substring, true>;
template struct split_string_view<split_mode::substring, false>;
template struct split_string_view<split_mode::any_substring, true>;
template struct split_string_view<split_mode::any_substring, false>;

split_string_view<split_mode::character, true> split_string(StringView str, char delim) noexcept
{ return { .str = str, .delims = delim }; }

split_string_view<split_mode::character, false> split_string_without_empty_parts(StringView str, char delim) noexcept
{ return { .str = str, .delims = delim }; }

split_string_view<split_mode::any_character, true> split_string_on_any(StringView str, StringView delims) noexcept
{ return { .str = str, .delims = delims }; }

split_string_view<split_mode::any_character, false> split_string_on_any_without_empty_parts(StringView str, StringView delims) noexcept
{ return { .str = str, .delims = delims }; }

split_string_view<split_mode::substring, true> split_string_on_substring(StringView str, StringView delim) noexcept
{ return { .str = str, .delims = delim }; }

split_string_view<split_mode::substring, false> split_string_on_substring_without_empty_parts(StringView str, StringView delim) noexcept
{ return { .str = str, .delims = delim }; }

split_string_view<split_mode::any_substring, true> split_string_on_any_substring(StringView str, ArrayView<const StringView> delims) noexcept
{ return { .str = str, .delims = delims }; }

split_string_view<split_mode::any_substring, false> split_string_on_any_substring_without_empty_parts(StringView str, ArrayView<const StringView> delims) noexcept
{ return { .str = str, .delims = delims }; }

split_string_view<split_mode::any_substring, true> split_string_on_any_substring(StringView str, std::initializer_list<StringView> delims) noexcept
{ return split_string_on_any_substring(str, ArrayView<const StringView>{delims.begin(), delims.size()}); }

split_string_view<split_mode::any_substring, false> split_string_on_any_substring_without_empty_parts(StringView str, std::initializer_list<StringView> delims) noexcept
{ return split_string_on_any_substring_without_empty_parts(str, ArrayView<const StringView>{delims.begin(), delims.size()}); }

} // namespace floormat
