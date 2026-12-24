#include "reserve-rows.hpp"
#include <array>
#include <tuple>
#include <compare>
#include <cstdint>
#include <algorithm>
#include <source_location>
#include <type_traits>
#include <utility>
using u64 = std::uint64_t; using u32 = std::uint32_t; using i8 = std::int8_t; using usize = std::size_t;
[[noreturn]] void rule_error(const char* message);
template<usize I, typename R> constexpr auto field(const R& r) { const auto& [...f] = r; return f...[I]; }
template<typename R> constexpr auto as_tuple(const R& r) { const auto& [...f] = r; return std::make_tuple(f...); }
enum class op : i8 { literal, column, value, equal, not_equal, both, negate, call, any, column_is_literal, columns_equal, variable, unify, apply_substitution };
struct functions { u64 (*load)(const void*) = nullptr; u64 (*invoke)(const void*, const u64*) = nullptr; int (*list)(const void*, const u64*, u64*) = nullptr;
  usize (*count)(const void*, bool) = nullptr; std::pair<usize, usize> (*find)(const void*, bool, u64) = nullptr; const void* (*row_at)(const void*, bool, usize) = nullptr; const void* (*next_row)(const void*) = nullptr; void (*add)(void*, const u64*) = nullptr;
  bool is_predicate = false, can_make_new_value = false; };
struct node { op kind{}; i8 col = -1, slot = -1; std::array<i8, 3> arg{-1, -1, -1}; u64 literal = 0; const void* id = nullptr; const functions* fn = nullptr; };
struct tree { std::array<node, 48> n{}; int count = 0;
  constexpr i8 add(const node& x) { if (count == int(n.size())) rule_error("rule has too many operators"); n[usize(count)] = x; return i8(count++); }
  constexpr i8 add(const tree& t) { int base = count; for (int i = 0; i < t.count; i++) { node x = t.n[usize(i)]; for (i8& a : x.arg) if (a >= 0) a = i8(a + base); add(x); } return i8(count - 1); }
  constexpr const node& operator[](int i) const { return n[usize(i)]; } };
template<typename T> struct typed : tree { using value_type = T; };
template<typename T> struct list_of {};
struct assigned { i8 col, width; const functions* target; tree e; };
template<typename T, usize I> struct column { static_assert(std::is_integral_v<T> || std::is_enum_v<T>, "a column holds whole numbers or enums"); const void* id = nullptr; const functions* fn = nullptr; const functions* table = nullptr; i8 width = 0;
  constexpr column() = default; constexpr column(const column&) = default;
  constexpr assigned operator=(const column& x) const; constexpr assigned operator=(const auto& x) const; };
template<typename T> struct value_var { const void* id; tree range; };
template<typename T> constexpr typed<T> lift(const typed<T>& e) { return e; }
template<typename T, usize I> constexpr typed<T> lift(const column<T, I>& c) { typed<T> e; e.add(node{.kind = op::column, .col = i8(I), .id = c.id, .fn = c.fn}); return e; }
template<typename T> constexpr typed<T> lift(const value_var<T>& v) { typed<T> e; e.add(node{.kind = op::value, .id = v.id}); return e; }
template<typename T> struct variable_of { const void* id; };
template<typename T> constexpr typed<T> lift(const variable_of<T>& v) { typed<T> e; e.add(node{.kind = op::variable, .id = v.id}); return e; }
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
template<typename F> struct function_without_new_values : F {};
template<typename F> inline constexpr bool can_make_new_value = true;
template<typename F> inline constexpr bool can_make_new_value<function_without_new_values<F>> = false;
// For a function that only returns its arguments, constants or values from tables that no rule adds to.
template<typename F> constexpr function_without_new_values<F> without_new_values(F) { return {}; }
template<typename F, typename M> struct call_traits;
template<typename F, typename C, typename R, typename S, typename... Ts> struct call_traits<F, R (C::*)(const S&, Ts...) const> { using result = R;
  static constexpr auto apply(const void* w, const u64* a) { return [&]<usize... I>(std::index_sequence<I...>) { return F{}(*static_cast<const S*>(w), Ts(a[I])...); }(std::index_sequence_for<Ts...>{}); }
  template<typename... As> static constexpr bool has_types = std::is_same_v<std::tuple<Ts...>, std::tuple<value_type_of<As>...>>;
  static constexpr functions fn = [] { functions x; x.is_predicate = std::is_same_v<R, bool>; x.can_make_new_value = !x.is_predicate && can_make_new_value<F>;
    if constexpr (std::is_integral_v<R>) x.invoke = [](const void* w, const u64* a) { return u64(apply(w, a)); };
    else x.list = [](const void* w, const u64* a, u64* out) { int n = 0; auto l = apply(w, a); for (auto v : l) out[n++] = u64(v); return n; }; return x; }(); };
