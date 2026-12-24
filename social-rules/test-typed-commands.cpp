#include "operator-tree.hpp"
#include <cstdio>
#include <memory>
[[noreturn]] void rule_error(const char* message) { std::puts(message); __builtin_trap(); }

enum class symbol : u32
{
    end, take_command, tell_command, ask_command, listener, person, thing, noun_phrase, adjectives_and_noun, statement, modifier,
    name, adjective, noun, verb, the, that, in, was, by, who, tell, ask, take,
};
enum class role : u32 { none, object, action, other, first_position };
enum class condition : u32 { none, is_inside, is_believed };
enum class command_verb : u32 { tell, ask, take };

constexpr u64 unbound = 0;
constexpr u64 player = 1, alice = 2, bob = 3, carol = 4, dave = 5;
constexpr u64 red_box = 10, blue_box = 11, key_in_box = 12, key_in_chest = 13, chest = 14, letter = 15, first_extra_person = 100;
constexpr u64 unknown_person = u64{1} << 63;
constexpr u64 any_listener = unknown_person + 1, any_person = unknown_person + 2, any_thing = unknown_person + 3;
constexpr u64 killed = 1, robbed = 2;

struct body_symbol { symbol expected = symbol::end; role child_role = role::none; };
struct production { symbol head; condition when; std::array<body_symbol, 7> body; u64 object = unbound; };
constexpr production productions[] = {
    {symbol::take_command, condition::none, {{{symbol::take}, {symbol::thing, role::object}}}},
    {symbol::tell_command, condition::none, {{{symbol::tell}, {symbol::listener, role::object}, {symbol::statement, role::first_position}}}},
    {symbol::tell_command, condition::none, {{{symbol::tell}, {symbol::listener, role::object}, {symbol::that}, {symbol::statement, role::first_position}}}},
    {symbol::ask_command, condition::none, {{{symbol::ask}, {symbol::listener, role::object}, {symbol::who}, {symbol::verb, role::action}, {symbol::person, role::other}}}},
    {symbol::statement, condition::none, {{{symbol::person, role::object}, {symbol::verb, role::action}, {symbol::person, role::other}}}},
    {symbol::statement, condition::none, {{{symbol::person, role::other}, {symbol::was}, {symbol::verb, role::action}, {symbol::by}, {symbol::person, role::object}}}},
    {symbol::listener, condition::none, {{{symbol::noun_phrase, role::object}}}, any_listener},
    {symbol::person, condition::none, {{{symbol::noun_phrase, role::object}}}, any_person},
    {symbol::thing, condition::none, {{{symbol::noun_phrase, role::object}}}, any_thing},
    {symbol::noun_phrase, condition::none, {{{symbol::name, role::object}}}},
    {symbol::noun_phrase, condition::none, {{{symbol::adjectives_and_noun, role::object}}}},
    {symbol::noun_phrase, condition::none, {{{symbol::the}, {symbol::adjectives_and_noun, role::object}}}},
    {symbol::noun_phrase, condition::none, {{{symbol::noun_phrase, role::object}, {symbol::modifier, role::object}}}},
    {symbol::modifier, condition::is_inside, {{{symbol::in}, {symbol::noun_phrase, role::other}}}},
    {symbol::modifier, condition::is_believed, {{{symbol::who}, {symbol::verb, role::action}, {symbol::noun_phrase, role::other}}}},
    {symbol::adjectives_and_noun, condition::none, {{{symbol::noun, role::object}}}},
    {symbol::adjectives_and_noun, condition::none, {{{symbol::adjective, role::object}, {symbol::adjectives_and_noun, role::object}}}},
};

constexpr const char* vocabulary[] = {
    "tell", "ask", "take", "that", "the", "in", "who", "was", "by", "killed", "murdered", "robbed",
    "alice", "bob", "carol", "somebody", "man", "baker", "red", "blue", "small", "box", "key", "chest", "letter",
};
struct lexicon_entry { const char* text; symbol category; u64 value = unbound; };
constexpr lexicon_entry known_words[] = {
    {"tell", symbol::tell}, {"ask", symbol::ask}, {"take", symbol::take}, {"that", symbol::that}, {"the", symbol::the},
    {"in", symbol::in}, {"who", symbol::who}, {"was", symbol::was}, {"by", symbol::by},
    {"killed", symbol::verb, killed}, {"murdered", symbol::verb, killed}, {"robbed", symbol::verb, robbed},
    {"alice", symbol::name, alice}, {"bob", symbol::name, bob}, {"carol", symbol::name, carol}, {"somebody", symbol::name, unknown_person},
    {"man", symbol::noun, bob}, {"man", symbol::noun, dave}, {"baker", symbol::noun, carol},
    {"red", symbol::adjective, red_box}, {"small", symbol::adjective, red_box}, {"box", symbol::noun, red_box},
    {"blue", symbol::adjective, blue_box}, {"small", symbol::adjective, blue_box}, {"box", symbol::noun, blue_box},
    {"key", symbol::noun, key_in_box}, {"key", symbol::noun, key_in_chest}, {"chest", symbol::noun, chest}, {"letter", symbol::noun, letter},
};

