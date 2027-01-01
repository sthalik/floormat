#include "app.hpp"
#include "lisp-samples.hpp"
#include "lisp/writer.hpp"
#include "lisp/decimal.hpp"
#include "compat/array-size.hpp"
#include "compat/format.inl"
#include "compat/heap-array.inl"
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cr/GrowableArray.h>
#include <mg/Vector2.h>

namespace floormat::Test {

namespace {

using namespace floormat::lisp;

constexpr float read_float(StringView s) { return float_of(parse_number(s).value); }
static_assert(read_float("0.3"_s) == 0.3f && read_float("0.38"_s) == 0.38f && read_float("0.001"_s) == 0.001f);
static_assert(read_float("120248.17578125"_s) == 120248.17578125f && read_float("8388607.499999999"_s) == 8388607.499999999f);
static_assert(read_float("-0.0001"_s) == -0.0001f && read_float("0.000001"_s) == 0.000001f && read_float("16777217"_s) == 16777216.f);

constexpr bool is_written_as(float x, u32 whole, u64 fraction, u32 num_fraction_digits)
{
    auto ret = shortest_decimal(x);
    return ret.whole == whole && ret.fraction == fraction && ret.num_fraction_digits == num_fraction_digits && ret.is_negative == (x < 0);
}
static_assert(is_written_as(0.3f, 0, 3, 1) && is_written_as(-0.38f, 0, 38, 2) && is_written_as(0.001f, 0, 1, 3));
static_assert(is_written_as(0, 0, 0, 0) && is_written_as(60, 60, 0, 0) && is_written_as(-0x1p31f, 1u << 31, 0, 0));
static_assert(is_written_as(1.f / 3, 0, 33333334, 8) && is_written_as(0.99999994f, 0, 99999994, 8));

u64 next_random(u64& state) { return (state = state * 6364136223846793005u + 1442695040888963407u) >> 24; }
fixed_point random_fixed_point(u64& state)
{
    u64 high_bits = next_random(state);
    return fixed_point::from_bits(high_bits << 32 | u32(next_random(state)));
}

bool is_same_item(const heap_syntax_tree& a, const item& x, const heap_syntax_tree& b, const item& y)
{
    if (x.kind != y.kind)
        return false;
    switch (x.kind)
    {
    case item_kind::list:
        return x.list.opener == y.list.opener && x.list.is_dotted == y.list.is_dotted && x.list.range.size == y.list.range.size;
    case item_kind::number: return x.number == y.number;
    case item_kind::boolean: return x.is_true == y.is_true;
    case item_kind::character: return x.character == y.character;
    case item_kind::symbol:
    case item_kind::variable:
    case item_kind::string: return a.text_of(x) == b.text_of(y);
    }
    std::abort();
}

bool is_same_tree(const heap_syntax_tree& a, const heap_syntax_tree& b)
{
    struct item_pair
    {
        const item *x, *y;
    };
    if (a.has_error() || b.has_error())
        return false;
    Array<item_pair> pairs;
    arrayReserve(pairs, 16);
    arrayAppend(pairs, item_pair{&a.top, &b.top});
    while (!pairs.isEmpty())
    {
        auto [x, y] = pairs.back();
        arrayRemoveSuffix(pairs);
        if (!is_same_item(a, *x, b, *y))
            return false;
        if (x->kind == item_kind::list)
            for (u32 i = 0; i < x->list.range.size; i++)
                arrayAppend(pairs, item_pair{&a.items_of(*x)[i], &b.items_of(*y)[i]});
    }
    return true;
}

String write_again(const heap_syntax_tree& tree, u32 right_margin = writer::default_right_margin)
{
    writer w;
    w.write_tree(tree);
    return w.text(right_margin);
}

bool is_animation_written()
{
    constexpr Vector2i grounds[] = {{23, 145}, {24, 145}}, offsets[] = {{0, 0}, {55, 0}}, sizes[] = {{55, 156}, {56, 156}};
    writer w;
    auto write_vector = [&](StringView name, Vector2i v) {
        w.write_keyword(name);
        w.begin_list();
        w.write_integer(v.x());
        w.write_integer(v.y());
        w.end_list();
    };
    w.begin_list();
    w.write_keyword("anim-name"_s);
    w.write_string("walk"_s);
    w.write_keyword("fps"_s);
    w.write_integer(60);
    w.write_keyword("scale"_s);
    w.begin_list();
    w.write_keyword("factor"_s);
    w.write_float(.3f);
    w.end_list();
    w.write_keyword("groups"_s);
    w.begin_list();
    for (auto name : {"n"_s, "ne"_s})
    {
        w.begin_list();
        w.write_keyword("name"_s);
        w.write_string(name);
        w.write_keyword("frames"_s);
        w.begin_list();
        for (u32 i = 0; i < 2; i++)
        {
            w.begin_list();
            write_vector("ground"_s, grounds[i]);
            if (!offsets[i].isZero())
                write_vector("offset"_s, offsets[i]);
            write_vector("size"_s, sizes[i]);
            w.end_list();
        }
        w.end_list();
        w.end_list();
    }
    w.end_list();
    w.end_list();
    constexpr auto expected = R"((:anim-name "walk" :fps 60 :scale (:factor 0.3) :groups (
        (:name "n" :frames ((:ground (23 145) :size (55 156)) (:ground (24 145) :offset (55 0) :size (56 156))))
        (:name "ne" :frames ((:ground (23 145) :size (55 156)) (:ground (24 145) :offset (55 0) :size (56 156)))))))"_s;
    return is_same_tree(read_text(w.text()), read_text(expected));
}

