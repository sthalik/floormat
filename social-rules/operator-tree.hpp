#include "reserve-rows.hpp"
#include "growable-array.hpp"
#include <array>
#include <tuple>
#include <compare>
#include <cstdint>
#include <algorithm>
#include <limits>
#include <source_location>
#include <type_traits>
#include <utility>
using u64 = std::uint64_t; using u32 = std::uint32_t; using i8 = std::int8_t; using usize = std::size_t;
[[noreturn]] void rule_error(const char* message);
template<usize I, typename R> constexpr auto field(const R& r) { const auto& [...f] = r; return f...[I]; }
template<typename R> constexpr auto as_tuple(const R& r) { const auto& [...f] = r; return std::make_tuple(f...); }
enum class op : i8 { literal, column, value, equal, not_equal, both, negate, call, argument, any, column_is_literal, columns_equal, variable, unify, apply_substitution };
struct functions { u64 (*load)(const void*) = nullptr; u64 (*invoke)(const void*, const u64*) = nullptr; void (*list)(const void*, const u64*, void* context, void (*use_value)(void*, u64)) = nullptr;
  usize (*count)(const void*, bool) = nullptr; std::pair<usize, usize> (*find)(const void*, bool, u64) = nullptr; const void* (*row_at)(const void*, bool, usize) = nullptr; const void* (*next_row)(const void*) = nullptr; void (*add)(void*, const u64*) = nullptr;
  bool is_predicate = false, can_make_new_value = false; };
struct node { op kind{}; int col = -1, slot = -1; std::array<int, 3> arg{-1, -1, -1}; u64 literal = 0; const void* id = nullptr; const functions* fn = nullptr; };
struct tree_view
{
    floormat::ArrayView<const node> nodes;

    constexpr const node& operator[](int i) const { return nodes[usize(i)]; }
    constexpr int size() const { return int(nodes.size()); }
};
// Returns the index of t's root, which is its last node.
constexpr int append_tree(auto& to, tree_view t)
{
    int num_before = to.size();
    for (node x : t.nodes)
    {
        for (int& a : x.arg)
            if (a >= 0)
                a += num_before;
        to.add(x);
    }
    return to.size() - 1;
}
// The argument nodes of a call follow each other. Each also holds the index of the one before it, and the call
// that of the last.
constexpr int append_call(auto& to, const functions* fn, floormat::ArrayView<const int> values)
{
    int last = -1;
    for (int value : values)
        last = to.add({.kind = op::argument, .arg = {value, last, -1}});
    return to.add({.kind = op::call, .arg = {last, -1, -1}, .fn = fn});
}
template<usize N> struct tree
{
    static constexpr usize num_nodes = N;
    std::array<node, N> nodes{};
    int num_added = 0;

    constexpr int size() const { return num_added; }
    constexpr int add(const node& x) { nodes[usize(num_added)] = x; return num_added++; }
    constexpr node& operator[](int i) { return nodes[usize(i)]; }
    constexpr const node& operator[](int i) const { return nodes[usize(i)]; }
    constexpr operator tree_view() const { return {{nodes.data(), usize(num_added)}}; }
};
struct heap_tree
{
    growable_array<node> nodes;

    constexpr const node* data() const { return nodes.data(); }
    constexpr int size() const { return int(nodes.size()); }
    constexpr int add(const node& x) { nodes.add(x); return size() - 1; }
    constexpr node& operator[](int i) { return nodes[usize(i)]; }
    constexpr const node& operator[](int i) const { return nodes[usize(i)]; }
    constexpr operator tree_view() const { return {nodes}; }
};
template<typename T, usize N = 1, usize NumConjuncts = 1> struct typed : tree<N> { using value_type = T; static constexpr usize num_conjuncts = NumConjuncts; };
template<typename T> struct list_of {};
template<usize N> struct assigned { int col, width; const functions* target; tree<N> e; };
template<typename T, usize I> struct column { static_assert(std::is_integral_v<T> || std::is_enum_v<T>, "a column holds whole numbers or enums"); const void* id = nullptr; const functions* fn = nullptr; const functions* table = nullptr; int width = 0;
  constexpr column() = default; constexpr column(const column&) = default;
  constexpr assigned<1> operator=(const column& x) const; constexpr auto operator=(const auto& x) const; };