template<typename F> struct cpp_function { constexpr cpp_function(F) {} using traits = call_traits<F, decltype(&F::operator())>;
  template<typename... As> constexpr auto operator()(const As&... a) const { static_assert(traits::template has_types<As...>, "argument of another type"); using R = traits::result;
    auto finish = [&](auto e) { node x{.kind = op::call, .fn = &traits::fn}; int i = 0; ((x.arg[usize(i++)] = e.add(static_cast<const tree&>(lift(a)))), ...); e.add(x); return e; };
    if constexpr (std::is_integral_v<R>) return finish(typed<R>{}); else return finish(typed<list_of<std::remove_cvref_t<decltype(*std::declval<R>().begin())>>>{}); } };
template<typename> struct member_of; template<typename S, typename Tb> struct member_of<Tb S::*> { using owner = S; using table = Tb; };
template<typename Tag> inline constexpr char tag_address = 0;
template<typename Row, usize I> inline constexpr functions field_fn{.load = [](const void* p) { return u64(field<I>(*static_cast<const Row*>(p))); }};
template<typename Row> constexpr std::pair<usize, usize> find_first(const Row* b, usize n, u64 v) { auto key = decltype(field<0>(*b))(v); auto f = std::partition_point(b, b + n, [&](auto& r) { return field<0>(r) < key; }); auto l = f; while (l != b + n && field<0>(*l) == key) ++l; return {usize(f - b), usize(l - b)}; }
template<auto M> inline constexpr functions table_fn = [] { using S = member_of<decltype(M)>::owner; using Row = member_of<decltype(M)>::table::row; functions x;
  x.count = [](const void* w, bool latest) -> usize { auto& t = static_cast<const S*>(w)->*M; return latest ? t.latest_count : t.count; };
  x.row_at = [](const void* w, bool latest, usize i) -> const void* { auto& t = static_cast<const S*>(w)->*M; return latest ? &t.latest[i] : &t.rows[i]; };
  x.next_row = [](const void* row) -> const void* { return static_cast<const Row*>(row) + 1; };
  x.find = [](const void* w, bool latest, u64 v) { auto& t = static_cast<const S*>(w)->*M; return latest ? find_first(t.latest.get(), t.latest_count, v) : find_first(t.rows.get(), t.count, v); };
  x.add = [](void* w, const u64* v) { [&]<usize... I>(std::index_sequence<I...>) { (static_cast<S*>(w)->*M).add(Row{decltype(field<I>(Row{}))(v[I])...}); }(std::make_index_sequence<std::tuple_size_v<decltype(as_tuple(Row{}))>>{}); }; return x; }();
template<typename Tb> struct row_var : Tb::columns { const void* id = nullptr; const functions* fn = nullptr; };
template<auto M, typename Tag = decltype([] {})> constexpr auto row_of() { using Tb = member_of<decltype(M)>::table; row_var<Tb> r; r.id = &tag_address<Tag>; r.fn = &table_fn<M>; auto& [...f] = static_cast<Tb::columns&>(r);
  [&]<usize... I>(std::index_sequence<I...>) { ((f...[I].id = r.id, f...[I].table = r.fn, f...[I].width = i8(sizeof...(I)), f...[I].fn = &field_fn<typename Tb::row, I>), ...); }(std::make_index_sequence<sizeof...(f)>{}); return r; }
