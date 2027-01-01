#pragma once
#include "compat/all-of.hpp"
#include <compare>
#include <cstdlib>
#include <cr/StringView.h>

namespace floormat::lisp {

// Returns numerator / denominator in units of 2^-32, rounded to nearest and ties up, so it can return 2^32.
// numerator must be below denominator.
constexpr u64 binary_fraction(u64 numerator, u64 denominator)
{
    if (denominator <= u64{1} << 32)
        return ((numerator << 32) + denominator / 2) / denominator;
    else
    {
        u64 bits = 0;
        for (int i = 0; i < 32; i++)
        {
            bool is_half_or_more = numerator >= denominator - numerator;
            numerator = is_half_or_more ? numerator - (denominator - numerator) : numerator * 2;
            bits = bits * 2 + is_half_or_more;
        }
        return bits + (numerator >= denominator - numerator);
    }
}

// The value is whole + fraction / 2^32, so -0.5 is {-1, 0x80000000}.
struct fixed_point
{
    i32 whole = 0;
    u32 fraction = 0;

    static constexpr bool is_in_range(u64 magnitude, bool is_negative) { return magnitude <= (u64{1} << 63) - !is_negative; }
    static constexpr fixed_point from_bits(u64 bits) { return {i32(u32(bits >> 32)), u32(bits)}; }
    static constexpr fixed_point from_magnitude(u64 magnitude, bool is_negative)
    {
        if (!is_in_range(magnitude, is_negative))
            std::abort();
        return from_bits(is_negative ? -magnitude : magnitude);
    }
    constexpr u64 bits() const { return u64{u32(whole)} << 32 | fraction; }
    constexpr bool is_negative() const { return whole < 0; }
    constexpr u64 magnitude() const { return is_negative() ? -bits() : bits(); }
    constexpr explicit operator double() const { return whole + fraction * 0x1p-32; }

    friend constexpr auto operator<=>(const fixed_point&, const fixed_point&) = default;
    friend constexpr fixed_point operator+(fixed_point a, fixed_point b)
    {
        auto sum = from_bits(a.bits() + b.bits());
        if ((sum < a) != b.is_negative())
            std::abort();
        return sum;
    }
    friend constexpr fixed_point operator-(fixed_point a, fixed_point b)
    {
        auto difference = from_bits(a.bits() - b.bits());
        if ((difference < a) != (b > fixed_point{}))
            std::abort();
        return difference;
    }
    friend constexpr fixed_point operator-(fixed_point a) { return fixed_point{} - a; }
    friend constexpr fixed_point operator*(fixed_point a, fixed_point b)
    {
        u64 x = a.magnitude(), y = b.magnitude();
        u64 x_whole = x >> 32, x_fraction = u32(x), y_whole = y >> 32, y_fraction = u32(y);
        u64 low = x_fraction * y_fraction + (u64{1} << 31);
        u64 middle = x_whole * y_fraction + x_fraction * y_whole + (low >> 32);
        u64 whole = x_whole * y_whole + (middle >> 32);
        if (whole >> 32)
            std::abort();
        return from_magnitude(whole << 32 | u32(middle), a.is_negative() != b.is_negative());
    }
    friend constexpr fixed_point operator/(fixed_point a, fixed_point b)
    {
        u64 x = a.magnitude(), y = b.magnitude();
        if (!y || x / y > u64{1} << 31)
            std::abort();
        return from_magnitude((x / y << 32) + binary_fraction(x % y, y), a.is_negative() != b.is_negative());
    }
};

struct parsed_number
{
    fixed_point value{};
    StringView error{};
};

constexpr bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }
constexpr bool is_sign(char ch) { return ch == '-' || ch == '+'; }
constexpr bool has_sign(StringView token) { return !token.isEmpty() && is_sign(token[0]); }
constexpr bool has_number_prefix(const char* chars, u32 size)
{
    u32 i = size && is_sign(chars[0]);
    i += i < size && chars[i] == '.';
    return i < size && chars[i] >= '0' && chars[i] <= '9';
}
// Returns the index of the first ch at or after from, or s.size() when there is none.
constexpr u32 find_char(StringView s, char ch, u32 from)
{
    const char* chars = s.data();
    u32 size = u32(s.size());
    while (from < size && chars[from] != ch)
        from++;
    return from;
}
constexpr u32 find_non_digit(const char* chars, u32 size, u32 from)
{
    while (from < size && is_digit(chars[from]))
        from++;
    return from;
}
// Returns true when a token is written as a number. 1/2 and 1e5 are too, though parse_number() rejects them.
constexpr bool is_numeric_token(const char* chars, u32 size)
{
    if (!has_number_prefix(chars, size))
        return false;
    u32 i = find_non_digit(chars, size, is_sign(chars[0]));
    bool is_ratio = i < size && chars[i] == '/';
    if (i < size && chars[i] == '.')
        i = find_non_digit(chars, size, i + 1);
    bool has_exponent = i < size && (chars[i] == 'e' || chars[i] == 'E');
    if (has_exponent && i + 1 < size && is_sign(chars[i + 1]))
        i++;
    if (is_ratio || has_exponent)
        return i + 1 < size && find_non_digit(chars, size, i + 1) == size;
    else
        return i == size;
}
constexpr parsed_number parse_number(StringView token)
{
    u32 sign_length = has_sign(token), point = find_char(token, '.', sign_length);
    bool is_negative = sign_length && token[0] == '-', has_point = point < token.size();
    auto whole_digits = token.slice(sign_length, point), fraction_digits = token.exceptPrefix(point + has_point);
    if (whole_digits.isEmpty() && !has_point || has_point && fraction_digits.isEmpty() || !all_of(whole_digits, is_digit)
        || !all_of(fraction_digits, is_digit))
        return {.error = "this is no number: "_s};
    if (fraction_digits.size() > 19)
        return {.error = "more than 19 digits after the point: "_s};
    u64 whole = 0, digits = 0, power_of_ten = 1;
    for (char ch : whole_digits)
        if (whole <= u64{1} << 31)
            whole = whole * 10 + u64(ch - '0');
    for (char ch : fraction_digits)
    {
        digits = digits * 10 + u64(ch - '0');
        power_of_ten *= 10;
    }
    if (whole > u64{1} << 31)
        return {.error = "this number is out of range: "_s};
    u64 magnitude = (whole << 32) + (digits ? binary_fraction(digits, power_of_ten) : 0);
    if (!fixed_point::is_in_range(magnitude, is_negative))
        return {.error = "this number is out of range: "_s};
    else
        return {.value = fixed_point::from_magnitude(magnitude, is_negative)};
}

} // namespace floormat::lisp
