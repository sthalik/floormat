#include <chrono>
#include <cstdio>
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
template<typename R, usize N> struct table {
  std::array<R, N> rows{}, fresh{}; usize count = 0, fresh_count = 0;
  static constexpr void put(std::array<R, N>& a, usize& n, R r) { auto b = a.data(), e = b + n, p = std::lower_bound(b, e, r);
    if (p != e && *p == r) return; std::move_backward(p, e, e + 1); *p = r; n++; }
  constexpr void insert(R r) { put(rows, count, r); }
  std::array<R, N> latest{}; usize latest_count = 0;
  constexpr void add(R r) { put(fresh, fresh_count, r); }
  constexpr void commit() { latest_count = 0; for (usize i = 0; i < fresh_count; i++) { auto n = count; insert(fresh[i]); if (count != n) latest[latest_count++] = fresh[i]; } fresh_count = 0; }
  template<typename... As> constexpr auto operator()(As... as) const { return table_goal<table, As...>{this, {as...}}; }
};
template<typename F, typename... As> struct test_goal { F f; std::tuple<As...> args; };
template<typename F> struct cpp_test { F f; template<typename... As> constexpr auto operator()(As... as) const { return test_goal<F, As...>{f, {as...}}; } };
template<typename F, typename V, typename... As> struct rows_goal { F f; std::tuple<As...> args; };
template<typename F> struct cpp_rows { F f; template<typename V, typename... As> constexpr auto operator()(V, As... as) const { return rows_goal<F, V, As...>{f, {as...}}; } };
template<usize I, typename E, typename C, typename Args, typename K> constexpr void match(const E& e, const C& c, const Args& args, K&& k) {
  if constexpr (I == std::tuple_size_v<C>) k(e);
  else { using A = std::tuple_element_t<I, Args>;
    if constexpr (std::is_same_v<A, anything_t>) match<I + 1>(e, c, args, k);
    else if constexpr (!is_known<E, A>) match<I + 1>(with<E, A>{e, {std::get<I>(c)}}, c, args, k);
    else if (std::get<I>(c) == value_of(e, std::get<I>(args))) match<I + 1>(e, c, args, k); } }
template<typename G> struct latest_rows { G goal; };
struct solver {
  template<typename E, typename H, typename T, typename... As, typename... Gs> static constexpr void run(const E& e, H& h, const latest_rows<table_goal<T, As...>>& g, const Gs&... gs) {
    for (usize i = 0; i < g.goal.t->latest_count; i++) match<0>(e, columns(g.goal.t->latest[i]), g.goal.args, [&](const auto& e2) { run(e2, h, gs...); }); }
  template<typename E, typename H> static constexpr void run(const E& e, H& h) { h(e); }
  template<typename E, typename H, typename T, typename... As, typename... Gs> static constexpr void run(const E& e, H& h, const table_goal<T, As...>& g, const Gs&... gs) {
    for (usize i = 0; i < g.t->count; i++) match<0>(e, columns(g.t->rows[i]), g.args, [&](const auto& e2) { run(e2, h, gs...); }); }
  template<typename E, typename H, typename T, typename... As, typename... Gs> static constexpr void run(const E& e, H& h, const negated<table_goal<T, As...>>& g, const Gs&... gs) {
    static_assert((is_known<E, As> && ...), "variable in a negated goal must appear in an earlier goal"); bool found = false;
    for (usize i = 0; i < g.goal.t->count; i++) match<0>(e, columns(g.goal.t->rows[i]), g.goal.args, [&](const auto&) { found = true; });
    if (!found) run(e, h, gs...); }
  template<typename E, typename H, typename F, typename... As, typename... Gs> static constexpr void run(const E& e, H& h, const test_goal<F, As...>& g, const Gs&... gs) {
    if (std::apply([&](auto... a) { return g.f(value_of(e, a)...); }, g.args)) run(e, h, gs...); }
  template<typename E, typename H, typename F, typename V, typename... As, typename... Gs> static constexpr void run(const E& e, H& h, const rows_goal<F, V, As...>& g, const Gs&... gs) {
    std::apply([&](auto... a) { g.f([&](typename V::type v) { run(with<E, V>{e, {v}}, h, gs...); }, value_of(e, a)...); }, g.args); }
};
template<typename G> constexpr bool is_table_goal = false;
template<typename T, typename... As> constexpr bool is_table_goal<table_goal<T, As...>> = true;
template<bool Latest, typename G> constexpr auto latest_if(const G& g) { if constexpr (Latest) return latest_rows<G>{g}; else return g; }
template<typename R, usize N, typename... As> struct head { table<R, N>& t; std::tuple<As...> args;
  template<usize I, typename... Gs> constexpr void trigger(const Gs&... gs) const { if constexpr (is_table_goal<Gs...[I]>) {
    auto h = [&](const auto& e) { std::apply([&](auto... a) { t.add(R{value_of(e, a)...}); }, args); };
    [&]<usize... K>(std::index_sequence<K...>) { solver::run(env{}, h, latest_if<I == K>(gs)...); }(std::index_sequence_for<Gs...>{}); } }
  template<bool Any, typename... Gs> constexpr void when(const Gs&... gs) const {
    if constexpr (Any) [&]<usize... I>(std::index_sequence<I...>) { (trigger<I>(gs...), ...); }(std::index_sequence_for<Gs...>{}); else trigger<0>(gs...); } };
template<typename R, usize N, typename... As> constexpr auto derive(table<R, N>& t, As... as) { return head<R, N, As...>{t, {as...}}; }
enum class source : u32 { sight, gossip };
struct claim { u64 who; u32 event; u64 suspect; source from; u64 teller; auto operator<=>(const claim&) const = default; };
struct acquaintance { u64 who, other; auto operator<=>(const acquaintance&) const = default; }; struct social { table<claim, 4200> claims; table<acquaintance, 256> acquainted; bool can_tell(u64, u64, u64) const; };
[[gnu::noinline]] bool social::can_tell(u64 x, u64 y, u64 z) const { asm volatile(""); return y != z && x != y; }
void once(social& w) { auto can_tell = cpp_test{[&](u64 a, u64 b, u64 c) { return w.can_tell(a, b, c); }}; auto [who, other, event, suspect] = vars<u64, u64, u32, u64>();
  derive(w.claims, other, event, suspect, source::gossip, who).when<true>(w.claims(who, event, suspect, source::sight, anything), w.acquainted(who, other), !w.claims(other, event, anything, anything, anything), can_tell(who, other, suspect)); }
int main(int argc, char** argv) { static social w; bool one = argv[1][0] == 98; u64 n = one ? 4096 : 128; for (u64 i = 1; i <= n; i++) w.claims.add({i, 7, 999999, source::sight, i}); for (u64 i = one ? 2 : 1; i <= 128; i++) w.acquainted.add({i, i % 128 + 1});
  w.claims.commit(); w.acquainted.commit(); w.acquainted.commit(); if (one) { w.claims.commit(); w.acquainted.add({1, 2}); w.acquainted.commit(); }
  using clk = std::chrono::steady_clock; int times = 1; auto time_runs = [&](int n) { auto t0 = clk::now(); for (int i = 0; i < n; i++) { asm volatile("" ::: "memory"); once(w); } return std::chrono::duration<double, std::nano>(clk::now() - t0).count(); }; while (time_runs(times) < 2e7) times *= 2; for (int r = 0; r < 10; r++) std::printf("%.1f ", time_runs(times) / times); std::printf("\n"); return int(w.claims.fresh_count); }