// For a column where the world's commit() writes an id, a new one for each combination of the other columns.
template<typename T> constexpr typed<T> new_id() { typed<T> e; e.add(node{.kind = op::literal, .id = &tag_address<struct new_id_tag>}); return e; }
template<typename T, typename Tag = decltype([] {})> constexpr value_var<T> each(const typed<list_of<T>>& e) { return {&tag_address<Tag>, e}; }
template<typename T, typename Tag = decltype([] {})> constexpr variable_of<T> variable() { return {&tag_address<Tag>}; }
constexpr bool is_row_read(op k) { return k == op::column || k == op::value; }
constexpr bool uses(const tree& t, int i, const void* id) { if (i < 0) return false; auto& x = t[i]; if (is_row_read(x.kind) && x.id == id) return true; for (i8 a : x.arg) if (uses(t, a, id)) return true; return false; }
template<typename F> constexpr void each_conjunct(const tree& t, int i, F&& f) { if (t[i].kind == op::both) { int l = t[i].arg[0], r = t[i].arg[1]; each_conjunct(t, l, f); each_conjunct(t, r, f); } else f(i); }
constexpr typed<bool> any(const auto& k, const typed<bool>& cond) { typed<bool> e; i8 c = e.add(static_cast<const tree&>(cond)); std::array<int, 12> rest{}; usize n = 0; node x{.kind = op::any, .id = k.id, .fn = k.fn};
  each_conjunct(e, c, [&](int i) { auto y = e[i]; if (y.kind == op::equal && x.arg[1] < 0) for (usize s : {0u, 1u}) { auto& l = e[y.arg[s]]; if (l.kind == op::column && l.id == k.id && l.col == 0 && !uses(e, y.arg[1 - s], k.id)) { x.arg[1] = y.arg[1 - s]; return; } } rest[n++] = i; });
  for (usize i = 0; i < n; i++) x.arg[0] = i ? e.add(node{.kind = op::both, .arg = {x.arg[0], i8(rest[i]), -1}}) : i8(rest[0]); e.add(x); return e; }