bool is_every_random_text_read_back(u32 num_texts)
{
    constexpr StringView pieces[] = {
        "("_s, ")"_s, "["_s, "]"_s, "{"_s, "}"_s, "()"_s, "(a b) "_s, "[1 2] "_s, "(:x 1) "_s, "(:y (2 3) :z (:w 4)) "_s, " :k "_s, " :a_b "_s, " 2k+1 "_s,
        ":"_s, "a"_s, "$x"_s, "$"_s, "'"_s, "`"_s, ",@"_s, " . "_s, " "_s, "\n"_s, "12 "_s, "-0.7 "_s, "1+ "_s, "\"a\\n\""_s, "\"b\n\\\"\""_s, "|b c|"_s,
        "|\\||"_s, "||"_s, "#t "_s, "#f "_s, "#\\a "_s, "#\\( "_s, "#\\x1 "_s, "#\\tab "_s, "\\"_s, ";"_s, "\xc5\xbc"_s,
    };
    u64 state = 7;
    u32 num_valid = 0;
    for (u32 n = 0; n < num_texts; n++)
    {
        Array<char> text;
        arrayReserve(text, 256);
        u32 num_pieces = 1 + next_random(state) % 24, num_open = 0;
        char closers[24];
        for (u32 i = 0; i < num_pieces; i++)
        {
            auto piece = pieces[next_random(state) % array_size(pieces)];
            bool is_single = piece.size() == 1;
            if (is_single && is_closer(piece[0]))
            {
                if (!num_open)
                    continue;
                piece = {&closers[--num_open], 1};
            }
            else if (is_single && is_opener(piece[0]))
                closers[num_open++] = closer_of(piece[0]);
            arrayAppend(text, ArrayView<const char>{piece.data(), piece.size()});
        }
        while (num_open)
            arrayAppend(text, closers[--num_open]);
        auto tree = read_text({text.data(), text.size()});
        if (tree.has_error())
            continue;
        auto written = write_again(tree, 1 + next_random(state) % 50);
        if (!is_same_tree(tree, read_text(written)))
        {
            fm_warn("text:\n%.*s\nwritten:\n%s", int(text.size()), text.data(), written.data());
            return false;
        }
        num_valid++;
    }
    return num_valid > num_texts / 20;
}

