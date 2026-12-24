#include <concepts>
#include <array>
#include <tuple>
#include <compare>
#include <cstdint>
#include <algorithm>
#include <utility>
using u64 = std::uint64_t; using u32 = std::uint32_t; using usize = std::size_t;
template<typename T, usize I, typename Tag> struct var { using type = T; };
template<typename... Ts, typename Tag = decltype([]{})> constexpr auto vars() {
  return []<usize... I>(std::index_sequence<I...>) { return std::tuple<var<Ts, I, Tag>...>{}; }(std::index_sequence_for<Ts...>{}); }
struct anything_t {}; constexpr anything_t anything{};
template<typename T> constexpr bool is_var = false;
template<typename T, usize I, typename Tag> constexpr bool is_var<var<T, I, Tag>> = true;
template<typename V> struct binding { typename V::type value; };
template<typename Env, typename A> constexpr bool is_known = !is_var<A> || std::is_base_of_v<binding<A>, Env>;
template<typename Env, typename V> struct with : Env, binding<V> {};
struct env {};
template<typename V> constexpr auto bound(const binding<V>& b) { return b.value; }
template<typename Env, typename A> constexpr auto value_of(const Env& e, A a) { if constexpr (is_var<A>) return bound<A>(e); else return a; }
template<typename Row> constexpr auto columns(const Row& r) { const auto& [...c] = r; return std::make_tuple(c...); }
template<typename G> struct negated { G goal; };
template<typename Tab, typename... As> struct table_goal { const Tab* t; std::tuple<As...> args; constexpr auto operator!() const { return negated{*this}; } };
template<typename A> struct value_type { using type = A; };
template<typename T, usize I, typename Tag> struct value_type<var<T, I, Tag>> { using type = T; };
template<typename R, typename... As> consteval void check_columns() {
  using C = decltype(columns(std::declval<const R&>())); static_assert(sizeof...(As) == std::tuple_size_v<C>, "a goal needs one argument per column");
  if constexpr (sizeof...(As) == std::tuple_size_v<C>) []<usize... I>(std::index_sequence<I...>) {
    static_assert(((std::is_same_v<As, anything_t> || std::is_same_v<typename value_type<As>::type, std::tuple_element_t<I, C>>) && ...), "an argument has another type than its column"); }(std::index_sequence_for<As...>{}); }
template<typename T> struct exactly { template<std::same_as<T> U> operator U() const; };
template<typename V> struct yield_probe { void operator()(std::same_as<typename V::type> auto) const; };
template<typename R, usize N> struct table {
  std::array<R, N> rows{}, fresh{}; usize count = 0, fresh_count = 0;
  static constexpr void put(std::array<R, N>& a, usize& n, R r) { auto b = a.data(), e = b + n, p = std::lower_bound(b, e, r);
    if (p != e && *p == r) return; std::move_backward(p, e, e + 1); *p = r; n++; }
  constexpr void insert(R r) { put(rows, count, r); }
  std::array<R, N> latest{}; usize latest_count = 0;
  constexpr void add(R r) { put(fresh, fresh_count, r); }
  constexpr void commit() { latest_count = 0; for (usize i = 0; i < fresh_count; i++) { auto n = count; insert(fresh[i]); if (count != n) latest[latest_count++] = fresh[i]; } fresh_count = 0; }
  template<typename... As> constexpr auto operator()(As... as) const { check_columns<R, As...>(); return table_goal<table, As...>{this, {as...}}; }
};
template<typename F, typename... As> struct test_goal { F f; std::tuple<As...> args; };
template<typename F> struct cpp_test { F f; template<typename... As> constexpr auto operator()(As... as) const { static_assert(std::is_invocable_v<const F&, exactly<typename value_type<As>::type>...>, "an argument has another type than the function's parameter"); return test_goal<F, As...>{f, {as...}}; } };
template<typename F, typename V, typename... As> struct rows_goal { F f; std::tuple<As...> args; };
template<typename F> struct cpp_rows { F f; template<typename V, typename... As> constexpr auto operator()(V, As... as) const { static_assert(std::is_invocable_v<const F&, yield_probe<V>, exactly<typename value_type<As>::type>...>, "an argument has another type than the function's parameter"); return rows_goal<F, V, As...>{f, {as...}}; } };
template<usize I, typename E, typename C, typename Args, typename K> constexpr void match(const E& e, const C& c, const Args& args, K&& k) {
  if constexpr (I == std::tuple_size_v<C>) k(e);
  else { using A = std::tuple_element_t<I, Args>;
    if constexpr (std::is_same_v<A, anything_t>) match<I + 1>(e, c, args, k);
    else if constexpr (!is_known<E, A>) match<I + 1>(with<E, A>{e, {std::get<I>(c)}}, c, args, k);
    else if (std::get<I>(c) == value_of(e, std::get<I>(args))) match<I + 1>(e, c, args, k); } }
