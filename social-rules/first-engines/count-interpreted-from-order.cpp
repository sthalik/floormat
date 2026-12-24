#include <array>
#include <tuple>
#include <compare>
#include <cstdint>
#include <algorithm>
#include <type_traits>
#include <utility>
using u64 = std::uint64_t; using u32 = std::uint32_t; using i8 = std::int8_t; using usize = std::size_t;
[[noreturn]] void rule_error(const char* message);
template<usize I, typename R> constexpr auto field(const R& r) { const auto& [...f] = r; return f...[I]; }
template<typename R> constexpr auto as_tuple(const R& r) { const auto& [...f] = r; return std::make_tuple(f...); }
enum class op : i8 { literal, column, value, equal, not_equal, both, negate, call, any };
struct functions { u64 (*load)(const void*) = nullptr; u64 (*invoke)(const void*, const u64*) = nullptr; int (*list)(const void*, const u64*, u64*) = nullptr;
  usize (*count)(const void*, bool) = nullptr; const void* (*row_at)(const void*, bool, usize) = nullptr; void (*add)(void*, const u64*) = nullptr; };
struct node { op kind{}; i8 col = -1; std::array<i8, 3> arg{-1, -1, -1}; u64 literal = 0; const void* id = nullptr; const functions* fn = nullptr; };
struct tree { std::array<node, 48> n{}; int count = 0;
  constexpr i8 add(const node& x) { if (count == int(n.size())) rule_error("rule has too many operators"); n[usize(count)] = x; return i8(count++); }
  constexpr i8 add(const tree& t) { int base = count; for (int i = 0; i < t.count; i++) { node x = t.n[usize(i)]; for (i8& a : x.arg) if (a >= 0) a = i8(a + base); add(x); } return i8(count - 1); }
  constexpr const node& operator[](int i) const { return n[usize(i)]; } };
template<typename T> struct typed : tree { using value_type = T; };
template<typename T> struct list_of {};
struct assigned { i8 col, width; const functions* target; tree e; };
template<typename T, usize I> struct column { const void* id = nullptr; const functions* fn = nullptr; const functions* table = nullptr; i8 width = 0;
  constexpr column() = default; constexpr column(const column&) = default;
  constexpr assigned operator=(const column& x) const; constexpr assigned operator=(const auto& x) const; };