bool is_every_name_read_back(u32 num_names)
{
    constexpr char chars[] = {'a', 'b', '1', '+', '-', '.', ':', '$', '#', '\'', '`', ',', '"', ';', '|', '\\', ' ', '(', ']', '\n',
                              '\t', 'n', '\xc5', '\xbc', 'e', '/'};
    u64 state = 11;
    for (u32 n = 0; n < num_names; n++)
    {
        char name_chars[6];
        u32 size = next_random(state) % 7;
        for (u32 i = 0; i < size; i++)
            name_chars[i] = chars[next_random(state) % array_size(chars)];
        StringView name{name_chars, size};
        writer w;
        w.begin_list();
        w.write_symbol(name);
        w.write_keyword(name);
        w.write_variable(name);
        w.write_string(name);
        w.end_list();
        auto text = w.text();
        auto tree = read_text(text);
        auto is_right = [&] {
            if (tree.has_error() || tree.items_of(tree.top).size() != 1)
                return false;
            auto items = tree.items_of(tree.items_of(tree.top)[0]);
            return items.size() == 4 && items[0].kind == item_kind::symbol && items[1].kind == item_kind::symbol
                   && items[2].kind == item_kind::variable && items[3].kind == item_kind::string && tree.text_of(items[0]) == name
                   && tree.text_of(items[1]) == ":"_s + name && tree.text_of(items[2]) == name && tree.text_of(items[3]) == name;
        };
        if (!is_right())
        {
            fm_warn("not read back: %s", text.data());
            return false;
        }
    }
    return true;
}

// Tests the characters below U+3000, then every 37th one, which ends at U+10FFFF.
bool is_every_character_read_back()
{
    auto next = [](char32_t ch) { return ch < 0x3000 ? ch + 1 : ch + 37; };
    writer w;
    for (char32_t ch = 0; ch <= 0x10ffff; ch = next(ch))
        if (is_unicode_scalar_value(ch))
            w.write_character(ch);
    auto tree = read_text(w.text());
    auto items = tree.items_of(tree.top);
    for (char32_t ch = 0, i = 0; ch <= 0x10ffff; ch = next(ch))
        if (is_unicode_scalar_value(ch))
            if (i >= items.size() || items[i].kind != item_kind::character || items[i++].character != ch)
                return false;
    return !tree.has_error();
}

bool is_deep_nesting_written()
{
    constexpr u32 depth = 500'000;
    writer w;
    for (u32 i = 0; i < depth; i++)
        w.begin_list();
    for (u32 i = 0; i < depth; i++)
        w.end_list();
    auto tree = read_text(w.text());
    return !tree.has_error() && tree.items.size() == depth && is_same_tree(tree, read_text(write_again(tree)));
}

// Compares with strtof() every decimal below 4 that has up to num_digits digits after the point.
bool is_every_decimal_read_as_literal(u32 num_digits)
{
    for (u32 n = 0; n <= num_digits; n++)
        for (u32 i = 0; i < 4 * powers_of_ten[n]; i++)
        {
            char chars[24];
            u32 whole = u32(i / powers_of_ten[n]), fraction = u32(i % powers_of_ten[n]);
            auto size = n ? snformat(chars, "{}.{:0{}}", whole, fraction, n) : snformat(chars, "{}", whole);
            if (read_float({chars, usize(size)}) != std::strtof(chars, nullptr))
            {
                fm_warn("%s is read as %.9g", chars, double(read_float({chars, usize(size)})));
                return false;
            }
        }
    return true;
}

