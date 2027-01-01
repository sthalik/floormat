#pragma once
#include <array>
#include <bit>
#include <cstdlib>
#include <cr/StringView.h>

namespace floormat::lisp {

constexpr inline char32_t no_character = ~char32_t{0};

// "Scalar value" is Unicode's term for a code point that is no surrogate.
constexpr bool is_unicode_scalar_value(char32_t code_point)
{
    return code_point <= 0x10ffff && code_point >> 11 != 0xd800 >> 11;
}

// Returns no_character when s is anything but the UTF-8 form of one character.
constexpr char32_t decode_utf8_character(StringView s)
{
    if (s.isEmpty())
        return no_character;
    u32 num_leading_ones = u32(std::countl_one(u8(s[0]))), size = num_leading_ones ? num_leading_ones : 1;
    if (num_leading_ones == 1 || size > 4 || s.size() != size)
        return no_character;
    char32_t character = u8(s[0]) & 0x7f >> num_leading_ones;
    for (u32 i = 1; i < size; i++)
        if (u32 byte = u8(s[i]); byte >> 6 == 0b10)
            character = character << 6 | (byte & 0x3f);
        else
            return no_character;
    // UTF-8 forbids using more bytes than a character needs.
    constexpr char32_t smallest_of_size[] = {0, 0x80, 0x800, 0x10000};
    if (character < smallest_of_size[size - 1] || !is_unicode_scalar_value(character))
        return no_character;
    else
        return character;
}

struct utf8_character
{
    std::array<char, 4> bytes;
    u8 size;
    constexpr StringView view() const { return {bytes.data(), size}; }
};
// Aborts unless is_unicode_scalar_value(character), which holds for every character that the reader returns.
constexpr utf8_character encode_utf8_character(char32_t character)
{
    if (!is_unicode_scalar_value(character))
        std::abort();
    constexpr u32 first_byte_marks[] = {0, 0xc0, 0xe0, 0xf0};
    u32 num_later_bytes = character < 0x80 ? 0 : character < 0x800 ? 1 : character < 0x10000 ? 2 : 3;
    utf8_character ret{.bytes = {}, .size = u8(num_later_bytes + 1)};
    ret.bytes[0] = char(first_byte_marks[num_later_bytes] | character >> 6 * num_later_bytes);
    for (u32 i = 1; i <= num_later_bytes; i++)
        ret.bytes[i] = char(0x80 | (character >> 6 * (num_later_bytes - i) & 0x3f));
    return ret;
}

struct named_character
{
    StringView name;
    char32_t character;
};
// The names of R7RS, then what R6RS and Common Lisp add. Code that prints a character takes its first name.
constexpr inline named_character named_characters[]{
    {"alarm"_s, U'\a'}, {"backspace"_s, U'\b'}, {"delete"_s, U'\x7f'}, {"escape"_s, U'\x1b'}, {"newline"_s, U'\n'},
    {"null"_s, U'\0'}, {"return"_s, U'\r'}, {"space"_s, U' '}, {"tab"_s, U'\t'},
    {"esc"_s, U'\x1b'}, {"linefeed"_s, U'\n'}, {"nul"_s, U'\0'}, {"page"_s, U'\f'}, {"rubout"_s, U'\x7f'}, {"vtab"_s, U'\v'},
};

// Returns true when s is the name, with its ASCII letters in any case. name has no capitals.
constexpr bool is_same_ignoring_case(StringView s, StringView name)
{
    if (s.size() != name.size())
        return false;
    for (usize i = 0; i < s.size(); i++)
        if (char ch = s[i]; (ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch) != name[i])
            return false;
    return true;
}

// Returns no_character when digits is anything but the hexadecimal code of a character.
constexpr char32_t parse_hex_code(StringView digits)
{
    char32_t character = 0;
    for (char ch : digits)
    {
        u32 digit = ch >= '0' && ch <= '9' ? u32(ch - '0') : ch >= 'a' && ch <= 'f' ? u32(ch - 'a') + 10
                    : ch >= 'A' && ch <= 'F' ? u32(ch - 'A') + 10 : 16;
        character = character << 4 | digit;
        if (digit > 15 || character > 0x10ffff)
            return no_character;
    }
    return !digits.isEmpty() && is_unicode_scalar_value(character) ? character : no_character;
}

// token is what follows the #\: one character, the name of one, or an x and its hexadecimal code.
constexpr char32_t parse_character(StringView token)
{
    if (token.size() > 1 && token[0] == 'x')
        return parse_hex_code(token.exceptPrefix(1));
    for (auto [name, character] : named_characters)
        if (is_same_ignoring_case(token, name))
            return character;
    return decode_utf8_character(token);
}

} // namespace floormat::lisp