template<typename T> struct value_var { const void* id; tree range; };
template<typename T> constexpr typed<T> lift(const typed<T>& e) { return e; }
template<typename T, usize I> constexpr typed<T> lift(const column<T, I>& c) { typed<T> e; e.add(node{.kind = op::column, .col = i8(I), .id = c.id, .fn = c.fn}); return e; }
template<typename T> constexpr typed<T> lift(const value_var<T>& v) { typed<T> e; e.add(node{.kind = op::value, .id = v.id}); return e; }
template<typename T> requires (std::is_integral_v<T> || std::is_enum_v<T>) constexpr typed<T> lift(T v) { typed<T> e; e.add(node{.kind = op::literal, .literal = u64(v)}); return e; }
template<typename T> using value_type_of = decltype(lift(std::declval<const T&>()))::value_type;
template<typename T> concept is_expr = !std::is_integral_v<T> && !std::is_enum_v<T> && requires { typename value_type_of<T>; };
template<typename T, usize I> constexpr assigned column<T, I>::operator=(const auto& x) const { static_assert(std::is_same_v<T, value_type_of<std::remove_cvref_t<decltype(x)>>>, "column assigned a value of another type"); return {i8(I), width, table, lift(x)}; }
template<typename T, usize I> constexpr assigned column<T, I>::operator=(const column& x) const { return {i8(I), width, table, lift(x)}; }
constexpr typed<bool> join(op kind, const tree& a, const tree& b) { typed<bool> e; i8 x = e.add(a), y = e.add(b); e.add(node{.kind = kind, .arg = {x, y, -1}}); return e; }
template<typename L, typename R> constexpr void check_same_type() { static_assert(std::is_same_v<value_type_of<L>, value_type_of<R>>, "comparison of two different types"); }
template<typename L, typename R> requires (is_expr<L> || is_expr<R>) constexpr typed<bool> operator==(const L& l, const R& r) { check_same_type<L, R>(); return join(op::equal, lift(l), lift(r)); }
template<typename L, typename R> requires (is_expr<L> || is_expr<R>) constexpr typed<bool> operator!=(const L& l, const R& r) { check_same_type<L, R>(); return join(op::not_equal, lift(l), lift(r)); }
constexpr typed<bool> operator&&(const typed<bool>& l, const typed<bool>& r) { return join(op::both, l, r); }
constexpr typed<bool> operator!(const typed<bool>& x) { typed<bool> e; i8 a = e.add(static_cast<const tree&>(x)); e.add(node{.kind = op::negate, .arg = {a, -1, -1}}); return e; }
template<typename F, typename M> struct call_traits;
template<typename F, typename R, typename S, typename... Ts> struct call_traits<F, R (F::*)(const S&, Ts...) const> { using result = R;
  static constexpr auto apply(const void* w, const u64* a) { return [&]<usize... I>(std::index_sequence<I...>) { return F{}(*static_cast<const S*>(w), Ts(a[I])...); }(std::index_sequence_for<Ts...>{}); }
  template<typename... As> static constexpr bool has_types = std::is_same_v<std::tuple<Ts...>, std::tuple<value_type_of<As>...>>;
  static constexpr functions fn = [] { functions x; if constexpr (std::is_integral_v<R>) x.invoke = [](const void* w, const u64* a) { return u64(apply(w, a)); };
    else x.list = [](const void* w, const u64* a, u64* out) { int n = 0; auto l = apply(w, a); for (auto v : l) out[n++] = u64(v); return n; }; return x; }(); };
template<typename F> struct cpp_function { constexpr cpp_function(F) {} using traits = call_traits<F, decltype(&F::operator())>;
  template<typename... As> constexpr auto operator()(const As&... a) const { static_assert(traits::template has_types<As...>, "argument of another type"); using R = traits::result;
    auto finish = [&](auto e) { node x{.kind = op::call, .fn = &traits::fn}; int i = 0; ((x.arg[usize(i++)] = e.add(static_cast<const tree&>(lift(a)))), ...); e.add(x); return e; };
    if constexpr (std::is_integral_v<R>) return finish(typed<R>{}); else return finish(typed<list_of<std::remove_cvref_t<decltype(*std::declval<R>().begin())>>>{}); } };
template<typename> struct member_of; template<typename S, typename Tb> struct member_of<Tb S::*> { using owner = S; using table = Tb; };
template<typename Tag> inline constexpr char tag_address = 0;
template<typename Row, usize I> inline constexpr functions field_fn{.load = [](const void* p) { return u64(field<I>(*static_cast<const Row*>(p))); }};
template<auto M> inline constexpr functions table_fn = [] { using S = member_of<decltype(M)>::owner; using Row = member_of<decltype(M)>::table::row; functions x;
  x.count = [](const void* w, bool latest) -> usize { auto& t = static_cast<const S*>(w)->*M; return latest ? t.latest_count : t.count; };
  x.row_at = [](const void* w, bool latest, usize i) -> const void* { auto& t = static_cast<const S*>(w)->*M; return latest ? &t.latest[i] : &t.rows[i]; };
  x.add = [](void* w, const u64* v) { [&]<usize... I>(std::index_sequence<I...>) { (static_cast<S*>(w)->*M).add(Row{decltype(field<I>(Row{}))(v[I])...}); }(std::make_index_sequence<std::tuple_size_v<decltype(as_tuple(Row{}))>>{}); }; return x; }();