struct row_source { const functions* fn = nullptr; const void* id = nullptr; i8 range = -1; };
constexpr usize max_conditions = 24;
// A pair in (unify …) waits for the pairs before it, which can replace its values. first_test_level is the level
// where its own two values are known already and a mismatch can be found, or -1 when there is none.
struct plan
{
    std::array<i8, 4> order{-1, -1, -1, -1}, key{-1, -1, -1, -1};
    std::array<i8, max_conditions> level{}, first_test_level{};
};
struct rule_location { floormat::StringView file_name; u32 line = 0, column = 0; };
struct rule { tree t; std::array<row_source, 4> from{}; std::array<plan, 4> plans{}; i8 from_count = 0, conj_count = 0, width = 0; std::array<i8, max_conditions> conj{}; std::array<i8, 8> set{}; const functions* target = nullptr;
  rule_location location; bool is_termination_assumed = false;
  struct bound_variable { const void* id = nullptr; node value_node; }; std::array<bound_variable, 8> vars{}; i8 var_count = 0;
  constexpr const node* value_node_of(const void* id) const { for (int k = 0; k < var_count; k++) if (vars[usize(k)].id == id) return &vars[usize(k)].value_node; return nullptr; }
  constexpr void bind_variables(int root) { each_conjunct(t, root, [&](int i) { node& x = t.n[usize(i)]; if (x.kind == op::equal) for (usize k : {0u, 1u}) { auto &v = t[x.arg[k]], &r = t[x.arg[1 - k]];
    if (v.kind == op::variable && is_row_read(r.kind) && !value_node_of(v.id)) { if (var_count == int(vars.size())) rule_error("rule has too many variables"); vars[usize(var_count++)] = {v.id, r}; x = node{.kind = op::literal, .literal = 1}; return; } } }); }
  constexpr void replace_variables(int first) { for (int i = first; i < t.count; i++) if (t[i].kind == op::variable) { auto* r = value_node_of(t[i].id); if (!r) rule_error("no column in when() gives this variable a value"); t.n[usize(i)] = *r; } }
  constexpr void resolve(int i, const void* any_id = nullptr) { if (i < 0) return; node& x = t.n[usize(i)];
    if (is_row_read(x.kind)) { if (x.id == any_id) x.slot = from_count; else for (int k = 0; k < from_count; k++) if (from[usize(k)].id == x.id) x.slot = i8(k); if (x.slot < 0) rule_error("rule uses a row that from() doesn't list"); return; }
    if (x.kind == op::any) { if (any_id) rule_error("any() inside any()"); any_id = x.id; x.slot = from_count; } for (i8 a : x.arg) resolve(a, any_id); }
  constexpr int slots(int i) const { if (i < 0) return 0; auto& x = t[i]; int m = is_row_read(x.kind) && x.slot < from_count ? 1 << x.slot : 0; for (i8 a : x.arg) m |= slots(a); return m; }
  constexpr int key_for(int s, int bound, int& c) const { if (from[usize(s)].fn) for (c = 0; c < conj_count; c++) { auto& y = t[conj[usize(c)]]; if (y.kind == op::equal) for (usize k : {0u, 1u}) { auto& l = t[y.arg[k]]; if (l.kind == op::column && l.slot == s && l.col == 0 && !(slots(y.arg[1 - k]) & ~bound)) return y.arg[1 - k]; } } c = -1; return -1; }
  constexpr void make_plan(int start) { plan& p = plans[usize(start)]; int bound = 0; p.level.fill(-1); p.first_test_level.fill(-1);
    for (int k = 0; k < from_count; k++) { int best = k ? -1 : start, c = -1; for (int s = 0; s < from_count && best < 0; s++) if (!(bound >> s & 1) && key_for(s, bound, c) >= 0) best = s;
      for (int s = 0; s < from_count && best < 0; s++) if (!(bound >> s & 1) && !from[usize(s)].fn && !(slots(from[usize(s)].range) & ~bound)) best = s;
      for (int s = 0; s < from_count && best < 0; s++) if (!(bound >> s & 1) && from[usize(s)].fn) best = s; if (best < 0) rule_error("function in from() uses its own result");
      p.order[usize(k)] = i8(best); p.key[usize(k)] = i8(key_for(best, bound, c)); if (c >= 0 && p.level[usize(c)] < 0) p.level[usize(c)] = 100; bound |= 1 << best;
      for (int i = 0; i < conj_count; i++) if (p.level[usize(i)] < 0 && !(slots(conj[usize(i)]) & ~bound)) p.level[usize(i)] = i8(slots(conj[usize(i)]) ? k + 1 : 0);
      for (int i = 0; i < conj_count; i++)
      {
          const node& x = t[conj[usize(i)]];
          if (x.kind == op::unify && p.level[usize(i)] < 0 && p.first_test_level[usize(i)] < 0
              && !((slots(x.arg[0]) | slots(x.arg[1])) & ~bound))
              p.first_test_level[usize(i)] = i8(k + 1);
      } } }
  constexpr void fuse() { for (int i = 0; i < t.count; i++) { node& x = t.n[usize(i)]; if (x.kind != op::equal) continue; node l = t[x.arg[0]], r = t[x.arg[1]]; if (l.kind == op::literal) std::swap(l, r); if (l.kind != op::column) continue;
      if (r.kind == op::literal) x = l, x.kind = op::column_is_literal, x.literal = r.literal; else if (r.kind == op::column) x.kind = op::columns_equal; } } };