template<typename G> struct latest_rows { G goal; };
template<typename R> constexpr u64 first_of(const R& r) { const auto& [c, ...rest] = r; return u64(c); }
template<typename R> constexpr std::pair<usize, usize> find_first(const R* b, usize n, u64 v) { auto f = std::partition_point(b, b + n, [&](auto& r) { return first_of(r) < v; }); auto l = f; while (l != b + n && first_of(*l) == v) ++l; return {usize(f - b), usize(l - b)}; }
template<typename G> using type_of = std::type_identity<G>;
template<typename E, typename... As> constexpr bool are_known = (is_known<E, As> && ...);
template<typename E, typename A> constexpr bool is_searchable = is_known<E, A> && !std::is_same_v<A, anything_t>;
template<typename E, typename G> consteval int rank(type_of<latest_rows<G>>) { return -1; }
template<typename E, typename T, typename A, typename... As> consteval int rank(type_of<table_goal<T, A, As...>>) { return is_searchable<E, A> ? 1 : 3; }
template<typename E, typename T, typename... As> consteval int rank(type_of<negated<table_goal<T, As...>>>) { return are_known<E, As...> ? 0 : 9; }
template<typename E, typename F, typename... As> consteval int rank(type_of<test_goal<F, As...>>) { return are_known<E, As...> ? 0 : 9; }
template<typename E, typename F, typename V, typename... As> consteval int rank(type_of<rows_goal<F, V, As...>>) { return are_known<E, As...> ? 2 : 9; }
template<typename E, u32 Done, typename... Gs> consteval usize next_goal(type_of<std::tuple<Gs...>>) { int r[]{rank<E>(type_of<Gs>{})...}; usize best = sizeof...(Gs);
  for (usize i = 0; i < sizeof...(Gs); i++) if (!(Done >> i & 1) && r[i] != 9 && (best == sizeof...(Gs) || r[i] < r[best])) best = i; return best; }