template<typename T, usize N> struct value_var { const void* id; tree<N> range; };
template<typename T, usize N, usize C> constexpr typed<T, N, C> lift(const typed<T, N, C>& e) { return e; }
template<typename T, usize I> constexpr typed<T> lift(const column<T, I>& c) { typed<T> e; e.add(node{.kind = op::column, .col = int(I), .id = c.id, .fn = c.fn}); return e; }
template<typename T, usize N> constexpr typed<T> lift(const value_var<T, N>& v) { typed<T> e; e.add(node{.kind = op::value, .id = v.id}); return e; }
template<typename T> struct variable_of { const void* id; };
template<typename T> constexpr typed<T> lift(const variable_of<T>& v) { typed<T> e; e.add(node{.kind = op::variable, .id = v.id}); return e; }
template<typename T> requires (std::is_integral_v<T> || std::is_enum_v<T>) constexpr typed<T> lift(T v) { typed<T> e; e.add(node{.kind = op::literal, .literal = u64(v)}); return e; }
template<typename T> using lifted = decltype(lift(std::declval<const T&>()));
template<typename T> using value_type_of = lifted<T>::value_type;
template<typename T> concept is_expr = !std::is_integral_v<T> && !std::is_enum_v<T> && requires { typename value_type_of<T>; };
template<typename T, usize I> constexpr auto column<T, I>::operator=(const auto& x) const { static_assert(std::is_same_v<T, value_type_of<std::remove_cvref_t<decltype(x)>>>, "column assigned a value of another type"); return assigned<lifted<std::remove_cvref_t<decltype(x)>>::num_nodes>{int(I), width, table, lift(x)}; }
template<typename T, usize I> constexpr assigned<1> column<T, I>::operator=(const column& x) const { return {int(I), width, table, lift(x)}; }
template<usize NumConjuncts = 1, usize N, usize M> constexpr typed<bool, N + M + 1, NumConjuncts> join(op kind, const tree<N>& a, const tree<M>& b) { typed<bool, N + M + 1, NumConjuncts> e; int x = append_tree(e, a), y = append_tree(e, b); e.add(node{.kind = kind, .arg = {x, y, -1}}); return e; }
template<typename L, typename R> constexpr void check_same_type() { static_assert(std::is_same_v<value_type_of<L>, value_type_of<R>>, "comparison of two different types"); }
template<typename L, typename R> requires (is_expr<L> || is_expr<R>) constexpr auto operator==(const L& l, const R& r) { check_same_type<L, R>(); return join(op::equal, lift(l), lift(r)); }
template<typename L, typename R> requires (is_expr<L> || is_expr<R>) constexpr auto operator!=(const L& l, const R& r) { check_same_type<L, R>(); return join(op::not_equal, lift(l), lift(r)); }
template<usize N, usize C, usize M, usize D> constexpr auto operator&&(const typed<bool, N, C>& l, const typed<bool, M, D>& r) { return join<C + D>(op::both, l, r); }
template<usize N, usize C> constexpr typed<bool, N + 1> operator!(const typed<bool, N, C>& x) { typed<bool, N + 1> e; int a = append_tree(e, x); e.add(node{.kind = op::negate, .arg = {a, -1, -1}}); return e; }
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
    else x.list = [](const void* w, const u64* a, void* context, void (*use_value)(void*, u64)) { auto l = apply(w, a); for (auto v : l) use_value(context, u64(v)); }; return x; }(); };
template<typename F> struct cpp_function { constexpr cpp_function(F) {} using traits = call_traits<F, decltype(&F::operator())>;
  template<typename... As> constexpr auto operator()(const As&... a) const { static_assert(traits::template has_types<As...>, "argument of another type"); using R = traits::result;
    constexpr usize num_nodes = (lifted<As>::num_nodes + ... + (sizeof...(As) + 1));
    auto finish = [&](auto e) { std::array<int, sizeof...(As)> values{append_tree(e, lift(a))...}; append_call(e, &traits::fn, {values.data(), values.size()}); return e; };
    if constexpr (std::is_integral_v<R>) return finish(typed<R, num_nodes>{}); else return finish(typed<list_of<std::remove_cvref_t<decltype(*std::declval<R>().begin())>>, num_nodes>{}); } };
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
  [&]<usize... I>(std::index_sequence<I...>) { ((f...[I].id = r.id, f...[I].table = r.fn, f...[I].width = int(sizeof...(I)), f...[I].fn = &field_fn<typename Tb::row, I>), ...); }(std::make_index_sequence<sizeof...(f)>{}); return r; }
