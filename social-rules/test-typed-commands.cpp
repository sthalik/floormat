#include "operator-tree.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message) { std::puts(message); __builtin_trap(); }

enum class word : u32 { unknown, the, that, in, was, by, who, somebody, tell, ask, take, killed, robbed, alice, bob, carol, man, baker, box, key, chest, red, blue, small };
enum class act : u32 { none, killed, robbed };
enum class command_verb : u32 { tell, ask, take };

struct spelled_word { const char* text; word id; };
constexpr spelled_word vocabulary[] = {
    {"the", word::the}, {"that", word::that}, {"in", word::in}, {"was", word::was}, {"by", word::by}, {"who", word::who},
    {"somebody", word::somebody}, {"tell", word::tell}, {"ask", word::ask}, {"take", word::take}, {"killed", word::killed},
    {"murdered", word::killed}, {"robbed", word::robbed}, {"alice", word::alice}, {"bob", word::bob}, {"carol", word::carol},
    {"man", word::man}, {"baker", word::baker}, {"box", word::box}, {"key", word::key}, {"chest", word::chest},
    {"red", word::red}, {"blue", word::blue}, {"small", word::small},
};

// `first` and `last` are positions between words, so the phrase after this one has `first` equal to this `last`.
template<template<typename, usize> typename F> struct word_row { F<u32, 0> first; F<u32, 1> last; F<word, 2> word_id; };
template<template<typename, usize> typename F> struct noun_phrase_row { F<u32, 0> first; F<u32, 1> last; F<u64, 2> object; };
template<template<typename, usize> typename F> struct verb_phrase_row { F<u32, 0> first; F<u32, 1> last; F<act, 2> action; F<bool, 3> is_passive; };
template<template<typename, usize> typename F> struct statement_row { F<u32, 0> first; F<u32, 1> last; F<act, 2> action; F<u64, 3> suspect; F<u64, 4> victim; };
template<template<typename, usize> typename F> struct name_row { F<word, 0> word_id; F<u64, 1> object; };
template<template<typename, usize> typename F> struct verb_row { F<word, 0> word_id; F<act, 1> action; };
template<template<typename, usize> typename F> struct command_row { F<command_verb, 0> verb; F<u64, 1> object; F<act, 2> action; F<u64, 3> suspect; F<u64, 4> victim; };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<act, 1> action; F<u64, 2> suspect; F<u64, 3> victim; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct content_row { F<u64, 0> object; F<u64, 1> container; };
template<template<typename, usize> typename F> struct reply_row { F<u64, 0> who; F<u64, 1> suspect; };

constexpr u64 nobody = 0, player = 1, alice = 2, bob = 3, carol = 4, dave = 5;
constexpr u64 red_box = 10, blue_box = 11, key_in_box = 12, key_in_chest = 13, chest = 14;
constexpr u64 unknown_person = u64{1} << 63;

struct game
{
    table<word_row, 32> words;
    table<name_row, 32> names;
    table<verb_row, 8> verbs;
    table<noun_phrase_row, 64> noun_phrases;
    table<verb_phrase_row, 16> verb_phrases;
    table<statement_row, 32> statements;
    table<command_row, 16> commands;
    table<claim_row, 32> claims;
    table<content_row, 8> contents;
    table<reply_row, 8> replies;
    u32 num_words = 0;

    constexpr bool commit()
    {
        auto commit_all = [](auto&... t) { return ((t.commit(), t.latest_count != 0) | ...); };
        return commit_all(words, names, verbs, noun_phrases, verb_phrases, statements, commands, claims, contents, replies);
    }
};
constexpr cpp_function is_text_end = [](const game& g, u32 position) { return position == g.num_words; };

constexpr auto w = row_of<&game::words>(), w2 = row_of<&game::words>();
constexpr auto n = row_of<&game::names>();
constexpr auto v = row_of<&game::verbs>();
constexpr auto p = row_of<&game::noun_phrases>(), p2 = row_of<&game::noun_phrases>();
constexpr auto vp = row_of<&game::verb_phrases>();
constexpr auto s = row_of<&game::statements>();
constexpr auto d = row_of<&game::commands>();
constexpr auto c = row_of<&game::claims>();
constexpr auto i = row_of<&game::contents>();
constexpr auto r = row_of<&game::replies>();