template<template<typename, usize> typename F> struct production_row { F<condition, 0> when; F<symbol, 1> head; F<u64, 2> dotted_rule; F<u64, 3> object; };
template<template<typename, usize> typename F> struct body_row { F<u64, 0> dotted_rule; F<symbol, 1> expected; F<role, 2> child_role; F<symbol, 3> head; };
template<template<typename, usize> typename F> struct lexicon_row { F<symbol, 0> category; F<u64, 1> word; F<u64, 2> value; };
template<template<typename, usize> typename F> struct word_row { F<u64, 0> first; F<u64, 1> word; };
template<template<typename, usize> typename F> struct bound_production_row { F<symbol, 0> head; F<u64, 1> dotted_rule; F<u64, 2> object; F<u64, 3> action; F<u64, 4> other; };
// The words from `first` up to `last` match the symbols of the production before the dot.
template<template<typename, usize> typename F> struct item_row { F<u64, 0> dotted_rule; F<u64, 1> first; F<u64, 2> last; F<u64, 3> object; F<u64, 4> action; F<u64, 5> other; };
template<template<typename, usize> typename F> struct expected_symbol_row { F<u64, 0> last; F<symbol, 1> expected; F<u64, 2> value; F<u64, 3> dotted_rule; F<u64, 4> first; F<u64, 5> object; F<u64, 6> action; F<u64, 7> other; };
template<template<typename, usize> typename F> struct phrase_row { F<u64, 0> first; F<u64, 1> last; F<symbol, 2> category; F<u64, 3> value; F<u64, 4> action; F<u64, 5> other; };
template<template<typename, usize> typename F> struct next_word_row { F<u64, 0> position; F<u64, 1> word; };
template<template<typename, usize> typename F> struct sentence_end_row { F<u64, 0> position; };
template<template<typename, usize> typename F> struct command_row { F<command_verb, 0> verb; F<u64, 1> object; F<u64, 2> action; F<u64, 3> suspect; F<u64, 4> victim; };
template<template<typename, usize> typename F> struct object_row { F<u64, 0> id_number; F<bool, 1> is_person; F<bool, 2> is_known; F<bool, 3> is_visible; };
template<template<typename, usize> typename F> struct candidate_row { F<u64, 0> object; F<u64, 1> expected; };
template<template<typename, usize> typename F> struct content_row { F<u64, 0> who; F<u64, 1> object; F<u64, 2> container; };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u64, 1> action; F<u64, 2> suspect; F<u64, 3> victim; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct reply_row { F<u64, 0> who; F<u64, 1> suspect; };

struct game
{
    table<production_row, 32> production_rows;
    table<body_row, 128> bodies;
    table<lexicon_row, 512> lexicon;
    table<bound_production_row, 64> bound_productions;
    table<word_row, 32> words;
    table<item_row, 512> items;
    table<expected_symbol_row, 512> expected_symbols;
    table<phrase_row, 128> phrases;
    table<next_word_row, 2048> next_words;
    table<sentence_end_row, 1> sentence_ends;
    table<command_row, 16> commands, accepted_commands;
    table<object_row, 256> objects;
    table<candidate_row, 512> candidates;
    table<content_row, 8> believed_contents;
    table<claim_row, 32> claims;
    table<reply_row, 8> replies;
    u64 num_words = 0;