// For a column where the world's commit() writes an id, a new one for each combination of the other columns.
template<typename T> constexpr typed<T> new_id() { typed<T> e; e.add(node{.kind = op::literal, .id = &tag_address<struct new_id_tag>}); return e; }
template<typename Tag = decltype([] {}), typename T, usize N> constexpr value_var<T, N> each(const typed<list_of<T>, N>& e) { return {&tag_address<Tag>, e}; }
template<typename T, typename Tag = decltype([] {})> constexpr variable_of<T> variable() { return {&tag_address<Tag>}; }
constexpr bool is_row_read(op k) { return k == op::column || k == op::value; }
constexpr bool is_literal_true(const node& x) { return x.kind == op::literal && x.literal; }
constexpr bool uses(tree_view t, int i, const void* id) { if (i < 0) return false; auto& x = t[i]; if (is_row_read(x.kind) && x.id == id) return true; for (int a : x.arg) if (uses(t, a, id)) return true; return false; }
template<typename F> constexpr void each_conjunct(tree_view t, int i, F&& f) { if (t[i].kind == op::both) { int l = t[i].arg[0], r = t[i].arg[1]; each_conjunct(t, l, f); each_conjunct(t, r, f); } else f(i); }
// The condition that gives the first column its value becomes true, because the search for rows tests it.
constexpr int append_any(auto& to, const void* id, const functions* fn, tree_view condition)
{
    int root = append_tree(to, condition), key = -1;
    auto is_first_column = [&](const node& x) { return x.kind == op::column && x.id == id && x.col == 0; };
    each_conjunct(to, root, [&](int i) {
        const node x = to[i];
        if (x.kind == op::equal)
            for (usize s : {0u, 1u})
                if (key < 0 && is_first_column(to[x.arg[s]]) && !uses(to, x.arg[1 - s], id))
                {
                    key = x.arg[1 - s];
                    to[i] = {.kind = op::literal, .literal = 1};
                }
    });
    return to.add({.kind = op::any, .arg = {is_literal_true(to[root]) ? -1 : root, key, -1}, .id = id, .fn = fn});
}
template<usize N, usize C> constexpr typed<bool, N + 1> any(const auto& k, const typed<bool, N, C>& cond)
{
    typed<bool, N + 1> e;
    append_any(e, k.id, k.fn, cond);
    return e;
}
struct row_source { const functions* fn = nullptr; const void* id = nullptr; int range = -1; };
// The search for rows by their first column has tested this condition already.
constexpr int tested_by_search = std::numeric_limits<int>::max();
// `level` is the number of rows and listed values that are chosen when a condition is tested. A pair in (unify …)
// waits for the pairs before it, so a mismatch of its own two values can be found at first_test_level already.
struct condition_level { int level = -1, first_test_level = -1; };
// Which element of rule::from gets its row or value next, and the node with the value of its first column, or -1.
struct plan_step { int source = -1, key = -1; };
struct plan
{
    floormat::ArrayView<const plan_step> steps;
    floormat::ArrayView<const condition_level> levels;
};
struct rule_location { floormat::StringView file_name; u32 line = 0, column = 0; };
struct rule_properties
{
    const functions* target = nullptr;
    rule_location location;
    int num_unified_pairs = 0;
    bool is_termination_assumed = false;
};
// Views a heap_rule or a rule_arrays, which has to outlive it. conj and set hold node indices.
struct rule : rule_properties
{
    tree_view t;
    floormat::ArrayView<const row_source> from;
    floormat::ArrayView<const int> conj, set;
    floormat::ArrayView<const plan_step> plan_steps;
    floormat::ArrayView<const condition_level> condition_levels;

    constexpr rule view() const { return *this; }
    // The plan for the runs where the row of from[latest] is one of its table's latest rows.
    constexpr plan plan_of(usize latest) const
    {
        return {{plan_steps.data() + latest * from.size(), from.size()}, {condition_levels.data() + latest * conj.size(), conj.size()}};
    }
};
constexpr rule view_arrays(const auto& r)
{
    auto view = [](const auto& x) { return floormat::ArrayView{x.data(), usize(x.size())}; };
    return {r, {view(r.t)}, view(r.from), view(r.conj), view(r.set), view(r.plan_steps), view(r.condition_levels)};
}
struct rule_sizes { usize num_nodes = 0, num_sources = 0, num_conditions = 0, num_columns = 0; };
struct heap_rule : rule_properties
{
    heap_tree t;
    growable_array<row_source> from;
    growable_array<int> conj, set;
    growable_array<plan_step> plan_steps;
    growable_array<condition_level> condition_levels;

    constexpr rule view() const { return view_arrays(*this); }
    constexpr rule_sizes sizes() const { return {usize(t.size()), from.size(), conj.size(), set.size()}; }

    // For each element of `from` and each node, the number of rows and listed values that have to be chosen first.
    struct known_levels
    {
        static constexpr int unknown = std::numeric_limits<int>::max();

        floormat::HeapArray<int[]> sources, nodes;