struct when_clause { rule r; consteval rule set(const auto&... as) const { rule x = r; int num_set = 0; auto assign = [&](const assigned& as) { if (x.target && x.target != as.target) rule_error("set() names two tables"); x.target = as.target; x.width = as.width; auto& s = x.set[usize(as.col)];
      if (s) rule_error("set() assigns a column twice"); int first = x.t.count; s = i8(x.t.add(as.e) + 1); x.replace_variables(first); x.resolve(s - 1); num_set++; };
    ([&] { if constexpr (requires { as.size(); }) for (auto& y : as) assign(y); else assign(as); }(), ...); if (num_set != x.width) rule_error("set() leaves a column out");
    for (int s = 0; s < x.from_count; s++) if (x.from[usize(s)].fn) x.make_plan(s); x.fuse(); return x; } };
struct from_clause { rule r; constexpr when_clause when(const typed<bool>& e, std::source_location location = std::source_location::current()) const { when_clause w{r}; rule& x = w.r; x.location = {{location.file_name(), __builtin_strlen(location.file_name())}, location.line()}; int root = x.t.add(static_cast<const tree&>(e)); x.bind_variables(root); x.replace_variables(0); for (int k = 0; k < x.from_count; k++) x.resolve(x.from[usize(k)].range); x.resolve(root);
    each_conjunct(x.t, root, [&](int i) { if (x.t[i].kind == op::literal && x.t[i].literal) return; auto n = usize(x.conj_count++); if (n == x.conj.size()) rule_error("when() has too many conditions"); x.conj[n] = i8(i); }); return w; } };
constexpr from_clause from(const auto&... vs) { static_assert(sizeof...(vs) <= 4, "from() takes four rows"); from_clause c; rule& x = c.r; (([&] { auto& s = x.from[usize(x.from_count++)]; s.id = vs.id; if constexpr (requires { vs.range; }) s.range = x.t.add(vs.range); else s.fn = vs.fn; }()), ...);
  for (int k = 0; k < x.from_count; k++) x.resolve(x.from[usize(k)].range); return c; }
struct replacement { u64 unknown, value; };
// Each unify node needs two nodes for its values, so there is a replacement for every pair that fits into a tree.
struct bindings { std::array<const void*, 5> row{}; std::array<u64, 5> value{}; std::array<replacement, std::tuple_size_v<decltype(tree::n)> / 3> substitution; };
// Returns whether a and b can be the same value, and sets r to what makes them so. 0 is no value and stays.
[[gnu::always_inline]] constexpr bool unify_pair(const void* w, const functions* is_unknown, u64 a, u64 b, replacement& r)
{
    if (a != b && (!a || !b))
        return false;
    else if (a == b || is_unknown->invoke(w, &a))
    {
        r = {a, b};
        return true;
    }
    else
    {
        r = {b, a};
        return is_unknown->invoke(w, &b);
    }
}
// Returns whether a and b can be the same value before anything is replaced. If not, replacing doesn't help.
[[gnu::always_inline]] constexpr bool can_unify(const void* w, const functions* is_unknown, u64 a, u64 b)
{
    replacement unused;
    return unify_pair(w, is_unknown, a, b, unused);
}
// A later pair can replace the value that an earlier one put in, so their order matters.
constexpr u64 apply_substitution(const tree& t, int last_pair, u64 v, const bindings& e)
{
    if (last_pair < 0)
        return v;
    const node& pair = t[last_pair];
    const auto& r = e.substitution[usize(pair.slot)];
    v = apply_substitution(t, pair.arg[2], v, e);
    return v == r.unknown ? r.value : v;
}
constexpr u64 eval(const void* w, const tree& t, int i, bindings& e) { const node& x = t[i]; auto arg = [&](usize k) { return eval(w, t, x.arg[k], e); };
  switch (x.kind) {
  case op::literal: return x.literal;
  case op::column: return x.fn->load(e.row[usize(x.slot)]);
  case op::value: return e.value[usize(x.slot)];
  case op::column_is_literal: return x.fn->load(e.row[usize(x.slot)]) == x.literal;
  case op::columns_equal: { auto &l = t[x.arg[0]], &r = t[x.arg[1]]; return l.fn->load(e.row[usize(l.slot)]) == r.fn->load(e.row[usize(r.slot)]); }
  case op::equal: return arg(0) == arg(1);
  case op::not_equal: return arg(0) != arg(1);
  case op::both: return arg(0) && arg(1);
  case op::negate: return !arg(0);
  case op::call: { std::array<u64, 3> a{}; for (usize k = 0; k < 3 && x.arg[k] >= 0; k++) a[k] = arg(k); return x.fn->invoke(w, a.data()); }
  case op::any: { auto [first, last] = x.arg[1] >= 0 ? x.fn->find(w, false, arg(1)) : std::pair<usize, usize>{0, x.fn->count(w, false)};
    for (; first != last; ++first) { e.row[usize(x.slot)] = x.fn->row_at(w, false, first); if (x.arg[0] < 0 || arg(0)) return true; } return false; }
  case op::unify: return unify_pair(w, x.fn, apply_substitution(t, x.arg[2], arg(0), e), apply_substitution(t, x.arg[2], arg(1), e), e.substitution[usize(x.slot)]);
  case op::apply_substitution: return apply_substitution(t, x.arg[1], arg(0), e);
  case op::variable: break;
  } rule_error("unknown operator"); }
