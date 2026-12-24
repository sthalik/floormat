#include "operator-tree.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message) { std::puts(message); __builtin_trap(); }

enum class symbol : u32
{
    end, command, noun_phrase, adjectives_and_noun, statement, person, adjective, noun, verb,
    the, that, in, was, by, who, tell, ask, take,
};
struct production { symbol head; std::array<symbol, 5> body; };
constexpr production productions[] = {
    {symbol::command, {symbol::take, symbol::noun_phrase}},
    {symbol::command, {symbol::tell, symbol::noun_phrase, symbol::statement}},
    {symbol::command, {symbol::tell, symbol::noun_phrase, symbol::that, symbol::statement}},
    {symbol::command, {symbol::ask, symbol::noun_phrase, symbol::who, symbol::verb, symbol::noun_phrase}},
    {symbol::noun_phrase, {symbol::person}},
    {symbol::noun_phrase, {symbol::adjectives_and_noun}},
    {symbol::noun_phrase, {symbol::the, symbol::adjectives_and_noun}},
    {symbol::noun_phrase, {symbol::noun_phrase, symbol::in, symbol::noun_phrase}},
    {symbol::noun_phrase, {symbol::noun_phrase, symbol::who, symbol::verb, symbol::noun_phrase}},
    {symbol::adjectives_and_noun, {symbol::noun}},
    {symbol::adjectives_and_noun, {symbol::adjective, symbol::adjectives_and_noun}},
    {symbol::statement, {symbol::noun_phrase, symbol::verb, symbol::noun_phrase}},
    {symbol::statement, {symbol::noun_phrase, symbol::was, symbol::verb, symbol::by, symbol::noun_phrase}},
};

struct spelled_word { const char* text; symbol category; };
constexpr spelled_word vocabulary[] = {
    {"the", symbol::the}, {"that", symbol::that}, {"in", symbol::in}, {"was", symbol::was}, {"by", symbol::by}, {"who", symbol::who},
    {"tell", symbol::tell}, {"ask", symbol::ask}, {"take", symbol::take}, {"killed", symbol::verb}, {"robbed", symbol::verb},
    {"alice", symbol::person}, {"bob", symbol::person}, {"carol", symbol::person}, {"man", symbol::noun}, {"baker", symbol::noun},
    {"box", symbol::noun}, {"key", symbol::noun}, {"red", symbol::adjective}, {"blue", symbol::adjective},
};
constexpr u32 unknown_word = u32(std::size(vocabulary));

// The words from `first` up to `last` match the symbols before `dot` in the body of productions[production].
template<template<typename, usize> typename F> struct item_row { F<u32, 0> production; F<u32, 1> dot; F<u32, 2> first; F<u32, 3> last; };
template<template<typename, usize> typename F> struct expected_symbol_row { F<u32, 0> last; F<symbol, 1> expected; F<u32, 2> production; F<u32, 3> dot; F<u32, 4> first; };
template<template<typename, usize> typename F> struct head_row { F<symbol, 0> head; F<u32, 1> production; };
template<template<typename, usize> typename F> struct body_row { F<u32, 0> production; F<u32, 1> dot; F<symbol, 2> expected; };
template<template<typename, usize> typename F> struct category_row { F<u32, 0> vocabulary_index; F<symbol, 1> category; };
template<template<typename, usize> typename F> struct word_row { F<u32, 0> first; F<u32, 1> vocabulary_index; };
template<template<typename, usize> typename F> struct next_word_row { F<u32, 0> position; F<u32, 1> vocabulary_index; };

struct parser
{
    table<head_row, 16> heads;
    table<body_row, 64> bodies;
    table<category_row, 32> categories;
    table<word_row, 32> words;
    table<item_row, 256> items;
    table<expected_symbol_row, 256> expected_symbols;
    table<next_word_row, 256> next_words;
    u32 num_words = 0;

    constexpr bool commit()
    {
        auto commit_all = [](auto&... t) { return ((t.commit(), t.latest_count != 0) | ...); };
        return commit_all(heads, bodies, categories, words, items, expected_symbols, next_words);
    }
};
constexpr cpp_function next_position = [](const parser&, u32 position) -> u32 { return position + 1; };

constexpr auto h = row_of<&parser::heads>();
constexpr auto b = row_of<&parser::bodies>();
constexpr auto c = row_of<&parser::categories>();
constexpr auto w = row_of<&parser::words>();
constexpr auto i = row_of<&parser::items>();
constexpr auto e = row_of<&parser::expected_symbols>(), finished = row_of<&parser::expected_symbols>();
constexpr auto n = row_of<&parser::next_words>();

constexpr rule earley[] = {
    from(i, b).when(b.production == i.production && b.dot == i.dot)
        .set(e.last = i.last, e.expected = b.expected, e.production = i.production, e.dot = i.dot, e.first = i.first),
    from(e, h).when(h.head == e.expected)
        .set(i.production = h.production, i.dot = 0u, i.first = e.last, i.last = e.last),
    from(e, w, c).when(w.first == e.last && c.vocabulary_index == w.vocabulary_index && c.category == e.expected)
        .set(i.production = e.production, i.dot = next_position(e.dot), i.first = e.first, i.last = next_position(e.last)),
    from(finished, h, e).when(finished.expected == symbol::end && h.production == finished.production && e.last == finished.first && e.expected == h.head)
        .set(i.production = e.production, i.dot = next_position(e.dot), i.first = e.first, i.last = finished.last),
    from(e, c).when(c.category == e.expected).set(n.position = e.last, n.vocabulary_index = c.vocabulary_index),
};