        constexpr bool is_node_known(int i) const { return i < 0 || nodes[usize(i)] != unknown; }
        // Goes through the nodes once, because each comes after its operands. A row in any() has the slot
        // sources.size(), and a node that no condition uses can have the slot -1.
        constexpr void update_nodes(const heap_tree& t)
        {
            for (usize i = 0; i < nodes.size(); i++)
            {
                if (nodes[i] != unknown)
                    continue;
                const node& x = t[int(i)];
                int level = is_row_read(x.kind) && usize(x.slot) < sources.size() ? sources[usize(x.slot)] : 0;
                for (int a : x.arg)
                    if (a >= 0 && nodes[usize(a)] > level)
                        level = nodes[usize(a)];
                nodes[i] = level;
            }
        }
    };
    constexpr known_levels make_known_levels() const
    {
        using floormat::HeapArray, floormat::DefaultInit;
        known_levels ret{HeapArray<int[]>{DefaultInit, from.size()}, HeapArray<int[]>{DefaultInit, usize(t.size())}};
        std::fill_n(ret.sources.get(), ret.sources.size(), known_levels::unknown);
        std::fill_n(ret.nodes.get(), ret.nodes.size(), known_levels::unknown);
        ret.update_nodes(t);
        return ret;
    }
    struct key_condition { int condition = -1, value = -1; };
    constexpr key_condition find_key(int source, const known_levels& known) const
    {
        if (from[usize(source)].fn)
            for (usize c = 0; c < conj.size(); c++)
                if (const node& x = t[conj[c]]; x.kind == op::equal)
                    for (usize k : {0u, 1u})
                        if (const node& l = t[x.arg[k]]; l.kind == op::column && l.slot == source && l.col == 0 && known.is_node_known(x.arg[1 - k]))
                            return {int(c), x.arg[1 - k]};
        return {};
    }
    // Returns -1 when every element of `from` that isn't known depends on itself.
    constexpr int find_next_source(const known_levels& known) const
    {
        auto find_unknown = [&](auto&& predicate) {
            for (usize s = 0; s < from.size(); s++)
                if (known.sources[s] == known_levels::unknown && predicate(int(s)))
                    return int(s);
            return -1;
        };
        int source = find_unknown([&](int s) { return find_key(s, known).condition >= 0; });
        if (source < 0)
            source = find_unknown([&](int s) { return !from[usize(s)].fn && known.is_node_known(from[usize(s)].range); });
        if (source < 0)
            source = find_unknown([&](int s) { return from[usize(s)].fn != nullptr; });
        return source;
    }
    constexpr void make_plan(usize latest)
    {
        auto known = make_known_levels();
        auto* levels = condition_levels.data() + latest * conj.size();
        for (usize k = 0; k < from.size(); k++)
        {
            int source = k ? find_next_source(known) : int(latest);
            if (source < 0)
                rule_error("function in from() uses its own result");
            auto [condition, value] = find_key(source, known);
            plan_steps[latest * from.size() + k] = {source, value};
            if (condition >= 0 && known.nodes[usize(conj[condition])] == known_levels::unknown)
                levels[condition].level = tested_by_search;
            known.sources[usize(source)] = int(k) + 1;
            known.update_nodes(t);
        }
        for (usize i = 0; i < conj.size(); i++)
        {
            const node& x = t[conj[i]];
            auto& [level, first_test_level] = levels[i];
            if (level == tested_by_search)
                continue;
            level = known.nodes[usize(conj[i])];
            if (level == known_levels::unknown)
                rule_error("an operator comes before one of its operands");
            if (x.kind != op::unify)
                continue;
            int own_level = std::max({known.nodes[usize(x.arg[0])], known.nodes[usize(x.arg[1])], 1});
            if (own_level < level)
                first_test_level = own_level;
        }
    }
    constexpr void fuse_comparisons()
    {
        for (int i = 0; i < t.size(); i++)
        {
            node& x = t[i];
            if (x.kind != op::equal)
                continue;
            node l = t[x.arg[0]], r = t[x.arg[1]];
            if (l.kind == op::literal)
                std::swap(l, r);
            if (l.kind == op::column && r.kind == op::literal)
            {
                x = l;
                x.kind = op::column_is_literal;
                x.literal = r.literal;
            }
            else if (l.kind == op::column && r.kind == op::column)
                x.kind = op::columns_equal;
        }
    }
    // Follows after everything else has been added.
    constexpr void finish()
    {
        plan_steps.resize(from.size() * from.size(), {});
        condition_levels.resize(from.size() * conj.size(), {});
        for (usize i = 0; i < from.size(); i++)
            if (from[i].fn)
                make_plan(i);
        fuse_comparisons();
    }
};
// Holds a rule of the compiled program, because a constexpr variable can't own heap memory.
template<rule_sizes S> struct rule_arrays : rule_properties
{
    std::array<node, S.num_nodes> t{};
    std::array<row_source, S.num_sources> from{};
    std::array<int, S.num_conditions> conj{};
    std::array<int, S.num_columns> set{};
    std::array<plan_step, S.num_sources * S.num_sources> plan_steps{};
    std::array<condition_level, S.num_sources * S.num_conditions> condition_levels{};

    explicit constexpr rule_arrays(const heap_rule& r): rule_properties{r}
    {
        std::copy(r.t.nodes.begin(), r.t.nodes.end(), t.begin());
        std::copy(r.from.begin(), r.from.end(), from.begin());
        std::copy(r.conj.begin(), r.conj.end(), conj.begin());
        std::copy(r.set.begin(), r.set.end(), set.begin());
        std::copy(r.plan_steps.begin(), r.plan_steps.end(), plan_steps.begin());
        std::copy(r.condition_levels.begin(), r.condition_levels.end(), condition_levels.begin());
    }
    constexpr rule view() const { return view_arrays(*this); }
};
struct clause
{
    struct bound_variable { const void* id; node value_node; };
    heap_rule r;
    growable_array<bound_variable> variables;