    constexpr bool commit()
    {
        auto commit_all = [](auto&... t) { return ((t.commit(), t.latest_count != 0) | ...); };
        return commit_all(production_rows, bodies, lexicon, bound_productions, words, items, expected_symbols, phrases, next_words, sentence_ends,
                          commands, accepted_commands, objects, candidates, believed_contents, claims, replies);
    }
};
constexpr cpp_function next_position = [](const game&, u64 position) -> u64 { return position + 1; };
constexpr cpp_function if_else = [](const game&, bool is_first, u64 x, u64 y) -> u64 { return is_first ? x : y; };
constexpr cpp_function is_same_or_unbound = [](const game&, u64 x, u64 y) { return x == y || x == unbound || y == unbound; };
constexpr cpp_function bound_value = [](const game&, u64 x, u64 y) -> u64 { return x != unbound ? x : y; };

constexpr auto r = row_of<&game::production_rows>();
constexpr auto b = row_of<&game::bodies>();
constexpr auto x = row_of<&game::lexicon>();
constexpr auto q = row_of<&game::bound_productions>();
constexpr auto w = row_of<&game::words>();
constexpr auto i = row_of<&game::items>();
constexpr auto e = row_of<&game::expected_symbols>();
constexpr auto p = row_of<&game::phrases>(), s = row_of<&game::phrases>();
constexpr auto n = row_of<&game::next_words>();
constexpr auto z = row_of<&game::sentence_ends>();
constexpr auto d = row_of<&game::commands>(), a = row_of<&game::accepted_commands>();
constexpr auto o = row_of<&game::objects>();
constexpr auto m = row_of<&game::candidates>();
constexpr auto in = row_of<&game::believed_contents>();
constexpr auto c = row_of<&game::claims>();
constexpr auto y = row_of<&game::replies>();

constexpr rule rules[] = {
    from(o).when(o.is_person == true && o.is_visible == true).set(m.object = o.id_number, m.expected = any_listener),
    from(o).when(o.is_person == true && o.is_known == true).set(m.object = o.id_number, m.expected = any_person),
    from(o).when(o.is_person == false && o.is_visible == true).set(m.object = o.id_number, m.expected = any_thing),
    from(in, o).when(in.who == player && o.id_number == in.container && o.is_visible == true).set(m.object = in.object, m.expected = any_thing),

    from(r).when(r.when == condition::none)
        .set(q.head = r.head, q.dotted_rule = r.dotted_rule, q.object = r.object, q.action = unbound, q.other = unbound),
    from(r, in).when(r.when == condition::is_inside && in.who == player)
        .set(q.head = r.head, q.dotted_rule = r.dotted_rule, q.object = in.object, q.action = unbound, q.other = in.container),
    from(r, c).when(r.when == condition::is_believed && c.who == player)
        .set(q.head = r.head, q.dotted_rule = r.dotted_rule, q.object = c.suspect, q.action = c.action, q.other = c.victim),

    from(i, b).when(b.dotted_rule == i.dotted_rule && b.expected != symbol::end)
        .set(e.last = i.last, e.expected = b.expected, e.dotted_rule = i.dotted_rule, e.first = i.first, e.object = i.object, e.action = i.action, e.other = i.other,
             e.value = if_else(b.child_role == role::object, i.object, if_else(b.child_role == role::action, i.action, if_else(b.child_role == role::other, i.other, unbound)))),
    from(e, q).when(q.head == e.expected && is_same_or_unbound(e.value, q.object))
        .set(i.dotted_rule = q.dotted_rule, i.first = e.last, i.last = e.last, i.object = bound_value(e.value, q.object), i.action = q.action, i.other = q.other),
    from(w, x).when(x.word == w.word)
        .set(p.first = w.first, p.last = next_position(w.first), p.category = x.category, p.value = x.value, p.action = unbound, p.other = unbound),
    from(i, b).when(b.dotted_rule == i.dotted_rule && b.expected == symbol::end)
        .set(p.first = i.first, p.last = i.last, p.category = b.head, p.value = i.object, p.action = i.action, p.other = i.other),
    from(e, p, b).when(p.first == e.last && p.category == e.expected && is_same_or_unbound(e.value, p.value) && b.dotted_rule == e.dotted_rule)
        .set(i.dotted_rule = next_position(e.dotted_rule), i.first = e.first, i.last = p.last,
             i.object = if_else(b.child_role == role::object, p.value, e.object), i.action = if_else(b.child_role == role::action, p.value, e.action),
             i.other = if_else(b.child_role == role::other, p.value, if_else(b.child_role == role::first_position, p.first, e.other))),
    from(e, p, b, m).when(p.first == e.last && p.category == e.expected && m.object == p.value && m.expected == e.value && b.dotted_rule == e.dotted_rule)
        .set(i.dotted_rule = next_position(e.dotted_rule), i.first = e.first, i.last = p.last,
             i.object = if_else(b.child_role == role::object, p.value, e.object), i.action = if_else(b.child_role == role::action, p.value, e.action),
             i.other = if_else(b.child_role == role::other, p.value, if_else(b.child_role == role::first_position, p.first, e.other))),
    from(e, x).when(x.category == e.expected && is_same_or_unbound(e.value, x.value))
        .set(n.position = e.last, n.word = x.word),
    from(e, x, m).when(x.category == e.expected && m.object == x.value && m.expected == e.value)
        .set(n.position = e.last, n.word = x.word),

    from(z, p).when(p.category == symbol::take_command && p.last == z.position)
        .set(d.verb = command_verb::take, d.object = p.value, d.action = unbound, d.suspect = unbound, d.victim = unbound),
    from(z, p).when(p.category == symbol::ask_command && p.last == z.position)
        .set(d.verb = command_verb::ask, d.object = p.value, d.action = p.action, d.suspect = unknown_person, d.victim = p.other),
    from(z, p, s).when(p.category == symbol::tell_command && p.last == z.position && s.first == p.other && s.category == symbol::statement && s.last == p.last)
        .set(d.verb = command_verb::tell, d.object = p.value, d.action = s.action, d.suspect = s.value, d.victim = s.other),

    from(a).when(a.verb == command_verb::tell)
        .set(c.who = a.object, c.action = a.action, c.suspect = a.suspect, c.victim = a.victim, c.teller = player),
    from(a, c).when(a.verb == command_verb::ask && c.who == a.object && c.action == a.action && c.victim == a.victim)
        .set(y.who = c.who, y.suspect = c.suspect),
};