constexpr void run_level(void* w, const rule& r, const plan& p, usize k, bindings& e) {
  for (usize i = 0; i < usize(r.conj_count); i++)
  {
      const node& x = r.t[r.conj[i]];
      if (p.level[i] == int(k) && !eval(w, r.t, r.conj[i], e))
          return;
      if (p.first_test_level[i] == int(k) && !can_unify(w, x.fn, eval(w, r.t, x.arg[0], e), eval(w, r.t, x.arg[1], e)))
          return;
  }
  if (k == usize(r.from_count)) { std::array<u64, 8> v{}; for (usize i = 0; i < usize(r.width); i++) v[i] = eval(w, r.t, r.set[i] - 1, e); return r.target->add(w, v.data()); }
  auto slot = usize(p.order[k]); const row_source& s = r.from[slot];
  if (s.range >= 0) { std::array<u64, 32> v{}, a{}; const node& c = r.t[s.range]; for (usize i = 0; i < 3 && c.arg[i] >= 0; i++) a[i] = eval(w, r.t, c.arg[i], e);
    int n = c.fn->list(w, a.data(), v.data()); for (int i = 0; i < n; i++) { e.value[slot] = v[usize(i)]; run_level(w, r, p, k + 1, e); } }
  else { auto [first, last] = p.key[k] >= 0 ? s.fn->find(w, k == 0, eval(w, r.t, p.key[k], e)) : std::pair<usize, usize>{0, s.fn->count(w, k == 0)};
    for (; first != last; ++first) { e.row[slot] = s.fn->row_at(w, k == 0, first); run_level(w, r, p, k + 1, e); } } }