constexpr bool is_same_text(const char* first, const char* last, const char* text)
{
    while (first != last && *text && *first == *text)
        first++, text++;
    return first == last && !*text;
}
constexpr void add_words(parser& g, const char* text)
{
    for (auto* first = text; *first; )
    {
        auto* last = first;
        while (*last && *last != ' ')
            last++;
        u32 index = 0;
        while (index != unknown_word && !is_same_text(first, last, vocabulary[index].text))
            index++;
        g.words.add({g.num_words++, index});
        first = *last ? last + 1 : last;
    }
}
constexpr void add_grammar(parser& g)
{
    for (u32 p = 0; p < std::size(productions); p++)
    {
        const auto& [head, body] = productions[p];
        g.heads.add({head, p});
        u32 dot = 0;
        for (; dot < body.size() && body[dot] != symbol::end; dot++)
            g.bodies.add({p, dot, body[dot]});
        g.bodies.add({p, dot, symbol::end});
        if (head == symbol::command)
            g.items.add({p, 0, 0, 0});
    }
    for (u32 k = 0; k < std::size(vocabulary); k++)
        g.categories.add({k, vocabulary[k].category});
}
constexpr parser parse_sentence(const char* text, bool is_compiled)
{
    parser g;
    add_grammar(g);
    add_words(g, text);
    while (g.commit())
        if (is_compiled)
            [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<earley, R>(&g), ...); }(std::make_index_sequence<std::size(earley)>{});
        else
            for (const rule& x : earley)
                run(&g, x);
    return g;
}
constexpr u32 count_understood_words(const parser& g)
{
    u32 count = 0;
    for (usize k = 0; k < g.items.count; k++)
        if (g.items.rows[k].last > count)
            count = g.items.rows[k].last;
    return count;
}
constexpr bool is_command(const parser& g)
{
    for (usize k = 0; k < g.expected_symbols.count; k++)
        if (auto& x = g.expected_symbols.rows[k];
            x.last == g.num_words && x.first == 0 && x.expected == symbol::end && productions[x.production].head == symbol::command)
            return true;
    return false;
}
constexpr bool has_next_words(const parser& g, u32 position, const char* expected)
{
    for (usize k = 0; k < g.next_words.count; k++)
        if (auto& x = g.next_words.rows[k]; x.position == position)
        {
            auto* last = expected;
            while (*last && *last != ' ')
                last++;
            if (!is_same_text(expected, last, vocabulary[x.vocabulary_index].text))
                return false;
            expected = *last ? last + 1 : last;
        }
    return !*expected;
}

struct sentence { const char* text; bool is_command; u32 num_understood_words; const char* next_words; };
constexpr sentence sentences[] = {
    {"",                                            false, 0, "tell ask take"},
    {"take",                                        false, 1, "the alice bob carol man baker box key red blue"},
    {"take the",                                    false, 2, "man baker box key red blue"},
    {"take the red box",                            true,  4, "in who"},
    {"take the key in",                             false, 4, "the alice bob carol man baker box key red blue"},
    {"take the key in the red box",                 true,  7, "in who"},
    {"tell bob",                                    false, 2, "the that in who alice bob carol man baker box key red blue"},
    {"tell bob that the baker was",                 false, 6, "killed robbed"},
    {"tell bob that the baker was killed",          false, 7, "by"},
    {"tell bob that the baker was killed by alice", true,  9, "in who"},
    {"ask bob who killed the man who robbed carol", true,  9, "in who"},
    {"tell bob that alice killed the gorilla",      false, 6, "man baker box key red blue"},
    {"take take box",                               false, 1, "the alice bob carol man baker box key red blue"},
    {"alice killed carol",                          false, 0, "tell ask take"},
};
constexpr bool has_expected_result(const parser& g, const sentence& x)
{
    u32 num_understood_words = count_understood_words(g);
    return is_command(g) == x.is_command && num_understood_words == x.num_understood_words && has_next_words(g, num_understood_words, x.next_words);
}
static_assert(has_expected_result(parse_sentence("take the", false), sentences[2]));
static_assert(has_expected_result(parse_sentence("take the", true), sentences[2]));

int main()
{
    int num_failed = 0;
    for (const auto& x : sentences)
        for (bool is_compiled : {false, true})
        {
            parser g = parse_sentence(x.text, is_compiled);
            bool is_ok = has_expected_result(g, x);
            num_failed += !is_ok;
            if (is_ok && is_compiled)
                continue;
            u32 position = count_understood_words(g);
            std::printf("%-3s \"%s\": %s, %u of %u words, %zu items; next:", is_ok ? "ok" : "BAD", x.text, is_command(g) ? "command" : "no command",
                        position, g.num_words, g.items.count);
            for (usize k = 0; k < g.next_words.count; k++)
                if (g.next_words.rows[k].position == position)
                    std::printf(" %s", vocabulary[g.next_words.rows[k].vocabulary_index].text);
            std::puts("");
        }
    std::printf("%d failed\n", num_failed);
    return num_failed != 0;
}