template<typename Tb> struct row_var : Tb::columns { const void* id = nullptr; const functions* fn = nullptr; };
template<auto M, typename Tag = decltype([] {})> constexpr auto row_of() { using Tb = member_of<decltype(M)>::table; row_var<Tb> r; r.id = &tag_address<Tag>; r.fn = &table_fn<M>; auto& [...f] = static_cast<Tb::columns&>(r);
  [&]<usize... I>(std::index_sequence<I...>) { ((f...[I].id = r.id, f...[I].table = r.fn, f...[I].width = i8(sizeof...(I)), f...[I].fn = &field_fn<typename Tb::row, I>), ...); }(std::make_index_sequence<sizeof...(f)>{}); return r; }
template<typename T, typename Tag = decltype([] {})> constexpr value_var<T> each(const typed<list_of<T>>& e) { return {&tag_address<Tag>, e}; }
struct scope { const void* id; const scope* up; constexpr bool has(const void* x) const { for (auto* s = this; s; s = s->up) if (s->id == x) return true; return false; } };
constexpr bool is_row_read(op k) { return k == op::column || k == op::value; }
constexpr bool uses(const tree& t, int i, const void* id) { if (i < 0) return false; auto& x = t[i]; if (is_row_read(x.kind) && x.id == id) return true; for (i8 a : x.arg) if (uses(t, a, id)) return true; return false; }
template<typename F> constexpr void each_conjunct(const tree& t, int i, F&& f) { if (t[i].kind == op::both) { each_conjunct(t, t[i].arg[0], f); each_conjunct(t, t[i].arg[1], f); } else f(i); }
constexpr typed<bool> any(const auto& k, const typed<bool>& cond) { typed<bool> e; i8 c = e.add(static_cast<const tree&>(cond)); node x{.kind = op::any, .arg = {c, -1, -1}, .id = k.id, .fn = k.fn};
  each_conjunct(e, c, [&](int i) { auto& y = e[i]; if (y.kind == op::equal) for (int s : {0, 1}) { auto& l = e[y.arg[usize(s)]]; if (l.kind == op::column && l.id == k.id && l.col == 0 && !uses(e, y.arg[usize(1 - s)], k.id)) x.arg[1] = y.arg[usize(s)], x.arg[2] = y.arg[usize(1 - s)]; } }); e.add(x); return e; }
struct row_source { const void* id = nullptr; const functions* fn = nullptr; i8 range = -1, key = -1, key_value = -1; };
struct rule { tree t; std::array<row_source, 4> from{}; i8 from_count = 0, conj_count = 0, width = 0; std::array<i8, 12> conj{}, level{}; std::array<i8, 8> set{}; const functions* target = nullptr;
  constexpr int level_of(int i, const scope* s) const { if (i < 0) return 0; auto& x = t[i]; int r = 0; scope in{x.id, s};
    if (is_row_read(x.kind)) { if (s && s->has(x.id)) return 0; for (int k = 0; k < from_count; k++) if (from[usize(k)].id == x.id) return k + 1; rule_error("rule uses a row that from() doesn't list"); }
    for (i8 a : x.arg) r = std::max(r, level_of(a, x.kind == op::any ? &in : s)); return r; } };
struct when_clause { rule r; constexpr rule set(const auto&... as) const { rule x = r; (([&] { if (x.target && x.target != as.target) rule_error("set() names two tables"); x.target = as.target; x.width = as.width; auto& s = x.set[usize(as.col)];
      if (s) rule_error("set() assigns a column twice"); s = i8(x.t.add(as.e) + 1); (void)x.level_of(s - 1, nullptr); }()), ...); if (sizeof...(as) != usize(x.width)) rule_error("set() leaves a column out"); return x; } };
struct from_clause { rule r; constexpr when_clause when(const typed<bool>& e) const { when_clause w{r}; rule& x = w.r; int root = x.t.add(static_cast<const tree&>(e));
    each_conjunct(x.t, root, [&](int i) { int l = x.level_of(i, nullptr); auto n = usize(x.conj_count++); if (n == x.conj.size()) rule_error("when() has too many conditions"); x.conj[n] = i8(i); x.level[n] = i8(l); auto& y = x.t[i];
      if (y.kind == op::equal && l) for (int s : {0, 1}) { auto& c = x.t[y.arg[usize(s)]]; int v = y.arg[usize(1 - s)]; auto& src = x.from[usize(l - 1)]; if (src.fn && c.kind == op::column && c.id == src.id && c.col == 0 && x.level_of(v, nullptr) < l) src.key = y.arg[usize(s)], src.key_value = i8(v); } }); return w; } };