constexpr void run(void* w, const rule& r) { for (usize l = 0; l < usize(r.from_count); l++) if (auto* fn = r.from[l].fn; fn && fn->count(w, true)) { bindings e; run_level(w, r, r.plans[l], 0, e); } }
template<typename T, usize> using plain = T;
template<template<template<typename, usize> typename> typename Fields> struct table
{
    using row = Fields<plain>;
    using columns = Fields<column>;
    using row_array = floormat::HeapArray<row[]>;
    row_array rows, fresh, latest;
    usize count = 0, fresh_count = 0, latest_count = 0;

    static constexpr void put(row_array& a, usize& n, row r)
    {
        auto is_less = [&](auto& x) { return as_tuple(x) < as_tuple(r); };
        auto at = usize(std::partition_point(a.get(), a.get() + n, is_less) - a.get());
        if (at != n && as_tuple(a[at]) == as_tuple(r))
            return;
        reserve_rows(a, n, n + 1);
        std::move_backward(a.get() + at, a.get() + n, a.get() + n + 1);
        a[at] = r;
        n++;
    }
    constexpr void add(row r) { put(fresh, fresh_count, r); }
    constexpr void commit()
    {
        latest_count = 0;
        reserve_rows(latest, 0, fresh_count);
        const row *first = rows.get(), *last = first + count;
        for (usize i = 0; i < fresh_count; i++)
        {
            auto key = as_tuple(fresh[i]);
            first = std::partition_point(first, last, [&](auto& x) { return as_tuple(x) < key; });
            if (first == last || as_tuple(*first) != key)
                latest[latest_count++] = fresh[i];
        }
        fresh_count = 0;
        reserve_rows(rows, count, count + latest_count);
        auto* end = rows.get() + count;
        count += latest_count;
        for (usize i = latest_count; i--; )
        {
            auto key = as_tuple(latest[i]);
            auto* at = std::partition_point(rows.get(), end, [&](auto& x) { return as_tuple(x) < key; });
            std::move_backward(at, end, end + i + 1);
            at[i] = latest[i];
            end = at;
        }
    }
};
template<const auto& Rules, usize R, int LastPair> [[gnu::always_inline]] constexpr u64 apply_substitution_compiled(u64 v, const bindings& e)
{
    if constexpr (LastPair < 0)
        return v;
    else
    {
        static constexpr node pair = Rules[R].t[LastPair];
        const auto& r = e.substitution[usize(pair.slot)];
        v = apply_substitution_compiled<Rules, R, pair.arg[2]>(v, e);
        return v == r.unknown ? r.value : v;
    }
}
template<const auto& Rules, usize R, int I> [[gnu::always_inline]] constexpr u64 eval_compiled(const void* w, bindings& e) { static constexpr node x = Rules[R].t[I]; auto arg = [&]<usize K>() __attribute__((always_inline)) { return eval_compiled<Rules, R, x.arg[K]>(w, e); };
  if constexpr (x.kind == op::literal) return x.literal; else if constexpr (x.kind == op::column) return x.fn->load(e.row[x.slot]); else if constexpr (x.kind == op::value) return e.value[x.slot];
  else if constexpr (x.kind == op::column_is_literal) return x.fn->load(e.row[x.slot]) == x.literal;
  else if constexpr (x.kind == op::equal || x.kind == op::columns_equal) return arg.template operator()<0>() == arg.template operator()<1>(); else if constexpr (x.kind == op::not_equal) return arg.template operator()<0>() != arg.template operator()<1>();
  else if constexpr (x.kind == op::both) return arg.template operator()<0>() && arg.template operator()<1>(); else if constexpr (x.kind == op::negate) return !arg.template operator()<0>();
  else if constexpr (x.kind == op::call) { std::array<u64, 3> a{}; [&]<usize... K>(std::index_sequence<K...>) { ([&] { if constexpr (x.arg[K] >= 0) a[K] = arg.template operator()<K>(); }(), ...); }(std::make_index_sequence<3>{}); return x.fn->invoke(w, a.data()); }
  else if constexpr (x.kind == op::unify)
    return unify_pair(w, x.fn, apply_substitution_compiled<Rules, R, x.arg[2]>(arg.template operator()<0>(), e), apply_substitution_compiled<Rules, R, x.arg[2]>(arg.template operator()<1>(), e), e.substitution[usize(x.slot)]);
  else if constexpr (x.kind == op::apply_substitution) return apply_substitution_compiled<Rules, R, x.arg[1]>(arg.template operator()<0>(), e);
  else { std::pair<usize, usize> f; if constexpr (x.arg[1] >= 0) f = x.fn->find(w, false, arg.template operator()<1>()); else f = {0, x.fn->count(w, false)};
    for (; f.first != f.second; ++f.first) { e.row[x.slot] = x.fn->row_at(w, false, f.first); if constexpr (x.arg[0] < 0) return true; else if (arg.template operator()<0>()) return true; } return false; } }
