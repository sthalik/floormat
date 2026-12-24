enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
template<template<typename, usize> typename F> struct identified_row { F<u64, 0> who; F<u64, 1> unknown; F<u64, 2> person; F<source, 3> from; F<u64, 4> teller; };
struct social
{
    table<claim_row> claims;
    table<friend_row> acquainted;
    table<identified_row> identified;
    constexpr bool can_tell(u64 a, u64 b, u64 s) const { return b != s && (a * 7 + b * 3 + s) % 5 != 0; }
};
struct critter_list { std::array<u64, 3> v; constexpr auto begin() const { return v.begin(); } constexpr auto end() const { return v.end(); } };
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr cpp_function critters_near = without_new_values([](const social&, u64 a) { return critter_list{{a % 12 + 1, (a + 4) % 12 + 1, (a + 7) % 12 + 1}}; });
constexpr auto c = row_of<&social::claims>();
constexpr auto k = row_of<&social::claims>();
constexpr auto n = row_of<&social::claims>();
constexpr auto a = row_of<&social::acquainted>();
constexpr auto b = row_of<&social::acquainted>();
constexpr auto i = row_of<&social::identified>();
constexpr auto near = each(critters_near(c.who));
constexpr auto tell(const auto& listener, const auto& when, const auto&... rows)
{
    return from(rows...).when(when && can_tell(c.who, listener, c.suspect))
        .set(n.who = listener, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who);
}
constexpr auto is_eyewitness = c.from == source::sight;
constexpr RULES
    tell(a.other, is_eyewitness && a.who == c.who, c, a),
    tell(a.other, is_eyewitness && a.who == c.who && !any(k, k.who == a.other && k.event == c.event), c, a),
    tell(b.other, is_eyewitness && a.who == c.who && b.who == a.other && b.other != c.who, c, a, b),
    tell(near, is_eyewitness && near != c.who, c, near),
    from(c, i).when(i.who == c.who && i.unknown == c.suspect)
        .set(n.who = c.who, n.event = c.event, n.suspect = i.person, n.from = i.from, n.teller = i.teller)
};