struct solver {
  template<typename E, typename R, typename A, typename... As, typename K> static constexpr void each_row(const E& e, const R* rows, usize n, const std::tuple<A, As...>& args, K&& k) {
    std::pair<usize, usize> f{0, n}; if constexpr (is_searchable<E, A>) f = find_first(rows, n, u64(value_of(e, std::get<0>(args))));
    for (; f.first != f.second; ++f.first) if (match_row(e, rows[f.first], args, k)) return; }
  template<typename E, typename R, typename A, typename... As, typename K> static constexpr bool match_row(const E& e, const R& row, const std::tuple<A, As...>& args, K& k) {
    bool stop = false; match<usize(is_searchable<E, A>)>(e, columns(row), args, [&](const auto& e2) { stop = k(e2); }); return stop; }
  template<typename E, typename G, typename K> static constexpr void visit(const E& e, const latest_rows<G>& g, K&& k) { each_row(e, g.goal.t->latest.data(), g.goal.t->latest_count, g.goal.args, k); }
  template<typename E, typename T, typename... As, typename K> static constexpr void visit(const E& e, const table_goal<T, As...>& g, K&& k) { each_row(e, g.t->rows.data(), g.t->count, g.args, k); }
  template<typename E, typename T, typename... As, typename K> static constexpr void visit(const E& e, const negated<table_goal<T, As...>>& g, K&& k) {
    bool found = false; each_row(e, g.goal.t->rows.data(), g.goal.t->count, g.goal.args, [&](const auto&) { return found = true; }); if (!found) k(e); }
  template<typename E, typename F, typename... As, typename K> static constexpr void visit(const E& e, const test_goal<F, As...>& g, K&& k) { if (std::apply([&](auto... a) { return g.f(value_of(e, a)...); }, g.args)) k(e); }
  template<typename E, typename F, typename V, typename... As, typename K> static constexpr void visit(const E& e, const rows_goal<F, V, As...>& g, K&& k) {
    std::apply([&](auto... a) { g.f([&](typename V::type v) { if constexpr (is_known<E, V>) { if (bound<V>(e) == v) k(e); } else k(with<E, V>{e, {v}}); }, value_of(e, a)...); }, g.args); }
  template<u32 Done, typename E, typename H, typename... Gs> static constexpr void run(const E& e, H& h, const std::tuple<Gs...>& gs) {
    if constexpr (Done == (1u << sizeof...(Gs)) - 1) h(e);
    else { constexpr usize I = next_goal<E, Done>(type_of<std::tuple<Gs...>>{}); static_assert(I < sizeof...(Gs), "no table or function gives this variable a value");
      visit(e, std::get<I>(gs), [&](const auto& e2) { run<Done | 1u << I>(e2, h, gs); return false; }); } }
};
template<typename G> constexpr bool is_table_goal = false;
template<typename T, typename... As> constexpr bool is_table_goal<table_goal<T, As...>> = true;
template<bool Latest, typename G> constexpr auto latest_if(const G& g) { if constexpr (Latest) return latest_rows<G>{g}; else return g; }
template<typename R, usize N, typename... As> struct head { table<R, N>& t; std::tuple<As...> args;
  template<usize I, typename... Gs> constexpr void trigger(const Gs&... gs) const { if constexpr (is_table_goal<Gs...[I]>) {
    auto h = [&](const auto& e) { std::apply([&](auto... a) { t.add(R{value_of(e, a)...}); }, args); };
    [&]<usize... K>(std::index_sequence<K...>) { solver::run<0>(env{}, h, std::tuple{latest_if<I == K>(gs)...}); }(std::index_sequence_for<Gs...>{}); } }
  template<bool Any, typename... Gs> constexpr void when(const Gs&... gs) const {
    if constexpr (Any) [&]<usize... I>(std::index_sequence<I...>) { (trigger<I>(gs...), ...); }(std::index_sequence_for<Gs...>{}); else trigger<0>(gs...); } };
template<typename R, usize N, typename... As> constexpr auto derive(table<R, N>& t, As... as) { check_columns<R, As...>(); return head<R, N, As...>{t, {as...}}; }
enum class source : u32 { sight, gossip };
struct claim { u64 who; u32 event; u64 suspect; source from; u64 teller; auto operator<=>(const claim&) const = default; };
struct acquaintance { u64 who, other; auto operator<=>(const acquaintance&) const = default; }; struct world { bool can_tell(u64, u64, u64) const; }; using claims_t = table<claim, 256>; using friends_t = table<acquaintance, 256>;
void rule_0(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{0})); }
void rule_1(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{1})); }
void rule_2(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{2})); }
void rule_3(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{3})); }
void rule_4(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{4})); }
void rule_5(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{5})); }
void rule_6(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{6})); }
void rule_7(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{7})); }
void rule_8(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{8})); }
void rule_9(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{9})); }
void rule_10(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{10})); }
void rule_11(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{11})); }
void rule_12(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{12})); }
void rule_13(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{13})); }
void rule_14(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{14})); }
void rule_15(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{15})); }
void rule_16(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{16})); }
void rule_17(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{17})); }
void rule_18(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{18})); }
void rule_19(claims_t& claims, const friends_t& acquainted, const world& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }};
  auto [who, other, third, event, suspect] = vars<u64, u64, u64, u32, u64>();
  derive(claims, third, event, suspect, source::gossip, who).when<true>(claims(who, event, suspect, source::sight, anything), acquainted(who, other), acquainted(other, third), !claims(third, event, anything, anything, anything), can_tell(who, third, u64{19})); }