constexpr from_clause from(const auto&... vs) { from_clause c; rule& x = c.r; (([&] { auto& s = x.from[usize(x.from_count)]; s.id = vs.id; if constexpr (requires { vs.range; }) { s.range = x.t.add(vs.range); (void)x.level_of(s.range, nullptr); } else s.fn = vs.fn; x.from_count++; }()), ...); return c; }
struct bindings { std::array<const void*, 6> id{}, row{}; std::array<u64, 6> value{}; int n = 0;
  constexpr int find(const void* x) const { for (int i = 0; i < n; i++) if (id[usize(i)] == x) return i; rule_error("row isn't bound"); }
  constexpr void set(int i, const void* x, const void* r, u64 v) { id[usize(i)] = x; row[usize(i)] = r; value[usize(i)] = v; n = i + 1; } };
constexpr std::pair<usize, usize> find_rows(const void* w, const functions* fn, bool latest, u64 (*load)(const void*), u64 key) {
  usize lo = 0, hi = fn->count(w, latest), end = hi; while (lo < hi) { usize m = (lo + hi) / 2; if (load(fn->row_at(w, latest, m)) < key) lo = m + 1; else hi = m; }
  usize first = lo; hi = end; while (lo < hi) { usize m = (lo + hi) / 2; if (load(fn->row_at(w, latest, m)) == key) lo = m + 1; else hi = m; } return {first, lo}; }
constexpr u64 eval(const void* w, const tree& t, int i, bindings& e) { const node& x = t[i]; auto arg = [&](int k) { return eval(w, t, x.arg[usize(k)], e); };
  switch (x.kind) {
  case op::literal: return x.literal;
  case op::column: return x.fn->load(e.row[usize(e.find(x.id))]);
  case op::value: return e.value[usize(e.find(x.id))];
  case op::equal: return arg(0) == arg(1);
  case op::not_equal: return arg(0) != arg(1);
  case op::both: return arg(0) && arg(1);
  case op::negate: return !arg(0);
  case op::call: { std::array<u64, 3> a{}; for (int k = 0; k < 3 && x.arg[usize(k)] >= 0; k++) a[usize(k)] = arg(k); return x.fn->invoke(w, a.data()); }
  case op::any: { auto [first, last] = x.arg[1] >= 0 ? find_rows(w, x.fn, false, t[x.arg[1]].fn->load, arg(2)) : std::pair<usize, usize>{0, x.fn->count(w, false)};
    int n = e.n; bool found = false; for (; first != last && !found; ++first) { e.set(n, x.id, x.fn->row_at(w, false, first), 0); found = arg(0); } e.n = n; return found; }
  } rule_error("unknown operator"); }
constexpr void run_level(void* w, const rule& r, int k, int latest, bindings& e) {
  for (int i = 0; i < r.conj_count; i++) if (r.level[usize(i)] == k && !eval(w, r.t, r.conj[usize(i)], e)) return;
  if (k == r.from_count) { std::array<u64, 8> v{}; for (int i = 0; i < r.width; i++) v[usize(i)] = eval(w, r.t, r.set[usize(i)] - 1, e); return r.target->add(w, v.data()); }
  const row_source& s = r.from[usize(k)];
  if (s.range >= 0) { std::array<u64, 32> v{}, a{}; const node& c = r.t[s.range]; for (int i = 0; i < 3 && c.arg[usize(i)] >= 0; i++) a[usize(i)] = eval(w, r.t, c.arg[usize(i)], e);
    int n = c.fn->list(w, a.data(), v.data()); for (int i = 0; i < n; i++) { e.set(k, s.id, nullptr, v[usize(i)]); run_level(w, r, k + 1, latest, e); } }
  else { bool l = k == latest; auto [first, last] = s.key >= 0 ? find_rows(w, s.fn, l, r.t[s.key].fn->load, eval(w, r.t, s.key_value, e)) : std::pair<usize, usize>{0, s.fn->count(w, l)};
    for (; first != last; ++first) { e.set(k, s.id, s.fn->row_at(w, l, first), 0); run_level(w, r, k + 1, latest, e); } }
  e.n = k; }
