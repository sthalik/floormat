// Loads random texts as rules, and runs the ones that convert. The sanitizers and rule_error() notice mistakes.
#include "lisp-world.hpp"
#include "lisp-heap-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

namespace lisp = floormat::lisp;
using floormat::StringView;

constexpr StringView words[]{
    "$a"_s, "$_"_s, "$_a"_s, "$_e"_s, "$_list"_s, "nobody"_s, "angry"_s, "0"_s, "-2"_s, "1.5"_s, "300"_s, "#t"_s, "#\\a"_s, "\"text\""_s,
    "foo"_s, "()"_s, "[]"_s, "{}"_s, "(new-id)"_s, "[$_a $_b $_c]"_s, "[. $_list]"_s, "{who $_a . $_}"_s, "{who $_a other $_b}"_s,
    "{other $_a who}"_s, "(neighbours_of $_a)"_s, "(acquainted $_a $_b)"_s, "(not (enemies $_a $_b))"_s, "who"_s, ". $_"_s,
};
// A letter of argument_types is what add_argument() writes there.
struct call { StringView name, argument_types; };
constexpr call tables[]{
    {"claims"_s, "PEPL"_s}, {"claims"_s, "PEPL"_s}, {"acquainted"_s, "PP"_s}, {"acquainted"_s, "PP"_s}, {"enemies"_s, "PP"_s},
    {"guesses"_s, "PEPL"_s}, {"doubted"_s, "PEP"_s}, {"heard_twice"_s, "PEP"_s}, {"feelings"_s, "PMBCS"_s}, {"acquainted"_s, "{"_s},
};
constexpr call conditions[]{
    {"can_tell"_s, "PPP"_s}, {"="_s, "PP"_s}, {"!="_s, "PP"_s}, {"!="_s, "EE"_s}, {"member"_s, "PV"_s}, {"unify"_s, "PP"_s},
    {"unify"_s, "UU"_s}, {"in"_s, "PN"_s}, {"not"_s, "T"_s}, {"not"_s, "T"_s}, {"not"_s, "Q"_s}, {"foo"_s, "P"_s},
};

struct random_text
{
    u64 state;
    std::array<char, 4000> chars{};
    usize size = 0;

    u32 number_below(u32 limit)
    {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return u32((state >> 33) % limit);
    }
    void add(StringView s)
    {
        for (char c : s)
            if (size < chars.size())
                chars[size++] = c;
    }
    void add_call(const call& x, bool is_pattern)
    {
        add("("_s);
        add(x.name);
        for (char type : x.argument_types)
            if (number_below(100))
            {
                add(" "_s);
                add_argument(type, is_pattern);
            }
        add(")"_s);
    }
    void add_one_of(std::initializer_list<StringView> texts) { add(texts.begin()[number_below(u32(texts.size()))]); }
    // Only a pattern, which is matched with a table's rows, can hold $_.
    void add_argument(char type, bool is_pattern)
    {
        if (!number_below(60))
            return add(words[number_below(std::size(words))]);
        else if (is_pattern && type != 'T' && type != 'Q' && type != '{' && !number_below(8))
            return add("$_"_s);
        switch (type)
        {
        case 'P':
            if (!number_below(12))
                return add_call({"smaller_id"_s, "PP"_s}, false);
            else
                return add_one_of({"$_a"_s, "$_a"_s, "$_b"_s, "$_b"_s, "$_c"_s, "player"_s, "12"_s});
        case 'E':
            return add_one_of({"$_e"_s, "$_e"_s, "$_e"_s, "$_f"_s, "1"_s, "(next_event $_e)"_s});
        case 'L':
            return add_one_of({"$_list"_s, "$_list"_s, "[$_a . $_list]"_s, "[$_b . $_rest]"_s, "[$_a]"_s, "[]"_s, "[$_a $_b]"_s, "[player]"_s});
        case 'V':
            return add_one_of({"$_list"_s, "$_list"_s, "$_rest"_s});
        case 'U':
            return add_one_of({"$_list"_s, "$_list"_s, "$_rest"_s, "[$_a . $_list]"_s, "[$_b $_c]"_s, "[]"_s});
        case 'N':
            return add_one_of({"(neighbours_of $_a)"_s, "(neighbours_of $_b)"_s});
        case 'M':
            return add_one_of({"$_m"_s, "angry"_s, "calm"_s});
        case 'B':
            return add_one_of({"$_d"_s, "#t"_s, "#f"_s});
        case 'C':
            return add_one_of({"$_i"_s, "#\\a"_s});
        case 'S':
            return add_one_of({"$_s"_s, "-2"_s});
        case 'T':
            return add_call(tables[number_below(std::size(tables))], true);
        case 'Q':
            return add_call(conditions[number_below(8)], false);
        case '{':
            return add(is_pattern ? "{other $_a . $_}"_s : "{other $_a who $_b}"_s);
        }
    }
    void add_rule()
    {
        bool is_assumed = number_below(2);
        add(is_assumed ? "(assume-termination (<- "_s : "(<- "_s);
        add_call(tables[number_below(std::size(tables))], false);
        for (u32 i = 1 + number_below(number_below(100) ? 3 : 5); i--; )
        {
            add(" "_s);
            add_argument('T', true);
        }
        for (u32 i = number_below(number_below(8) ? 4 : 20); i--; )
        {
            add(" "_s);
            add_call(conditions[number_below(std::size(conditions))], false);
        }
        add(is_assumed ? "))"_s : ")"_s);
    }
    void add_deep_call(u32 depth)
    {
        add("(<- (acquainted $a "_s);
        for (u32 i = 0; i < depth; i++)
            add("(smaller_id player "_s);
        add("$a"_s);
        for (u32 i = 0; i < depth; i++)
            add(")"_s);
        add(") (acquainted $a $_))"_s);
    }
    void change_chars()
    {
        constexpr StringView replacements = "()[]{}.$ 0a"_s;
        for (u32 i = 1 + number_below(3); i-- && size; )
            chars[number_below(u32(size))] = replacements[number_below(u32(replacements.size()))];
        if (!number_below(4))
            size = number_below(u32(size) + 1);
    }
};