constexpr bool is_same_text(const char* first, const char* last, const char* text)
{
    while (first != last && *text && *first == *text)
        first++, text++;
    return first == last && !*text;
}
constexpr const char* find_word_end(const char* text)
{
    while (*text && *text != ' ')
        text++;
    return text;
}
constexpr u64 find_word(const char* first, const char* last)
{
    u64 word = 0;
    while (word != std::size(vocabulary) && !is_same_text(first, last, vocabulary[word]))
        word++;
    return word;
}
constexpr void run_until_no_new_rows(game& g, bool is_compiled)
{
    while (g.commit())
        if (is_compiled)
            [&]<usize... R>(std::index_sequence<R...>) { (run_compiled<rules, R>(&g), ...); }(std::make_index_sequence<std::size(rules)>{});
        else
            for (const rule& each_rule : rules)
                run(&g, each_rule);
}
constexpr void add_grammar(game& g)
{
    for (u64 k = 0; k < std::size(productions); k++)
    {
        const auto& [head, when, body, object] = productions[k];
        u64 dotted_rule = k * body.size();
        g.production_rows.add({when, head, dotted_rule, object});
        for (const auto& [expected, child_role] : body)
        {
            g.bodies.add({dotted_rule++, expected, child_role, head});
            if (expected == symbol::end)
                break;
        }
        if (head == symbol::take_command || head == symbol::tell_command || head == symbol::ask_command)
            g.items.add({k * body.size(), 0, 0, unbound, unbound, unbound});
    }
    for (const auto& [text, category, value] : known_words)
        g.lexicon.add({category, find_word(text, find_word_end(text)), value});
}
constexpr object_row<plain> known_objects[] = {
    {alice, true, true, false}, {bob, true, true, true}, {carol, true, true, false}, {dave, true, true, true}, {unknown_person, true, true, false},
    {red_box, false, true, true}, {blue_box, false, false, false}, {key_in_box, false, true, false}, {key_in_chest, false, true, true}, {chest, false, true, true}, {letter, false, true, false},
};
constexpr content_row<plain> known_contents[] = {
    {player, key_in_box, red_box}, {player, red_box, chest}, {player, key_in_chest, chest}, {bob, key_in_chest, red_box}, {bob, letter, red_box},
};
constexpr claim_row<plain> known_claims[] = {{player, killed, dave, carol, player}, {bob, killed, alice, carol, bob}};
constexpr void add_facts(game& g)
{
    for (const auto& each_object : known_objects)
        g.objects.add(each_object);
    for (const auto& each_claim : known_claims)
        g.claims.add(each_claim);
    for (const auto& each_content : known_contents)
        g.believed_contents.add(each_content);
}
constexpr void add_people(game& g, u64 num_people)
{
    for (u64 k = 0; k < num_people; k++)
    {
        g.objects.add({first_extra_person + k, true, true, false});
        g.lexicon.add({symbol::name, std::size(vocabulary) + 1 + k, first_extra_person + k});
    }
}
constexpr std::unique_ptr<game> make_game(u64 num_extra_people = 0)
{
    auto g = std::make_unique<game>();
    add_grammar(*g);
    add_facts(*g);
    add_people(*g, num_extra_people);
    return g;
}
constexpr void type_words(game& g, const char* text, bool is_compiled, bool is_run_after_each_word)
{
    for (auto* first = text; *first; )
    {
        if (is_run_after_each_word)
            run_until_no_new_rows(g, is_compiled);
        auto* last = find_word_end(first);
        g.words.add({g.num_words++, find_word(first, last)});
        first = *last ? last + 1 : last;
    }
    run_until_no_new_rows(g, is_compiled);
}
constexpr void end_sentence(game& g, bool is_compiled)
{
    g.sentence_ends.add({g.num_words});
    run_until_no_new_rows(g, is_compiled);
}
constexpr void accept_command(game& g, const command_row<plain>& command, bool is_compiled)
{
    g.accepted_commands.add(command);
    run_until_no_new_rows(g, is_compiled);
}
constexpr u64 count_understood_words(const game& g)
{
    u64 count = 0;
    for (usize k = 0; k < g.items.count; k++)
        if (g.items.rows[k].last > count)
            count = g.items.rows[k].last;
    return count;
}
constexpr bool has_next_words(const game& g, const char* expected)
{
    u64 position = count_understood_words(g);
    for (usize k = 0; k < g.next_words.count; k++)
        if (auto& row = g.next_words.rows[k]; row.position == position)
        {
            auto* last = find_word_end(expected);
            if (!is_same_text(expected, last, vocabulary[row.word]))
                return false;
            expected = *last ? last + 1 : last;
        }
    return !*expected;
}
constexpr bool has_same_rows(const auto& t1, const auto& t2)
{
    if (t1.count != t2.count)
        return false;
    for (usize k = 0; k < t1.count; k++)
        if (as_tuple(t1.rows[k]) != as_tuple(t2.rows[k]))
            return false;
    return true;
}
constexpr bool has_same_phrases(const game& g1, const game& g2)
{
    return has_same_rows(g1.items, g2.items) && has_same_rows(g1.expected_symbols, g2.expected_symbols) &&
           has_same_rows(g1.phrases, g2.phrases);
}
constexpr bool has_claim(const game& g, const claim_row<plain>& claim)
{
    for (usize k = 0; k < g.claims.count; k++)
        if (as_tuple(g.claims.rows[k]) == as_tuple(claim))
            return true;
    return false;
}