    constexpr const node* value_node_of(const void* id) const
    {
        for (const auto& x : variables)
            if (x.id == id)
                return &x.value_node;
        return nullptr;
    }
    constexpr void bind_variables(int root)
    {
        each_conjunct(r.t, root, [&](int i) {
            const node x = r.t[i];
            if (x.kind == op::equal)
                for (usize k : {0u, 1u})
                    if (const node &variable = r.t[x.arg[k]], &value = r.t[x.arg[1 - k]];
                        variable.kind == op::variable && is_row_read(value.kind) && !value_node_of(variable.id))
                    {
                        variables.add({variable.id, value});
                        r.t[i] = {.kind = op::literal, .literal = 1};
                        return;
                    }
        });
    }
    constexpr void replace_variables(int first)
    {
        for (int i = first; i < r.t.size(); i++)
            if (r.t[i].kind == op::variable)
            {
                const node* value = value_node_of(r.t[i].id);
                if (!value)
                    rule_error("no column in when() gives this variable a value");
                r.t[i] = *value;
            }
    }
    constexpr void resolve(int i, const void* any_id = nullptr)
    {
        if (i < 0)
            return;
        node& x = r.t[i];
        int num_sources = int(r.from.size());
        if (is_row_read(x.kind))
        {
            if (x.id == any_id)
                x.slot = num_sources;
            else
                for (int k = 0; k < num_sources; k++)
                    if (r.from[usize(k)].id == x.id)
                        x.slot = k;
            if (x.slot < 0)
                rule_error("rule uses a row that from() doesn't list");
            return;
        }
        if (x.kind == op::any)
        {
            if (any_id)
                rule_error("any() inside any()");
            any_id = x.id;
            x.slot = num_sources;
        }
        for (int a : x.arg)
            resolve(a, any_id);
    }
    constexpr void add_source(const auto& row_or_value)
    {
        if constexpr (requires { row_or_value.range; })
            r.from.add({.id = row_or_value.id, .range = append_tree(r.t, row_or_value.range)});
        else
            r.from.add({.fn = row_or_value.fn, .id = row_or_value.id});
    }
    // Follows after all sources have been added.
    constexpr void set_condition(tree_view condition, const rule_location& location)
    {
        r.location = location;
        int root = append_tree(r.t, condition);
        bind_variables(root);
        replace_variables(0);
        for (const auto& source : r.from)
            resolve(source.range);
        resolve(root);
        each_conjunct(r.t, root, [&](int i) { r.conj.add(i); });
    }
    constexpr void assign(const functions* target, int width, int col, tree_view e)
    {
        if (r.target && r.target != target)
            rule_error("set() names two tables");
        r.target = target;
        r.set.resize(usize(width), -1);
        int& value = r.set[usize(col)];
        if (value >= 0)
            rule_error("set() assigns a column twice");
        int first = r.t.size();
        value = append_tree(r.t, e);
        replace_variables(first);
        resolve(value);
    }
    template<usize N> constexpr void assign(const assigned<N>& x) { assign(x.target, x.width, x.col, x.e); }
    template<usize N, usize NumColumns> constexpr void assign(const std::array<assigned<N>, NumColumns>& xs)
    {
        for (const auto& x : xs)
            assign(x);
    }
    constexpr void finish()
    {
        if (std::ranges::contains(r.set, -1))
            rule_error("set() leaves a column out");
        r.finish();
    }
};
template<typename T> struct sizes_of_assigned;
template<usize N> struct sizes_of_assigned<assigned<N>> { static constexpr usize num_nodes = N, num_columns = 1; };
template<usize N, usize M> struct sizes_of_assigned<std::array<assigned<N>, M>> { static constexpr usize num_nodes = N * M, num_columns = M; };
template<rule_sizes S> struct when_clause : clause
{
    template<typename... As> constexpr auto set(const As&... as) const
    {
        clause x = *this;
        (x.assign(as), ...);
        x.finish();
        constexpr rule_sizes sizes{S.num_nodes + (sizes_of_assigned<As>::num_nodes + ...), S.num_sources, S.num_conditions,
                                   (sizes_of_assigned<As>::num_columns + ...)};
        return rule_arrays<sizes>{x.r};
    }
};
template<rule_sizes S> struct from_clause : clause
{
    template<usize N, usize C>
    constexpr when_clause<{S.num_nodes + N, S.num_sources, C, 0}> when(const typed<bool, N, C>& e, std::source_location location = std::source_location::current()) const
    {
        clause x = *this;
        x.set_condition(e, {{location.file_name(), __builtin_strlen(location.file_name())}, location.line()});
        return {x};
    }
};
template<typename T> constexpr usize num_nodes_of_range = 0;
template<typename T, usize N> constexpr usize num_nodes_of_range<value_var<T, N>> = N;
template<typename... Vs> constexpr from_clause<{(num_nodes_of_range<Vs> + ...), sizeof...(Vs), 0, 0}> from(const Vs&... vs)
{
    clause x;
    (x.add_source(vs), ...);
    return {x};
}
// Has to be a static variable, because the elements of `views` point into `rules`.
template<typename... Rules> struct rule_list
{
    std::tuple<Rules...> rules;
    std::array<rule, sizeof...(Rules)> views;

    constexpr rule_list(const Rules&... xs): rules{xs...}, views{std::apply([](const auto&... x) { return std::array{x.view()...}; }, rules)} {}
    rule_list(const rule_list&) = delete;
    rule_list& operator=(const rule_list&) = delete;

    constexpr const rule* data() const { return views.data(); }
    constexpr usize size() const { return views.size(); }
    constexpr auto begin() const { return views.begin(); }
    constexpr auto end() const { return views.end(); }
    constexpr const rule& operator[](usize i) const { return views[i]; }
};
struct replacement { u64 unknown, value; };
template<usize NumSources, usize NumUnifiedPairs> struct compiled_bindings
{
    // The last one is the row that a condition inside any() reads.
    std::array<const void*, NumSources + 1> row{};
    std::array<u64, NumSources> value{};
    std::array<replacement, NumUnifiedPairs> substitution;
};
struct heap_bindings
{
    floormat::HeapArray<const void*[]> row;
    floormat::HeapArray<u64[]> value;
    floormat::HeapArray<replacement[]> substitution;
    // A call passes the elements that have the same indices as its argument nodes.
    floormat::HeapArray<u64[]> arguments, new_row;