// Returns false when condition I is evaluated at level K and isn't true.
template<const auto& Rules, usize R, usize L, usize K, usize I>
[[gnu::always_inline]] constexpr bool is_condition_met(const void* w, bindings& e)
{
    static constexpr const rule& r = Rules[R];
    static constexpr const plan& p = r.plans[L];
    static constexpr node x = r.t[r.conj[I]];
    if constexpr (p.level[I] == int(K))
        return bool(eval_compiled<Rules, R, r.conj[I]>(w, e));
    else if constexpr (p.first_test_level[I] == int(K))
        return can_unify(w, x.fn, eval_compiled<Rules, R, x.arg[0]>(w, e), eval_compiled<Rules, R, x.arg[1]>(w, e));
    else
        return true;
}
template<const auto& Rules, usize R, usize L, usize K> constexpr void level_compiled(void* w, bindings& e) { static constexpr const rule& r = Rules[R]; static constexpr plan p = r.plans[L];
  if (![&]<usize... I>(std::index_sequence<I...>) { return (is_condition_met<Rules, R, L, K, I>(w, e) && ...); }(std::make_index_sequence<usize(r.conj_count)>{}))
      return;
  if constexpr (K == usize(r.from_count)) [&]<usize... I>(std::index_sequence<I...>) { u64 v[]{eval_compiled<Rules, R, r.set[I] - 1>(w, e)...}; r.target->add(w, v); }(std::make_index_sequence<usize(r.width)>{});
  else { static constexpr usize slot = usize(p.order[K]); static constexpr row_source s = r.from[slot];
    if constexpr (s.range >= 0) { static constexpr node c = r.t[s.range]; std::array<u64, 32> v{}, a{}; [&]<usize... I>(std::index_sequence<I...>) { ([&] { if constexpr (c.arg[I] >= 0) a[I] = eval_compiled<Rules, R, c.arg[I]>(w, e); }(), ...); }(std::make_index_sequence<3>{});
      int n = c.fn->list(w, a.data(), v.data()); for (int i = 0; i < n; i++) { e.value[slot] = v[usize(i)]; level_compiled<Rules, R, L, K + 1>(w, e); } }
    else { std::pair<usize, usize> f; if constexpr (p.key[K] >= 0) f = s.fn->find(w, K == 0, eval_compiled<Rules, R, p.key[K]>(w, e)); else f = {0, s.fn->count(w, K == 0)};
      if (f.first == f.second)
          return;
      const void* row = s.fn->row_at(w, K == 0, f.first);
      for (usize num_rows_left = f.second - f.first; num_rows_left; num_rows_left--)
      {
          e.row[slot] = row;
          level_compiled<Rules, R, L, K + 1>(w, e);
          row = s.fn->next_row(row);
      } } } }
// For a rule that stops for a reason check_termination() can't see, such as a condition inside a C++ function.
constexpr rule assume_termination(rule r) { r.is_termination_assumed = true; return r; }
#include "termination.hpp"
template<const auto& Rules, usize R> constexpr void run_compiled(void* w) { static_assert(sizeof(terminating_rules<Rules>)); [&]<usize... L>(std::index_sequence<L...>) { ([&] { if constexpr (Rules[R].from[L].fn) if (Rules[R].from[L].fn->count(w, true)) { bindings e; level_compiled<Rules, R, L, 0>(w, e); } }(), ...); }(std::make_index_sequence<usize(Rules[R].from_count)>{}); }
template<typename Row> struct rows_view { const Row *b, *e; constexpr auto begin() const { return b; } constexpr auto end() const { return e; } constexpr rows_view with_first(u64 v) const { auto [f, l] = find_first(b, usize(e - b), v); return {b + f, b + l}; } };
template<typename Tb> constexpr auto view(const Tb& t, bool latest) { auto* p = (latest ? t.latest : t.rows).get(); return rows_view<typename Tb::row>{p, p + (latest ? t.latest_count : t.count)}; }
template<auto... Ms> constexpr void run_loops(auto& w, auto body) { static_assert(std::is_empty_v<decltype(body)>, "a rule body can't capture");
  [&]<usize... L>(std::index_sequence<L...>) { auto pass = [&]<usize P>() { if (((L == P && (w.*Ms).latest_count) || ...)) body(w, view(w.*Ms, L == P)...); }; (pass.template operator()<L>(), ...); }(std::make_index_sequence<sizeof...(Ms)>{}); }