struct sentence { const char* text; u64 num_understood_words; const char* next_words; usize num_commands = 0; command_row<plain> last_command{}; };
constexpr const char* thing_words = "the red small box key chest";
constexpr const char* person_words = "the alice bob carol somebody man baker";
constexpr sentence sentences[] = {
    {"",                                            0, "tell ask take"},
    {"take",                                        1, thing_words},
    {"take the",                                    2, "red small box key chest"},
    {"take the red",                                3, "red small box"},
    {"take the red box",                            4, "in", 1, {command_verb::take, red_box, 0, 0, 0}},
    {"take the blue box",                           2, "red small box key chest"},
    {"take box",                                    2, "in", 1, {command_verb::take, red_box, 0, 0, 0}},
    {"take the chest",                              3, "", 1, {command_verb::take, chest, 0, 0, 0}},
    {"take the key",                                3, "in", 2, {command_verb::take, key_in_chest, 0, 0, 0}},
    {"take the key in",                             4, "the red small box chest"},
    {"take the key in the red box",                 7, "in", 1, {command_verb::take, key_in_box, 0, 0, 0}},
    {"take the letter",                             2, "red small box key chest"},
    {"take the key in the box in the chest",        9, "in", 1, {command_verb::take, key_in_box, 0, 0, 0}},
    {"take alice in bob",                           1, thing_words},
    {"take take box",                               1, thing_words},
    {"tell",                                        1, "the bob man"},
    {"tell alice that bob killed carol",            1, "the bob man"},
    {"tell bob",                                    2, "that the alice bob carol somebody man baker"},
    {"tell bob that",                               3, person_words},
    {"tell bob who killed carol",                   2, "that the alice bob carol somebody man baker"},
    {"tell bob that alice killed the gorilla",      6, "man baker"},
    {"tell bob that alice killed carol",            6, "", 1, {command_verb::tell, bob, killed, alice, carol}},
    {"tell bob alice murdered the baker",           6, "", 1, {command_verb::tell, bob, killed, alice, carol}},
    {"tell bob that the baker was killed by alice", 9, "", 1, {command_verb::tell, bob, killed, alice, carol}},
    {"tell bob somebody robbed the baker",          6, "", 1, {command_verb::tell, bob, robbed, unknown_person, carol}},
    {"tell bob the man robbed carol",               6, "", 2, {command_verb::tell, bob, robbed, dave, carol}},
    {"tell bob the man who",                        5, "killed murdered"},
    {"tell bob the man who killed",                 6, "the carol baker"},
    {"tell bob the man who killed carol robbed alice", 9, "", 1, {command_verb::tell, bob, robbed, dave, alice}},
    {"tell the man who killed carol that alice robbed bob", 10, "", 1, {command_verb::tell, dave, robbed, alice, bob}},
    {"ask bob who",                                 3, "killed murdered robbed"},
    {"ask bob who killed carol",                    5, "", 1, {command_verb::ask, bob, killed, unknown_person, carol}},
};