    explicit constexpr heap_bindings(const rule& r):
        row{floormat::ValueInit, r.from.size() + 1}, value{floormat::ValueInit, r.from.size()},
        substitution{floormat::ValueInit, usize(r.num_unified_pairs)}, arguments{floormat::ValueInit, usize(r.t.size())},
        new_row{floormat::ValueInit, r.set.size()}
    {}
};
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
constexpr u64 apply_substitution(tree_view t, int last_pair, u64 v, const heap_bindings& e)
{
    if (last_pair < 0)
        return v;
    const node& pair = t[last_pair];
    const auto& r = e.substitution[usize(pair.slot)];
    v = apply_substitution(t, pair.arg[2], v, e);
    return v == r.unknown ? r.value : v;
}
constexpr u64 eval(const void* w, tree_view t, int i, heap_bindings& e);
constexpr const u64* eval_arguments(const void* w, tree_view t, const node& call, heap_bindings& e)
{
    const u64* arguments = nullptr;
    for (int i = call.arg[0]; i >= 0; i = t[i].arg[1])
    {
        e.arguments[usize(i)] = eval(w, t, t[i].arg[0], e);
        arguments = &e.arguments[usize(i)];
    }
    return arguments;
}
constexpr u64 eval(const void* w, tree_view t, int i, heap_bindings& e) { const node& x = t[i]; auto arg = [&](usize k) { return eval(w, t, x.arg[k], e); };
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
  case op::call: return x.fn->invoke(w, eval_arguments(w, t, x, e));
  case op::any: { auto [first, last] = x.arg[1] >= 0 ? x.fn->find(w, false, arg(1)) : std::pair<usize, usize>{0, x.fn->count(w, false)};
    for (; first != last; ++first) { e.row[usize(x.slot)] = x.fn->row_at(w, false, first); if (x.arg[0] < 0 || arg(0)) return true; } return false; }
  case op::unify: return unify_pair(w, x.fn, apply_substitution(t, x.arg[2], arg(0), e), apply_substitution(t, x.arg[2], arg(1), e), e.substitution[usize(x.slot)]);
  case op::apply_substitution: return apply_substitution(t, x.arg[1], arg(0), e);
  case op::argument: case op::variable: break;
  } rule_error("unknown operator"); }
