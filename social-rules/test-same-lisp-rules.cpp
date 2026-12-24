// Runs rules written in Lisp and the same rules written in C++ on random worlds, and compares the rows.
#include "lisp-world.hpp"
#include "lisp-heap-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

namespace lisp = floormat::lisp;

constexpr char lisp_text[] = R"(
    ; an eyewitness tells a friend
    (<- (claims $l $event $suspect [$t])
        (claims $t $event $suspect [])
        (acquainted $t $l))
    ; so does anybody else, with the conditions in another order
    (<- (claims $l $event $suspect [$t $x])
        (!= $l $x)
        (acquainted $t $l)
        (claims $t $event $suspect [$x]))
    ; too long a list adds no row
    (<- (claims $l $event $suspect [$t . $earlier])
        (enemies $t $l)
        (claims $t $event $suspect $earlier))
    (<- (claims $l $event $suspect [$t . $earlier])
        (claims $t $event $suspect $earlier)
        (not (enemies $t $suspect))
        (acquainted $t $l)
        (not (member $l $earlier)))
    (<- (doubted $who $event $first)
        (claims {event $event who $who tellers [$first . $rest] . $_})
        (member player $rest))
    (<- (heard_twice $who $event $x)
        (claims $who $event $_ [$x])
        (claims $who $event $_ [$_ $x]))
    (<- (doubted $a 2 $a)
        (enemies $a $a)
        (can_tell $a player $a))
    ; the table in (not …) is searched by its first column, then without one
    (<- (doubted $a $event $b)
        (claims $a $event $b $_)
        (not (acquainted $a $b)))
    (<- (doubted $a $event $b)
        (claims $b $event $a $_)
        (not (claims {event $event suspect $b . $_})))
    (<- (heard_twice $a $event $a)
        (claims $a $event $_ [player])
        (not (claims $_ $event $a [$_ . $_])))
    ; the tellers of two different claims are the same list
    (<- (heard_twice $a 3 $b)
        (claims $a $_ $_ $list)
        (claims $b $_ $_ $list)
        (acquainted $a $b))
    ; one claim's list is the rest of the other's
    (<- (heard_twice $a 5 $b)
        (claims $a $_ $_ [$_ . $list])
        (claims $b $_ $_ $list))
    (<- (heard_twice $a 6 $b)
        (claims $b $_ $_ $list)
        (claims $a $_ $_ [$_ . $list]))
    (assume-termination
        (<- (acquainted $n $who)
            (acquainted $who $_)
            (in $n (neighbours_of $who))
            (not (can_tell $n player $n))))
    ; $b is known from a table, so the list only confirms it
    (<- (enemies $b $a)
        (enemies $a $b)
        (in $b (neighbours_of $a)))
    (<- (heard_twice (smaller_id (smaller_id $a $b) player) 4 $m)
        (acquainted $a $b)
        (in $n (neighbours_of $b))
        (in $m (neighbours_of $n)))
    (<- (feelings $who angry #t #\b -2)
        (feelings $who calm #f $_ $_)
        (enemies $who $_))
    (<- (feelings $who $m $d $c -1)
        (feelings $x $m $d $c -2)
        (= $m angry)
        (not (= $c #\a))
        (acquainted $x $who)
        (not (!= $d #t)))
    (<- (acquainted $a $b)
        (feelings $a $m $_ $c $s)
        (feelings $b $m $_ $c $s)
        (!= $a $b))
    (assume-termination
        (<- (claims $who (next_event $event) $_s [])
            (claims $who $event $_s $_)
            (not (claims $_ (next_event $event) $_ $_))
            (= $event 1)))
)";
constexpr auto lisp_tree = lisp::read_literal(lisp_text);
constexpr auto lisp_rules = lisp::make_rules<names, lisp_tree>();

constexpr auto claim = row_of<&social::claims>();
constexpr auto other_claim = row_of<&social::claims>();
constexpr auto friends = row_of<&social::acquainted>();
constexpr auto foes = row_of<&social::enemies>();
constexpr auto doubt = row_of<&social::doubted>();
constexpr auto echo = row_of<&social::heard_twice>();
constexpr auto feeling = row_of<&social::feelings>();
constexpr auto other_feeling = row_of<&social::feelings>();
constexpr auto friends_neighbour = each(neighbours_of(friends.who));
constexpr auto foes_neighbour = each(neighbours_of(foes.who));
constexpr auto near = each(neighbours_of(friends.other));
constexpr auto near_near = each(neighbours_of(near));

constexpr auto tell(const auto& listener, const auto& tellers_teller, const auto& when, const auto&... rows)
{
    return from(claim, rows...).when(when)
        .set(other_claim.who = listener, other_claim.event = claim.event, other_claim.suspect = claim.suspect,
             other_claim.teller = claim.who, other_claim.tellers_teller = tellers_teller);
}
constexpr auto is_eyewitness = claim.teller == nobody;
constexpr auto is_secondhand = claim.teller != nobody && claim.tellers_teller == nobody;
constexpr auto is_rest_of_list = claim.teller != nobody && other_claim.teller == claim.tellers_teller && other_claim.tellers_teller == nobody;
constexpr rule cpp_rules[]{
    tell(friends.other, nobody, is_eyewitness && friends.who == claim.who, friends),
    tell(friends.other, claim.teller, is_secondhand && friends.who == claim.who && friends.other != claim.teller, friends),
    tell(foes.other, claim.teller, foes.who == claim.who && claim.tellers_teller == nobody, foes),
    tell(friends.other, claim.teller,
         claim.tellers_teller == nobody && friends.who == claim.who && friends.other != claim.teller
             && !any(foes, foes.who == claim.who && foes.other == claim.suspect), friends),
    from(claim).when(claim.tellers_teller == player)
        .set(doubt.who = claim.who, doubt.event = claim.event, doubt.person = claim.teller),
    from(claim, other_claim)
        .when(is_secondhand && other_claim.who == claim.who && other_claim.event == claim.event && other_claim.tellers_teller == claim.teller)
        .set(echo.who = claim.who, echo.event = claim.event, echo.person = claim.teller),
    from(foes).when(foes.who == foes.other && foes.who != player)
        .set(doubt.who = foes.who, doubt.event = u32{2}, doubt.person = foes.who),
    from(claim).when(!any(friends, friends.who == claim.who && friends.other == claim.suspect))
        .set(doubt.who = claim.who, doubt.event = claim.event, doubt.person = claim.suspect),
    from(claim).when(!any(other_claim, other_claim.event == claim.event && other_claim.suspect == claim.who))
        .set(doubt.who = claim.suspect, doubt.event = claim.event, doubt.person = claim.who),
    from(claim)
        .when(claim.teller == player && claim.tellers_teller == nobody
              && !any(other_claim, other_claim.event == claim.event && other_claim.suspect == claim.who && other_claim.teller != nobody))
        .set(echo.who = claim.who, echo.event = claim.event, echo.person = claim.who),
    from(claim, other_claim, friends)
        .when(claim.teller == other_claim.teller && claim.tellers_teller == other_claim.tellers_teller
              && friends.who == claim.who && friends.other == other_claim.who)
        .set(echo.who = claim.who, echo.event = u32{3}, echo.person = other_claim.who),
    from(claim, other_claim).when(is_rest_of_list)
        .set(echo.who = claim.who, echo.event = u32{5}, echo.person = other_claim.who),
    from(claim, other_claim).when(is_rest_of_list)
        .set(echo.who = claim.who, echo.event = u32{6}, echo.person = other_claim.who),
    from(friends, friends_neighbour).when(friends_neighbour == player)
        .set(friends.who = player, friends.other = friends.who),
    from(foes, foes_neighbour).when(foes_neighbour == foes.other)
        .set(foes.who = foes.other, foes.other = foes.who),
    from(friends, near, near_near).when(friends.who != nobody)
        .set(echo.who = smaller_id(player, smaller_id(friends.other, friends.who)), echo.event = u32{4}, echo.person = near_near),
    from(feeling, foes).when(feeling.feeling == mood::calm && !(feeling.is_drunk == true) && foes.who == feeling.who)
        .set(feeling.who = feeling.who, feeling.feeling = mood::angry, feeling.is_drunk = true, feeling.initial = U'b', feeling.strength = i8{-2}),
    from(feeling, friends)
        .when(feeling.strength == i8{-2} && feeling.feeling == mood::angry && feeling.initial != U'a' && feeling.is_drunk == true
              && friends.who == feeling.who)
        .set(feeling.who = friends.other, feeling.feeling = mood::angry, feeling.is_drunk = true, feeling.initial = feeling.initial,
             feeling.strength = i8{-1}),
    from(feeling, other_feeling)
        .when(feeling.feeling == other_feeling.feeling && feeling.initial == other_feeling.initial
              && feeling.strength == other_feeling.strength && feeling.who != other_feeling.who)
        .set(friends.who = feeling.who, friends.other = other_feeling.who),
    from(claim).when(claim.event == u32{1} && !any(other_claim, other_claim.event == u32{2}))
        .set(claim.who = claim.who, claim.event = u32{2}, claim.suspect = claim.suspect, claim.teller = nobody, claim.tellers_teller = nobody),
};
constexpr u32 num_rules = std::size(cpp_rules);
static_assert(num_rules == lisp_rules.size());

struct random_numbers
{
    u64 state;
    u64 number_below(u64 limit)
    {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return (state >> 33) % limit;
    }
    u64 next_person() { return number_below(9) + 1; }
};
static void fill_world(social& w, random_numbers& random)
{
    for (u64 i = random.number_below(12); i--; )
    {
        u64 list_size = random.number_below(3);
        w.claims.add({random.next_person(), u32(random.number_below(3)), random.next_person(),
                      list_size > 0 ? random.next_person() : 0, list_size > 1 ? random.next_person() : 0});
    }
    for (u64 i = random.number_below(12); i--; )
        w.acquainted.add({random.next_person(), random.next_person()});
    for (u64 i = random.number_below(12); i--; )
        w.enemies.add({random.next_person(), random.next_person()});
    for (u64 i = random.number_below(24); i--; )
        w.feelings.add({random.next_person(), mood(random.number_below(3)), bool(random.number_below(2)),
                        char32_t(U'a' + random.number_below(2)), i8(random.number_below(4) - 2)});
    w.commit();
}
template<typename T> static bool has_same_rows(const T& a, const T& b)
{
    if (a.count != b.count || a.latest_count != b.latest_count)
        return false;
    for (usize i = 0; i < a.count; i++)
        if (as_tuple(a.rows[i]) != as_tuple(b.rows[i]))
            return false;
    return true;
}
static bool is_same_world(const social& a, const social& b)
{
    return has_same_rows(a.claims, b.claims) && has_same_rows(a.acquainted, b.acquainted) && has_same_rows(a.enemies, b.enemies)
        && has_same_rows(a.doubted, b.doubted) && has_same_rows(a.heard_twice, b.heard_twice) && has_same_rows(a.feelings, b.feelings);
}

int main()
{
    constexpr u32 num_worlds = 6000, max_runs_per_world = 3;
    auto heap_rules = lisp::read_rules({lisp_text, sizeof(lisp_text) - 1}, "rules.lisp"_s, {names.data(), names.size()});
    if (heap_rules.has_error() || heap_rules.rules.size() != num_rules)
    {
        std::printf("%.*s\n", int(heap_rules.error.size()), heap_rules.error.data());
        return 1;
    }
    std::array<u32, num_rules> num_worlds_with_new_rows{};
    u32 num_differences = 0;
    for (u32 seed = 0; seed < num_worlds; seed++)
    {
        random_numbers random{seed * 0x9E3779B97F4A7C15u};
        // Half of the worlds run a single rule, because other rules could hide what it does.
        u32 single_rule = seed % num_rules;
        u64 enabled_rules = seed / num_rules % 2 ? u64{1} << single_rule : random.number_below(u64{1} << num_rules);
        std::array<social, 4> worlds;
        for (auto& w : worlds)
        {
            auto same_numbers = random;
            fill_world(w, same_numbers);
        }
        for (u32 i = 0; i < max_runs_per_world && worlds[0].has_new_rows(); i++)
        {
            [&]<usize... R>(std::index_sequence<R...>) {
                ([&] {
                    if (enabled_rules >> R & 1)
                    {
                        run(&worlds[0], cpp_rules[R]);
                        run(&worlds[1], lisp_rules[R]);
                        run_compiled<lisp_rules, R>(&worlds[2]);
                        run(&worlds[3], heap_rules.rules[R]);
                    }
                }(), ...);
            }(std::make_index_sequence<num_rules>{});
            for (auto& w : worlds)
                w.commit();
            if (enabled_rules == u64{1} << single_rule && !i)
                num_worlds_with_new_rows[single_rule] += worlds[0].has_new_rows();
            for (u32 j = 1; j < worlds.size(); j++)
                if (!is_same_world(worlds[0], worlds[j]))
                {
                    if (num_differences++ < 10)
                        std::printf("seed %u, run %u, rules %lx: world %u differs\n", seed, i, (unsigned long)enabled_rules, j);
                }
        }
    }
    std::printf("%u differences\nworlds where a single rule added rows:", num_differences);
    bool has_idle_rule = false;
    for (u32 count : num_worlds_with_new_rows)
    {
        std::printf(" %u", count);
        has_idle_rule |= !count;
    }
    std::puts("");
    return num_differences || has_idle_rule;
}