constexpr void run(void* w, const rule& r) { for (int l = 0; l < r.from_count; l++) if (auto* fn = r.from[usize(l)].fn; fn && fn->count(w, true)) { bindings e; run_level(w, r, 0, l, e); } }
template<typename T, usize> using plain = T;
template<template<template<typename, usize> typename> typename Fields, usize N> struct table { using row = Fields<plain>; using columns = Fields<column>;
  std::array<row, N> rows{}, fresh{}, latest{}; usize count = 0, fresh_count = 0, latest_count = 0;
  static constexpr void put(std::array<row, N>& a, usize& n, row r) { auto b = a.data(), e = b + n, p = std::partition_point(b, e, [&](auto& x) { return as_tuple(x) < as_tuple(r); });
    if (p != e && as_tuple(*p) == as_tuple(r)) return; std::move_backward(p, e, e + 1); *p = r; n++; }
  constexpr void add(row r) { put(fresh, fresh_count, r); }
  constexpr void commit() { latest_count = 0; for (usize i = 0; i < fresh_count; i++) { auto n = count; put(rows, count, fresh[i]); if (count != n) latest[latest_count++] = fresh[i]; } fresh_count = 0; } };
enum class source : u32 { sight, gossip };
template<template<typename, usize> typename F> struct claim_row { F<u64, 0> who; F<u32, 1> event; F<u64, 2> suspect; F<source, 3> from; F<u64, 4> teller; };
template<template<typename, usize> typename F> struct friend_row { F<u64, 0> who; F<u64, 1> other; };
struct social { table<claim_row, 4200> claims; table<friend_row, 256> acquainted; bool can_tell(u64, u64, u64) const; };
constexpr cpp_function can_tell = [](const social& w, u64 a, u64 b, u64 s) { return w.can_tell(a, b, s); };
constexpr auto c = row_of<&social::claims>(); constexpr auto k = row_of<&social::claims>(); constexpr auto n = row_of<&social::claims>(); constexpr auto a = row_of<&social::acquainted>(); constexpr auto b = row_of<&social::acquainted>();
constexpr rule rules[] = { from(c, a).when(c.from == source::sight && a.who == c.who && !any(k, k.who == a.other && k.event == c.event) && can_tell(c.who, a.other, c.suspect)).set(n.who = a.other, n.event = c.event, n.suspect = c.suspect, n.from = source::gossip, n.teller = c.who) }; void once(social& w) { run(&w, rules[0]); } [[noreturn]] void rule_error(const char*) { __builtin_trap(); } [[gnu::noinline]] bool social::can_tell(u64 x, u64 y, u64 z) const { asm volatile(""); return y != z && x != y; }
int main(int argc, char** argv) { static social w; bool one = argv[1][0] == 98; u64 n = one ? 4096 : 128; for (u64 i = 1; i <= n; i++) w.claims.add({i, 7, 999999, source::sight, i}); for (u64 i = one ? 2 : 1; i <= 128; i++) w.acquainted.add({i, i % 128 + 1});
  w.claims.commit(); w.acquainted.commit(); w.acquainted.commit(); if (one) { w.claims.commit(); w.acquainted.add({1, 2}); w.acquainted.commit(); }
  int times = argc > 2 ? 11000 : 1000; for (int i = 0; i < times; i++) { asm volatile("" ::: "memory"); once(w); } return int(w.claims.fresh_count); }