struct check { const char* name; bool is_ok; };
constexpr bool is_understood(const sentence& each, bool is_compiled, auto&& report)
{
    auto g = make_game(), typed_at_once = make_game(), with_more_people = make_game(200);
    type_words(*g, each.text, is_compiled, true);
    type_words(*typed_at_once, each.text, is_compiled, false);
    type_words(*with_more_people, each.text, is_compiled, false);
    bool is_same = has_same_phrases(*g, *typed_at_once) && has_same_rows(g->next_words, typed_at_once->next_words);
    bool is_same_with_more_people = has_same_phrases(*g, *with_more_people), has_words = has_next_words(*g, each.next_words);
    u64 num_understood_words = count_understood_words(*g);
    end_sentence(*g, is_compiled);

    const auto& commands = g->commands;
    const auto& expected = each.last_command;
    bool has_commands = commands.count == each.num_commands && (!commands.count || as_tuple(commands.rows[commands.count - 1]) == as_tuple(expected));
    bool has_no_effect_yet = g->claims.count == std::size(known_claims) && !g->replies.count;
    bool has_effect = true;
    if (has_commands && commands.count)
    {
        accept_command(*g, commands.rows[commands.count - 1], is_compiled);
        bool is_told = expected.verb == command_verb::tell, is_asked = expected.verb == command_verb::ask;
        has_effect = g->claims.count == std::size(known_claims) + is_told && g->replies.count == is_asked;
        if (is_told)
            has_effect &= has_claim(*g, {expected.object, expected.action, expected.suspect, expected.victim, player});
        if (is_asked)
            has_effect &= g->replies.rows[0].who == bob && g->replies.rows[0].suspect == alice;
    }
    const check checks[] = {
        {"same rows when typed word by word", is_same}, {"same phrases when more people are known", is_same_with_more_people},
        {"next words", has_words}, {"understood words", num_understood_words == each.num_understood_words},
        {"commands", has_commands}, {"no effect before a command is accepted", has_no_effect_yet}, {"effect of the accepted command", has_effect},
    };
    bool is_ok = true;
    for (const auto& each_check : checks)
        is_ok &= each_check.is_ok;
    report(*g, checks, is_ok);
    return is_ok;
}

int main()
{
    int num_failed = 0;
    for (const auto& each : sentences)
        for (bool is_compiled : {false, true})
            num_failed += !is_understood(each, is_compiled, [&](const game& g, const auto& checks, bool is_ok) {
                if (is_ok && is_compiled)
                    return;
                std::printf("%-3s %-52s %zu commands, %zu items, %zu expected, %zu phrases; next:", is_ok ? "ok" : "BAD", each.text,
                            g.commands.count, g.items.count, g.expected_symbols.count, g.phrases.count);
                for (usize k = 0; k < g.next_words.count; k++)
                    if (g.next_words.rows[k].position == count_understood_words(g))
                        std::printf(" %s", vocabulary[g.next_words.rows[k].word]);
                std::puts("");
                for (const auto& each_check : checks)
                    if (!each_check.is_ok)
                        std::printf("      wrong: %s\n", each_check.name);
            });
    std::printf("%d failed\n", num_failed);
    return num_failed != 0;
}