constexpr rule grammar[] = {
    from(w, n).when(n.word_id == w.word_id).set(p.first = w.first, p.last = w.last, p.object = n.object),
    from(w, p2).when(w.word_id == word::the && p2.first == w.last).set(p.first = w.first, p.last = p2.last, p.object = p2.object),
    from(p2, w, n).when(w.first == p2.last && n.word_id == w.word_id && n.object == p2.object)
        .set(p.first = p2.first, p.last = w.last, p.object = p2.object),
    from(p, w, p2, i).when(w.first == p.last && w.word_id == word::in && p2.first == w.last && i.object == p.object && i.container == p2.object)
        .set(p.first = p.first, p.last = p2.last, p.object = p.object),
    from(p2, s, c).when(s.first == p2.last && s.suspect == unknown_person && c.who == player && c.action == s.action && c.suspect == p2.object && c.victim == s.victim)
        .set(p.first = p2.first, p.last = s.last, p.object = p2.object),

    from(w, v).when(v.word_id == w.word_id).set(vp.first = w.first, vp.last = w.last, vp.action = v.action, vp.is_passive = false),
    from(w, vp, w2).when(w.word_id == word::was && vp.first == w.last && vp.is_passive == false && w2.first == vp.last && w2.word_id == word::by)
        .set(vp.first = w.first, vp.last = w2.last, vp.action = vp.action, vp.is_passive = true),

    from(p, vp, p2).when(vp.first == p.last && vp.is_passive == false && p2.first == vp.last)
        .set(s.first = p.first, s.last = p2.last, s.action = vp.action, s.suspect = p.object, s.victim = p2.object),
    from(p, vp, p2).when(vp.first == p.last && vp.is_passive == true && p2.first == vp.last)
        .set(s.first = p.first, s.last = p2.last, s.action = vp.action, s.suspect = p2.object, s.victim = p.object),
    from(w, s).when(w.word_id == word::that && s.first == w.last)
        .set(s.first = w.first, s.last = s.last, s.action = s.action, s.suspect = s.suspect, s.victim = s.victim),

    from(w, p).when(w.first == 0u && w.word_id == word::take && p.first == w.last && is_text_end(p.last))
        .set(d.verb = command_verb::take, d.object = p.object, d.action = act::none, d.suspect = nobody, d.victim = nobody),
    from(w, p, s).when(w.first == 0u && w.word_id == word::tell && p.first == w.last && s.first == p.last && is_text_end(s.last))
        .set(d.verb = command_verb::tell, d.object = p.object, d.action = s.action, d.suspect = s.suspect, d.victim = s.victim),
    from(w, p, s).when(w.first == 0u && w.word_id == word::ask && p.first == w.last && s.first == p.last && is_text_end(s.last))
        .set(d.verb = command_verb::ask, d.object = p.object, d.action = s.action, d.suspect = s.suspect, d.victim = s.victim),

    from(d).when(d.verb == command_verb::tell)
        .set(c.who = d.object, c.action = d.action, c.suspect = d.suspect, c.victim = d.victim, c.teller = player),
    from(d, c).when(d.verb == command_verb::ask && d.suspect == unknown_person && c.who == d.object && c.action == d.action && c.victim == d.victim)
        .set(r.who = c.who, r.suspect = c.suspect),
};

constexpr word find_word(const char* first, const char* last)
{
    for (const auto& x : vocabulary)
    {
        auto *a = first, *b = x.text;
        while (a != last && *b && *a == *b)
            a++, b++;
        if (a == last && !*b)
            return x.id;
    }
    return word::unknown;
}
constexpr void add_words(game& g, const char* text)
{
    for (auto* first = text; *first; )
    {
        auto* last = first;
        while (*last && *last != ' ')
            last++;
        g.words.add({g.num_words, g.num_words + 1, find_word(first, last)});
        g.num_words++;
        first = *last ? last + 1 : last;
    }
}
constexpr name_row<plain> known_names[] = {
    {word::alice, alice}, {word::bob, bob}, {word::carol, carol}, {word::baker, carol}, {word::man, bob}, {word::man, dave},
    {word::red, red_box}, {word::small, red_box}, {word::box, red_box}, {word::blue, blue_box}, {word::small, blue_box}, {word::box, blue_box},
    {word::key, key_in_box}, {word::key, key_in_chest}, {word::chest, chest}, {word::who, unknown_person}, {word::somebody, unknown_person},
};
constexpr void add_facts(game& g)
{
    for (const auto& x : known_names)
        g.names.add(x);
    g.verbs.add({word::killed, act::killed});
    g.verbs.add({word::robbed, act::robbed});
    g.contents.add({key_in_box, red_box});
    g.contents.add({red_box, chest});
    g.contents.add({key_in_chest, chest});
    g.claims.add({player, act::killed, dave, carol, player});
    g.claims.add({bob, act::killed, alice, carol, bob});
}
constexpr int run_until_no_new_rows(game& g, bool is_compiled)
{
    for (int num_runs = 0;; num_runs++)
    {
        if (!g.commit())
            return num_runs;
        if (is_compiled)
            [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<grammar, R>(&g), ...); }(std::make_index_sequence<std::size(grammar)>{});
        else
            for (const rule& x : grammar)
                run(&g, x);
    }
}

