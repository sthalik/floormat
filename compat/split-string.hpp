#pragma once
#include <cr/StringView.h>
#include <cr/ArrayView.h>
#include <initializer_list>

// A braced delimiter list outlives the call only under P2718R0, which extends every temporary
// in a range-initializer to the end of the loop. GCC 15, Clang 19, MSVC 19.51.
#if __cpp_range_based_for < 202211L
#error "split_string_on_any_substring() needs P2718R0 range-for temporary lifetime extension"
#endif

namespace floormat {
enum class split_mode : u8
{
    character,      // delims
    any_character,  // any one char of delims
    substring,      // delims as a whole
    any_substring,  // any one entry of delims, as a whole
};
} // namespace floormat

namespace floormat::detail::split_string {
template<split_mode Mode> struct split_delimiter;
template<> struct split_delimiter<split_mode::character> { using type = char; };
template<> struct split_delimiter<split_mode::any_character> { using type = StringView; };
template<> struct split_delimiter<split_mode::substring> { using type = StringView; };
template<> struct split_delimiter<split_mode::any_substring> { using type = ArrayView<const StringView>; };
} // namespace floormat::detail::split_string

namespace floormat {

template<split_mode Mode, bool KeepEmpty>
struct split_string_view
{
    class iterator;

    StringView str;
    detail::split_string::split_delimiter<Mode>::type delims = {};

    iterator begin() const noexcept;
    iterator end() const noexcept;
};

template<split_mode Mode, bool KeepEmpty>
class split_string_view<Mode, KeepEmpty>::iterator
{
    StringView _rest, _cur;
    detail::split_string::split_delimiter<Mode>::type _delims = {};

    friend struct split_string_view;
    explicit iterator(const split_string_view& range) noexcept;
    void scan() noexcept;

public:
    using value_type = StringView;
    using difference_type = isize;

    iterator() noexcept;
    StringView operator*() const noexcept;
    iterator& operator++() noexcept;
    iterator operator++(int) noexcept;
    // Equality means position, and only iterators from the same split_view are comparable.
    bool operator==(const iterator& other) const noexcept;
};

split_string_view<split_mode::character, true> split_string(StringView str, char delim) noexcept;
split_string_view<split_mode::character, false> split_string_without_empty_parts(StringView str, char delim) noexcept;
split_string_view<split_mode::any_character, true> split_string_on_any(StringView str, StringView delims) noexcept;
split_string_view<split_mode::any_character, false> split_string_on_any_without_empty_parts(StringView str, StringView delims) noexcept;
split_string_view<split_mode::substring, true> split_string_on_substring(StringView str, StringView delim) noexcept;
split_string_view<split_mode::substring, false> split_string_on_substring_without_empty_parts(StringView str, StringView delim) noexcept;
// Leftmost match wins, longest on a tie, so {"\n", "\r\n"} behaves the same either way round.
split_string_view<split_mode::any_substring, true> split_string_on_any_substring(StringView str, ArrayView<const StringView> delims) noexcept;
split_string_view<split_mode::any_substring, false> split_string_on_any_substring_without_empty_parts(StringView str, ArrayView<const StringView> delims) noexcept;
// The braced list dies at the end of the full expression, so the result can be iterated or
// copied out there and not stored. Take the ArrayView overload for anything longer-lived.
split_string_view<split_mode::any_substring, true> split_string_on_any_substring(StringView str, std::initializer_list<StringView> delims) noexcept;
split_string_view<split_mode::any_substring, false> split_string_on_any_substring_without_empty_parts(StringView str, std::initializer_list<StringView> delims) noexcept;

} // namespace floormat