static random_text make_text(u32 seed)
{
    random_text text{seed * 0x9E3779B97F4A7C15u};
    if (seed % 100)
        text.add_rule();
    else
        text.add_deep_call(text.number_below(180));
    if (seed % 4 == 1)
        text.change_chars();
    return text;
}
static lisp::heap_rules read_copy(const random_text& text)
{
    // An array of the exact size lets the sanitizer notice a read past the end.
    floormat::HeapArray<char[]> exact{floormat::DefaultInit, text.size};
    std::copy_n(text.chars.data(), text.size, exact.get());
    return lisp::read_rules({exact.get(), text.size}, {}, {names.data(), names.size()});
}
// Prints texts for test-same-converted-rules.cpp. Three of four convert, and the others are texts with an error.
static void print_texts(u32 num_texts, u32 first_seed)
{
    u32 num_converted = 0, num_errors = 0;
    for (u32 seed = first_seed; num_converted + num_errors < num_texts; seed++)
    {
        auto text = make_text(seed);
        if (text.size > 300)
            continue;
        auto& count = read_copy(text).has_error() ? num_errors : num_converted;
        u32 max_count = &count == &num_errors ? num_texts / 4 : num_texts - num_texts / 4;
        if (count < max_count)
        {
            std::printf("R\"--(%.*s)--\",\n", int(text.size), text.chars.data());
            count++;
        }
    }
}

int main(int argc, char** argv)
{
    if (argc > 2)
        return print_texts(u32(std::atoi(argv[1])), u32(std::atoi(argv[2]))), 0;
    constexpr u32 num_texts = 200'000;
    u32 num_converted = 0, num_run = 0, num_rows = 0;
    std::array<u32, 6> num_converted_by_size{};
    for (u32 seed = 0; seed < num_texts; seed++)
    {
        auto result = read_copy(make_text(seed));
        if (result.has_error())
            continue;
        num_converted++;
        for (const auto& r : floormat::ArrayView<const rule>{result.rules})
        {
            num_converted_by_size[std::min(usize(r.conj_count) / 2, num_converted_by_size.size() - 1)]++;
            social w = make_line_of_friends(alice);
            w.feelings.add({bob, mood::angry, true, U'a', -2});
            w.claims.add({bob, bob_killed, unknown_person(1), carol, unknown_person(2)});
            w.doubted.add({bob, bob_killed, carol});
            w.heard_twice.add({bob, bob_killed, carol});
            w.commit();
            run(&w, r);
            w.commit();
            num_run++;
            num_rows += u32(w.claims.latest_count + w.guesses.latest_count + w.acquainted.latest_count + w.enemies.latest_count
                            + w.doubted.latest_count + w.heard_twice.latest_count + w.feelings.latest_count);
        }
    }
    std::printf("%u texts, %u converted, %u rules run, %u rows added\nrules with 0-1, 2-3, 4-5, 6-7, 8-9 and more conditions:", num_texts, num_converted, num_run, num_rows);
    for (u32 count : num_converted_by_size)
        std::printf(" %u", count);
    std::puts("");
    return !num_rows;
}