template<typename F> constexpr void call_with_value(void* f, u64 v) { (*static_cast<F*>(f))(v); }
constexpr void run_level(void* w, const rule& r, const plan& p, usize k, heap_bindings& e) {
  for (usize i = 0; i < r.conj.size(); i++)
  {
      const node& x = r.t[r.conj[i]];
      if (p.levels[i].level == int(k) && !eval(w, r.t, r.conj[i], e))
          return;
      if (p.levels[i].first_test_level == int(k) && !can_unify(w, x.fn, eval(w, r.t, x.arg[0], e), eval(w, r.t, x.arg[1], e)))
          return;
  }
  if (k == r.from.size()) { for (usize i = 0; i < r.set.size(); i++) e.new_row[i] = eval(w, r.t, r.set[i], e); return r.target->add(w, e.new_row.get()); }
  auto [source, key] = p.steps[k]; auto slot = usize(source); const row_source& s = r.from[slot];
  if (s.range >= 0) { const node& c = r.t[s.range]; auto run_next_level = [&](u64 v) { e.value[slot] = v; run_level(w, r, p, k + 1, e); };
    c.fn->list(w, eval_arguments(w, r.t, c, e), &run_next_level, call_with_value<decltype(run_next_level)>); }
  else { auto [first, last] = key >= 0 ? s.fn->find(w, k == 0, eval(w, r.t, key, e)) : std::pair<usize, usize>{0, s.fn->count(w, k == 0)};
    for (; first != last; ++first) { e.row[slot] = s.fn->row_at(w, k == 0, first); run_level(w, r, p, k + 1, e); } } }
constexpr void run(void* w, const rule& r) { for (usize l = 0; l < r.from.size(); l++) if (auto* fn = r.from[l].fn; fn && fn->count(w, true)) { heap_bindings e{r}; run_level(w, r, r.plan_of(l), 0, e); } }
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
template<const auto& Rules, usize R> constexpr rule compiled_rule = Rules[R];
template<const auto& Rules, usize R, int LastPair> [[gnu::always_inline]] constexpr u64 apply_substitution_compiled(u64 v, const auto& e)
{
    if constexpr (LastPair < 0)
        return v;
    else
    {
        static constexpr node pair = compiled_rule<Rules, R>.t[LastPair];
        const auto& r = e.substitution[usize(pair.slot)];
        v = apply_substitution_compiled<Rules, R, pair.arg[2]>(v, e);
        return v == r.unknown ? r.value : v;
    }
}
constexpr usize count_arguments(tree_view t, const node& call)
{
    usize count = 0;
    for (int i = call.arg[0]; i >= 0; i = t[i].arg[1])
        count++;
    return count;
}
template<const auto& Rules, usize R, int I> [[gnu::always_inline]] constexpr u64 eval_compiled(const void* w, auto& e);
// Returns what f returns for an array of the call's arguments.
template<const auto& Rules, usize R, int Call> [[gnu::always_inline]] constexpr auto with_arguments_compiled(const void* w, auto& e, auto&& f)
{
    static constexpr rule r = compiled_rule<Rules, R>;
    static constexpr usize num_arguments = count_arguments(r.t, r.t[Call]);
    static constexpr int first = r.t[Call].arg[0] + 1 - int(num_arguments);
    return [&]<usize... I>(std::index_sequence<I...>) __attribute__((always_inline)) {
        u64 arguments[sizeof...(I) + 1]{eval_compiled<Rules, R, r.t[first + int(I)].arg[0]>(w, e)...};
        return f(arguments);
    }(std::make_index_sequence<num_arguments>{});
}
template<const auto& Rules, usize R, int I> [[gnu::always_inline]] constexpr u64 eval_compiled(const void* w, auto& e) { static constexpr node x = compiled_rule<Rules, R>.t[I]; auto arg = [&]<usize K>() __attribute__((always_inline)) { return eval_compiled<Rules, R, x.arg[K]>(w, e); };
  if constexpr (x.kind == op::literal) return x.literal; else if constexpr (x.kind == op::column) return x.fn->load(e.row[usize(x.slot)]); else if constexpr (x.kind == op::value) return e.value[usize(x.slot)];
  else if constexpr (x.kind == op::column_is_literal) return x.fn->load(e.row[usize(x.slot)]) == x.literal;
  else if constexpr (x.kind == op::equal || x.kind == op::columns_equal) return arg.template operator()<0>() == arg.template operator()<1>(); else if constexpr (x.kind == op::not_equal) return arg.template operator()<0>() != arg.template operator()<1>();
  else if constexpr (x.kind == op::both) return arg.template operator()<0>() && arg.template operator()<1>(); else if constexpr (x.kind == op::negate) return !arg.template operator()<0>();
  else if constexpr (x.kind == op::call) return with_arguments_compiled<Rules, R, I>(w, e, [&](const u64* arguments) __attribute__((always_inline)) { return x.fn->invoke(w, arguments); });
  else if constexpr (x.kind == op::unify)
    return unify_pair(w, x.fn, apply_substitution_compiled<Rules, R, x.arg[2]>(arg.template operator()<0>(), e), apply_substitution_compiled<Rules, R, x.arg[2]>(arg.template operator()<1>(), e), e.substitution[usize(x.slot)]);
  else if constexpr (x.kind == op::apply_substitution) return apply_substitution_compiled<Rules, R, x.arg[1]>(arg.template operator()<0>(), e);
  else { std::pair<usize, usize> f; if constexpr (x.arg[1] >= 0) f = x.fn->find(w, false, arg.template operator()<1>()); else f = {0, x.fn->count(w, false)};
    for (; f.first != f.second; ++f.first) { e.row[usize(x.slot)] = x.fn->row_at(w, false, f.first); if constexpr (x.arg[0] < 0) return true; else if (arg.template operator()<0>()) return true; } return false; } }