struct sentence { const char* text; usize num_commands; command_row<plain> first_command; };
constexpr sentence sentences[] = {
    {"take box",                                            2, {command_verb::take, red_box, act::none, 0, 0}},
    {"take the red box",                                    1, {command_verb::take, red_box, act::none, 0, 0}},
    {"take the box small red",                              1, {command_verb::take, red_box, act::none, 0, 0}},
    {"take the red blue box",                               0, {}},
    {"take key",                                            2, {command_verb::take, key_in_box, act::none, 0, 0}},
    {"take the key in the box",                             1, {command_verb::take, key_in_box, act::none, 0, 0}},
    {"take the key in the box in the chest",                1, {command_verb::take, key_in_box, act::none, 0, 0}},
    {"take the key in the chest",                           1, {command_verb::take, key_in_chest, act::none, 0, 0}},
    {"tell bob that alice killed carol",                    1, {command_verb::tell, bob, act::killed, alice, carol}},
    {"tell bob alice murdered the baker",                   1, {command_verb::tell, bob, act::killed, alice, carol}},
    {"tell bob that the baker was killed by alice",         1, {command_verb::tell, bob, act::killed, alice, carol}},
    {"tell bob somebody robbed the baker",                  1, {command_verb::tell, bob, act::robbed, unknown_person, carol}},
    {"tell bob the man robbed carol",                       2, {command_verb::tell, bob, act::robbed, bob, carol}},
    {"tell bob the man who killed carol robbed alice",      1, {command_verb::tell, bob, act::robbed, dave, alice}},
    {"tell the man who killed carol that alice robbed bob", 1, {command_verb::tell, dave, act::robbed, alice, bob}},
    {"ask bob who killed carol",                            1, {command_verb::ask, bob, act::killed, unknown_person, carol}},
    {"tell bob that alice killed the gorilla",              0, {}},
};
constexpr bool has_expected_commands(const game& g, const sentence& x)
{
    return g.commands.count == x.num_commands && (!x.num_commands || as_tuple(g.commands.rows[0]) == as_tuple(x.first_command));
}
constexpr bool is_understood(const sentence& x, bool is_compiled)
{
    game g;
    add_facts(g);
    add_words(g, x.text);
    run_until_no_new_rows(g, is_compiled);
    return has_expected_commands(g, x);
}
static_assert(is_understood(sentences[1], false) && is_understood(sentences[1], true));

int main()
{
    int num_failed = 0;
    for (const auto& x : sentences)
        for (bool is_compiled : {false, true})
        {
            game g;
            add_facts(g);
            add_words(g, x.text);
            int num_runs = run_until_no_new_rows(g, is_compiled);
            bool is_ok = has_expected_commands(g, x);
            num_failed += !is_ok;
            if (is_ok && is_compiled)
                continue;
            std::printf("%-4s %-52s %zu commands, %zu noun phrases, %zu statements, %d runs\n", is_ok ? "ok" : "BAD", x.text,
                        g.commands.count, g.noun_phrases.count, g.statements.count, num_runs);
            for (usize k = 0; k < g.commands.count; k++)
                std::printf("       command %u object %llu act %u suspect %llx victim %llu\n", unsigned(g.commands.rows[k].verb), g.commands.rows[k].object,
                            unsigned(g.commands.rows[k].action), g.commands.rows[k].suspect, g.commands.rows[k].victim);
            if (!is_ok || !g.commands.count)
                for (usize k = 0; k < g.noun_phrases.count; k++)
                    std::printf("       words %u to %u name object %llu\n", g.noun_phrases.rows[k].first, g.noun_phrases.rows[k].last, g.noun_phrases.rows[k].object);
            for (usize k = 0; k < g.replies.count; k++)
                std::printf("       %llu replies that it was %llu\n", g.replies.rows[k].who, g.replies.rows[k].suspect);
        }
    std::printf("%d failed\n", num_failed);
    return num_failed != 0;
}
