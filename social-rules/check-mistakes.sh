cd "$(dirname "$0")"; out=$(mktemp -d)
. ./include-flags.sh
rows='enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct critter_list { std::array<u64, 2> v; constexpr auto begin() const { return v.begin(); } constexpr auto end() const { return v.end(); } };
struct social { table<claim_row> claims; table<friend_row> acquainted; };
constexpr cpp_function can_tell = [](const social&, u64 a, u64 b, u64 s) { return a != b && b != s; };
constexpr cpp_function critters_near = [](const social&, u64 a) { return critter_list{{a, a + 1}}; };
constexpr auto c = row_of<&social::claims>(); constexpr auto k = row_of<&social::claims>(); constexpr auto n = row_of<&social::claims>(); constexpr auto a = row_of<&social::acquainted>(); constexpr auto z = row_of<&social::acquainted>();'
F='from(c, a)'; W='c.from == source::sight && a.who == c.who && !any(k, k.who == a.other && k.event == c.event) && can_tell(c.who, a.other, c.suspect)'
A='n.who = a.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who'
try_rule() {
    name=$1; from=$2; when=$3; set=$4
    for engine in operator-tree typed-expressions; do
        f=$out/$engine-$name
        if [ $engine = operator-tree ]; then use='constexpr rule rules[] = {R}; constexpr int f() { social w; run_compiled<rules, 0>(&w); return 0; }'; else use='constexpr auto rules = std::tuple{R}; constexpr int f() { social w; run_rules<rules>(w); return 0; }'; fi
        { echo "#include \"$engine.hpp\""; echo "$rows"; echo "#define R $from.when($when).set($set)"; echo "$use static_assert(f() == 0);"; } > "$f.cpp"
        timeout 60 clang++ $include_flags -std=c++26 -fno-rtti -I. -fsyntax-only -Wno-missing-braces -Wno-undefined-internal -ferror-limit=1 "$f.cpp" > "$f.log" 2>&1; x=$?
        message=$(grep -m1 -oE "static assertion failed[^:]*: .*|no member named.*|call to consteval function.*|value of type.*|error: .*" "$f.log" | sed 's/static assertion failed.*[^:]: //' | cut -c1-90)
        inner=$(grep -m1 -oE 'rule_error\("[^"]*"\)' "$f.log")
        echo "$name | $engine | $([ $x = 0 ] && echo COMPILES || echo "$(wc -l < "$f.log") lines") | $message $inner"
    done
}
try_rule 00-correct "$F" "$W" "$A" &
try_rule 01-misspelt-column "$F" "${W/a.who/a.whoo}" "$A" &
try_rule 02-event-with-critter "$F" "${W/a.who/c.event}" "$A" &
try_rule 03-number-in-enum "$F" "${W/source::sight/1u}" "$A" &
try_rule 04-argument-type "$F" "${W/can_tell(c.who/can_tell(c.event}" "$A" &
wait
try_rule 05-unlisted-in-condition "$F" "${W/can_tell(c.who/can_tell(z.who}" "$A" &
try_rule 06-unlisted-in-result "$F" "$W" "${A/a.other/z.other}" &
try_rule 07-column-left-out "$F" "$W" "${A%, n.teller*}" &
try_rule 08-column-twice "$F" "$W" "${A/n.teller/n.suspect}" &
try_rule 09-two-tables "$F" "$W" "${A/n.teller/z.who}" &
wait