// Compares with strtod(), because strtof() on Windows rounds some ties between two floats the wrong way.
bool is_every_long_decimal_read_as_literal(u32 num_decimals)
{
    u64 state = 17;
    for (u32 n = 0; n < num_decimals; n++)
    {
        char chars[24];
        u32 whole = u32(next_random(state) % (1u << next_random(state) % 24)), fraction = u32(next_random(state) % 1'000'000'000);
        auto size = snformat(chars, "{}.{:09}", whole, fraction);
        if (read_float({chars, usize(size)}) != float(std::strtod(chars, nullptr)))
        {
            fm_warn("%s is read as %.9g", chars, double(read_float({chars, usize(size)})));
            return false;
        }
    }
    return true;
}

bool is_every_fixed_point_read_back(u32 num_values)
{
    u64 state = 13;
    writer w;
    for (u32 i = 0; i < num_values; i++)
        w.write_number(random_fixed_point(state));
    auto tree = read_text(w.text());
    auto items = tree.items_of(tree.top);
    state = 13;
    for (const auto& x : items)
        if (x.number != random_fixed_point(state))
            return false;
    return !tree.has_error() && items.size() == num_values;
}

// Tests every step-th float. Below 2^-9 a fixed_point can't hold every float, but the text has to stay the same.
bool is_every_float_read_back(u32 step)
{
    u32 num_longer = 0;
    double worst = 0;
    for (u32 bits = std::bit_cast<u32>(0x1p-40f); bits < std::bit_cast<u32>(0x1p31f); bits += step)
        for (float x : {std::bit_cast<float>(bits), -std::bit_cast<float>(bits)})
        {
            auto read_again = [](const decimal& d) {
                u64 magnitude = (u64{d.whole} << 32) + binary_fraction(d.fraction, powers_of_ten[d.num_fraction_digits]);
                return fixed_point::from_magnitude(magnitude, d.is_negative);
            };
            auto text = shortest_decimal(x);
            float again = float_of(read_again(text));
            auto second_text = shortest_decimal(again);
            if (again != x)
                worst = std::fmax(worst, std::fabs(double(again) - double(x)));
            if (std::fabs(x) >= 0x1p-9f && again != x || second_text.whole != text.whole || second_text.fraction != text.fraction
                || second_text.num_fraction_digits != text.num_fraction_digits || second_text.is_negative != text.is_negative)
            {
                fm_warn("%.9g is read back as %.9g", double(x), double(again));
                return false;
            }
            if (text.num_fraction_digits)
            {
                char chars[64];
                snformat(chars, "{:.{}f}", x, text.num_fraction_digits - 1);
                num_longer += std::strtof(chars, nullptr) == x;
            }
        }
    return !num_longer && worst <= 0x1p-32;
}

bool is_sample_read_back(StringView text)
{
    auto tree = read_text(text);
    return is_same_tree(tree, read_text(write_again(tree)));
}

bool is_known_text_written()
{
    writer w;
    w.begin_list();
    w.write_symbol("2k+1"_s);
    w.write_symbol("12"_s);
    w.write_symbol("a|b c"_s);
    w.write_variable("x"_s);
    w.write_keyword("pixel-size"_s);
    w.write_string("a \"b\" \\"_s);
    w.write_integer(-23);
    w.write_float(.3f);
    w.write_boolean(false);
    w.write_character(U'\u017c');
    w.begin_list('[');
    w.end_list();
    w.end_list();
    return w.text() == "(2k+1 |12| |a\\|b c| $x :pixel-size \"a \\\"b\\\" \\\\\" -23 0.3 #f #\\\xc5\xbc [])\n"_s;
}

bool is_rewritten_as(StringView text, StringView expected) { return write_again(read_text(text)) == expected + "\n"_s; }

// Returns true when a symbol with this name is written without the | characters.
bool is_bare_name(StringView name)
{
    writer w;
    w.write_symbol(name);
    return w.text() == name + "\n"_s;
}

} // namespace

void test_lisp_writer()
{
    fm_assert(is_known_text_written());
    fm_assert(is_rewritten_as("(:anim_name \"walk\" :fps 060)"_s, "(:anim_name \"walk\" :fps 60)"_s));
    fm_assert(is_rewritten_as("(|2k+1| |1e5| 'a . b)"_s, "(2k+1 |1e5| (quote a) . b)"_s));
    fm_assert(is_animation_written());
    for (auto name : {"1+"_s, "2k+1"_s, "12b"_s, "1-2"_s, "1.2.3"_s, "1e"_s, "-"_s, "a_b"_s, ":a_b"_s, ":2k"_s})
        fm_assert(is_bare_name(name));
    for (auto name : {"12"_s, "-.5"_s, "1/2"_s, "1e5"_s, "2."_s, "a b"_s, ""_s, "$x"_s})
        fm_assert(!is_bare_name(name));
    fm_assert(is_sample_read_back(text_of_sample(abbreviations_scm)) && is_sample_read_back(text_of_sample(comments_scm)));
    fm_assert(is_sample_read_back(text_of_sample(cons_scm)) && is_sample_read_back(text_of_sample(life_cl)));
    fm_assert(is_every_random_text_read_back(10'000));
    fm_assert(is_every_name_read_back(20'000));
    fm_assert(is_every_character_read_back());
    fm_assert(is_deep_nesting_written());
    fm_assert(is_every_decimal_read_as_literal(4));
    fm_assert(is_every_long_decimal_read_as_literal(100'000));
    fm_assert(is_every_fixed_point_read_back(20'000));
    fm_assert(is_every_float_read_back(99'991));
}

void test_lisp_keyword_with_underscore()
{
    writer w;
    w.write_keyword("anim_name"_s);
}

void test_lisp_name_with_control_character()
{
    writer w;
    w.write_symbol("a\x01"_s);
}

} // namespace floormat::Test