// Returns false when condition I is evaluated at level K and isn't true.
template<const auto& Rules, usize R, usize L, usize K, usize I>
[[gnu::always_inline]] constexpr bool is_condition_met(const void* w, auto& e)
{
    static constexpr rule r = compiled_rule<Rules, R>;
    static constexpr condition_level tested = r.plan_of(L).levels[I];
    static constexpr node x = r.t[r.conj[I]];
    if constexpr (tested.level == int(K))
        return bool(eval_compiled<Rules, R, r.conj[I]>(w, e));
    else if constexpr (tested.first_test_level == int(K))
        return can_unify(w, x.fn, eval_compiled<Rules, R, x.arg[0]>(w, e), eval_compiled<Rules, R, x.arg[1]>(w, e));
    else
        return true;
}
template<const auto& Rules, usize R, usize L, usize K> constexpr void level_compiled(void* w, auto& e) { static constexpr rule r = compiled_rule<Rules, R>;
  if (![&]<usize... I>(std::index_sequence<I...>) { return (is_condition_met<Rules, R, L, K, I>(w, e) && ...); }(std::make_index_sequence<r.conj.size()>{}))
      return;
  if constexpr (K == r.from.size()) [&]<usize... I>(std::index_sequence<I...>) { u64 v[]{eval_compiled<Rules, R, r.set[I]>(w, e)...}; r.target->add(w, v); }(std::make_index_sequence<r.set.size()>{});
  else { static constexpr plan_step step = r.plan_of(L).steps[K]; static constexpr usize slot = usize(step.source); static constexpr row_source s = r.from[slot];
    if constexpr (s.range >= 0) { static constexpr node c = r.t[s.range]; auto run_next_level = [&](u64 v) { e.value[slot] = v; level_compiled<Rules, R, L, K + 1>(w, e); };
      with_arguments_compiled<Rules, R, s.range>(w, e, [&](const u64* arguments) { c.fn->list(w, arguments, &run_next_level, call_with_value<decltype(run_next_level)>); }); }
    else { std::pair<usize, usize> f; if constexpr (step.key >= 0) f = s.fn->find(w, K == 0, eval_compiled<Rules, R, step.key>(w, e)); else f = {0, s.fn->count(w, K == 0)};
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
constexpr auto assume_termination(auto r) { r.is_termination_assumed = true; return r; }
#include "termination.hpp"
template<const auto& Rules, usize R> constexpr void run_compiled(void* w) { static_assert(sizeof(terminating_rules<Rules>)); static constexpr rule r = compiled_rule<Rules, R>; [&]<usize... L>(std::index_sequence<L...>) { ([&] { if constexpr (r.from[L].fn) if (r.from[L].fn->count(w, true)) { compiled_bindings<r.from.size(), usize(r.num_unified_pairs)> e; level_compiled<Rules, R, L, 0>(w, e); } }(), ...); }(std::make_index_sequence<r.from.size()>{}); }
template<typename Row> struct rows_view { const Row *b, *e; constexpr auto begin() const { return b; } constexpr auto end() const { return e; } constexpr rows_view with_first(u64 v) const { auto [f, l] = find_first(b, usize(e - b), v); return {b + f, b + l}; } };
template<typename Tb> constexpr auto view(const Tb& t, bool latest) { auto* p = (latest ? t.latest : t.rows).get(); return rows_view<typename Tb::row>{p, p + (latest ? t.latest_count : t.count)}; }
template<auto... Ms> constexpr void run_loops(auto& w, auto body) { static_assert(std::is_empty_v<decltype(body)>, "a rule body can't capture");
  [&]<usize... L>(std::index_sequence<L...>) { auto pass = [&]<usize P>() { if (((L == P && (w.*Ms).latest_count) || ...)) body(w, view(w.*Ms, L == P)...); }; (pass.template operator()<L>(), ...); }(std::make_index_sequence<sizeof...(Ms)>{}); }
